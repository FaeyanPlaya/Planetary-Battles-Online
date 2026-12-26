// MatrixGame - licensed under GPLv2 or any later version.
#include "ShaderRender.hpp"
#include "TerrainSmoothing.hpp"
#include "MapDraw.hpp"
#include <bit>
#include "RenderStats.hpp"

#include "ShaderPacks.hpp"
#include "ShaderLights.hpp"
#include "ShaderShadow.hpp"
#include "ShaderVoxels.hpp"
#include "MatrixMapGroup.hpp"
#include "MatrixMapStatic.hpp"
#include "MatrixMap.hpp"
#include "MatrixMapTexture.hpp"
#include "MatrixConfig.hpp"
#include "StandaloneRuntime.hpp"
#include "3g.hpp"
#include "VectorObject.hpp"
#include "Cache.hpp"
#include "CBillboard.hpp"
#include "CBuf.hpp"
#include "CFile.hpp"
#include "TextureName.hpp"
#include "WorldOverlayMaterial.hpp"
#include "utils.hpp"

#include <d3dx9.h>
#include <stupid_logger.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <format>
#include <future>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <cwctype>
#include <deque>
#include <map>
#include <optional>
#include <cstring>
#include <vector>

namespace ShaderRender {
namespace {

template<class T>
void drop(T *&object) {
    if (object) object->Release();
    object = nullptr;
}

constexpr D3DFORMAT intz = D3DFORMAT(MAKEFOURCC('I', 'N', 'T', 'Z'));
constexpr D3DFORMAT null_format = D3DFORMAT(MAKEFOURCC('N', 'U', 'L', 'L'));  // a target that keeps nothing
constexpr int picture_sampler = 3;  // a pass's targets and textures from here on (ShaderPacks::Inputs)
constexpr int solid_sampler = 15;
constexpr int lights_register = 32;  // LightCount, then LightPos, LightColor, LightInfo: max_lights each

// The bolt capture stores view depth as 128 / (128 + depth) in screen-space mode.
constexpr const char *lightning_reflection_vs =
    "row_major float4x4 ViewProj : register(c0);\n"
    "void main(float3 pos : POSITION, float4 tint : COLOR0, float2 uv : TEXCOORD0,\n"
    "          out float4 clipPos : POSITION, out float4 color : COLOR0,\n"
    "          out float2 tex : TEXCOORD0, out float2 position : TEXCOORD1) {\n"
    "    clipPos = mul(float4(pos, 1), ViewProj);\n"
    "    color = tint;\n"
    "    tex = uv;\n"
    "    position = float2(pos.z, clipPos.w);\n"
    "}\n";
constexpr const char *lightning_reflection_ps =
    "sampler2D Bolt : register(s0);\n"
    "float2 Water : register(c0);\n"
    "float4 main(float2 uv : TEXCOORD0, float2 position : TEXCOORD1, float4 tint : COLOR0) : COLOR {\n"
    "    clip(position.x - Water.x);\n"
    "    float4 bolt = tex2D(Bolt, uv) * tint;\n"
    "    clip(bolt.a * max(bolt.r, max(bolt.g, bolt.b)) - 0.001);\n"
    "    float depth = 128.0 / (128.0 + position.y);\n"
    "    return float4(bolt.rgb * bolt.a, lerp(depth, 0.5 + depth * 0.5, Water.y));\n"
    "}\n";

// The full-screen quad's vertex shader: the pixel centres on the texels' (Direct3D 9's half pixel).
constexpr const char *quad_vs =
    "float4 HalfPixel : register(c0);\n"
    "struct Out { float4 pos : POSITION; float2 uv : TEXCOORD0; };\n"
    "Out main(float4 pos : POSITION, float2 uv : TEXCOORD0) {\n"
    "    Out o;\n"
    "    o.pos = float4(pos.x - HalfPixel.x, pos.y + HalfPixel.y, 0, 1);\n"
    "    o.uv = uv;\n"
    "    return o;\n"
    "}\n";

// The water's vertices (MATRIX_WATER_VERTEX_FORMAT) as the game's fixed pipeline treats them: its light on each
// (its ambient, the water's colour, and a directional light by the normal as the game leaves it: not of unit length
// unless the game has normals normalized, LightDir.w the factor; 0: normalized), the reflection's place by the
// normal in the camera's space, the fog by the depth (the game's linear fog of the table).
constexpr const char *water_vs =
    "row_major float4x4 WorldM : register(c0);\n"
    "row_major float4x4 ViewProjM : register(c4);\n"
    "row_major float4x4 ViewM : register(c8);\n"
    "float4 LightDir : register(c12);\n"
    "float4 LightDiffuse : register(c13);\n"
    "float4 LightAmbient : register(c14);\n"
    "float4 Fog : register(c15);\n"
    "struct In { float4 pos : POSITION; float3 normal : NORMAL; float2 mask : TEXCOORD0; float2 uv : TEXCOORD1; };\n"
    "struct Out {\n"
    "    float4 hpos : POSITION;\n"
    "    float3 pos : TEXCOORD0;\n"
    "    float3 normal : TEXCOORD1;\n"
    "    float2 mask : TEXCOORD2;\n"
    "    float2 uv : TEXCOORD3;\n"
    "    float2 refl : TEXCOORD4;\n"
    "    float4 light : TEXCOORD5;\n"
    "    float fogDivisor : TEXCOORD6;\n"
    "};\n"
    "Out main(In i) {\n"
    "    Out o;\n"
    "    float4 p = mul(float4(i.pos.xyz, 1), WorldM);\n"
    "    o.hpos = mul(p, ViewProjM);\n"
    "    o.pos = p.xyz;\n"
    "    float3 n = LightDir.w > 0 ? i.normal * LightDir.w : normalize(i.normal);\n"
    "    o.normal = i.normal;\n"
    "    o.refl = mul(n, (float3x3)ViewM).xy;\n"
    "    o.light.rgb = saturate(LightAmbient.rgb + LightDiffuse.rgb * max(dot(n, LightDir.xyz), 0));\n"
    "    float z = Fog.w > 0.5 ? o.hpos.w : o.hpos.z / o.hpos.w;\n"
    // On the large plane, clamp after interpolation. Carry clip z and w separately for Z fog.
    "    o.fogDivisor = 1;\n"
    "    if (Fog.z > 1.5) {\n"
    "        o.fogDivisor = Fog.w > 0.5 ? 1 : o.hpos.w;\n"
    "        o.light.a = ((Fog.w > 0.5 ? o.hpos.w : o.hpos.z) - Fog.x * o.fogDivisor) / max(Fog.y - Fog.x, 1e-6);\n"
    "    } else o.light.a = Fog.z * (1 - saturate((Fog.y - z) / max(Fog.y - Fog.x, 1e-6)));\n"
    "    o.mask = i.mask;\n"
    "    o.uv = i.uv;\n"
    "    return o;\n"
    "}\n";

// The depth (INTZ, point read) into a texture of its own: the water's and the effects' DepthTex while the picture's
// depth is still drawn with.
constexpr const char *copy_ps =
    "sampler2D Depth : register(s0);\n"
    "float4 main(float2 uv : TEXCOORD0) : COLOR { return tex2D(Depth, uv).rrrr; }\n";

struct Vertex {
    float x, y, z;
    float u, v;
};
constexpr std::array<Vertex, 4> quad{{{-1, 1, 0, 0, 0}, {1, 1, 0, 1, 0}, {-1, -1, 0, 0, 1}, {1, -1, 0, 1, 1}}};

// The pack's files for #include.
class Include : public ID3DXInclude {
public:
    explicit Include(const ShaderPacks::Files &files) : m_Files(files) {}
    HRESULT WINAPI Open(D3DXINCLUDE_TYPE, LPCSTR name, LPCVOID, LPCVOID *data, UINT *bytes) override {
        std::wstring wide;
        try {
            wide = utils::to_wstring(name);
        }
        catch (...) {
            return E_FAIL;
        }
        const auto content = ShaderPacks::file(m_Files, wide);
        if (!content) return E_FAIL;
        m_Open.push_back(*content);
        *data = m_Open.back().data();
        *bytes = UINT(m_Open.back().size());
        return S_OK;
    }
    HRESULT WINAPI Close(LPCVOID) override { return S_OK; }

private:
    const ShaderPacks::Files &m_Files;
    std::deque<std::string> m_Open;  // (a deque: a text stays where it is as more come; a short one in a vector moved)
};

struct PassCode {
    IDirect3DPixelShader9 *shader = nullptr;
    int output = -1;  // a target's index, -1: the screen
    ShaderPacks::Inputs inputs;  // the pictures its code reads, at picture_sampler and on
};

// Stage state is already numeric. Format it only for diagnostics, never per particle draw.
using EffectKey=std::array<std::array<DWORD,8>,ShaderPacks::effect_stages>;
std::string describe_effect(const EffectKey &key) {
    std::string text;
    for (const auto &stage:key) {
        if (!stage[0]) break;
        for (int i=0;i<7;++i) text+=std::to_string(stage[i])+",";
        text+=stage[7] ? "c;" : ";";
    }
    return text;
}

struct State {
    std::uint32_t version = 0;  // ShaderPacks::choice_version() built (0: nothing)
    bool ready = false;         // the pack's code and textures are built
    ShaderPacks::Pack pack;
    IDirect3DVertexShader9 *vertex = nullptr;
    std::vector<PassCode> passes;
    // Interface=: the passes from `split` on are drawn after the interface while `over_interface`, their SceneTex a copy
    // of the screen then (`overlay`, the screen's format); without the line `split` is all of them.
    std::size_t split = 0;
    bool over_interface = false;
    IDirect3DTexture9 *overlay = nullptr;
    IDirect3DSurface9 *overlay_surface = nullptr;
    std::vector<IDirect3DTexture9 *> textures;  // managed: they outlive a lost device
    IDirect3DTexture9 *white = nullptr;         // the depth where the card cannot give one: all far
    // The default pool's, for the screen's size.
    UINT width = 0, height = 0;
    IDirect3DTexture9 *scene = nullptr, *depth = nullptr, *solid = nullptr;
    IDirect3DSurface9 *scene_surface = nullptr, *depth_surface = nullptr, *solid_surface = nullptr;
    // ReliefTex (a pass reads the relief): SolidTex before the interface's marks are drawn into it.
    bool relief_wanted = false;
    bool effect_coverage_wanted = false;
    bool effect_coverage_drawn = false;
    IDirect3DTexture9 *relief = nullptr;
    IDirect3DSurface9 *relief_surface = nullptr;
    bool relief_taken = false;
    bool solid_taken = false;  // this frame's: before_effects came
    std::vector<IDirect3DTexture9 *> targets;
    std::vector<IDirect3DSurface9 *> target_surfaces;
    // The shadow map (the pack's Shadow=, while its setting has it on): a depth texture of its own size, and the
    // colour target Direct3D 9 wants beside it. shadow_begin's of this frame: where it stood.
    int shadow_size = 0;  // 0: none asked for
    IDirect3DTexture9 *shadow = nullptr;
    IDirect3DSurface9 *shadow_surface = nullptr, *shadow_color = nullptr;
    bool shadow_drawn = false;
    D3DXMATRIX shadow_view_proj;
    ShaderShadow::Fit shadow_fit;  // this frame's (shadow_keeps)
    float shadow_texel = 0, shadow_depth = 0;
    D3DVIEWPORT9 viewport{};  // the picture's, while the map is drawn
    // The world pass (the pack's World=, while its setting has it on): its pixel shader, the targets it draws
    // into (in targets), a vertex shader for each vertex format the world's drawing uses (null: one that failed),
    // a depth of its own (the game's fixed pipeline rounds a vertex otherwise: its depth would not match).
    IDirect3DPixelShader9 *world = nullptr;
    std::vector<int> world_outputs;
    std::map<DWORD, IDirect3DVertexShader9 *> world_vertices;
    IDirect3DVertexDeclaration9 *instance_layout = nullptr;
    IDirect3DVertexBuffer9 *instance_stream = nullptr;
    unsigned instance_cursor = 0;
    IDirect3DPixelShader9 *depth_pixel = nullptr;
    IDirect3DPixelShader9 *material_pixels[6]{};
    bool overlay_pending = false;
    IDirect3DPixelShader9 *cutout_pixel = nullptr;
    IDirect3DVertexShader9 *instance_shader = nullptr;  // borrowed from world_vertices
    bool instance_failed = false;
    IDirect3DSurface9 *world_depth = nullptr;
    D3DXMATRIX world_view_proj;
    float world_plane[4]{};  // the clip plane as the hook left it (the game's, into the shader's space)
    // Motion: each draw's world matrix by the thing drawn and the draw's number within it, this frame's and the
    // previous one's (a thing's parts are drawn in the same order frame after frame).
    std::map<std::pair<const void *, int>, D3DXMATRIX> world_now, world_before;
    DWORD world_write = 0x100;  // the further targets' colour writes as world_hook last set them
    const void *world_who = nullptr;  // the thing being drawn (null: the land, which does not move)
    int world_index = 0;              // its draws so far
    // Consecutive surfaces of one model use the same transform and material.
    std::optional<D3DXMATRIX> world_transform, world_transform_before;
    std::optional<D3DXVECTOR4> world_material_constant;
    // The land's normals as the map keeps them at its points, a texel a point (managed): for the world pass.
    IDirect3DTexture9 *land = nullptr;
    const void *land_map = nullptr;
    std::uintptr_t land_generation = 0;
    bool smooth_land = false;
    int land_width = 0, land_height = 0;
    // A resource pack's maps of the textures the world pass draws (_n, _s, _e, _e_s; only the packs', and only while
    // the world shader reads them: the game itself never does): by the picture's name (TextureName), each read once
    // (managed; none: null), a few milliseconds of it a frame; which a texture has, found once a frame.
    bool world_maps = false;
    bool world_land = false;
    IDirect3DVertexShader9 *land_vertex = nullptr;
    std::unordered_map<std::wstring, std::array<IDirect3DTexture9 *, 4>> maps;
    struct Seen {
        bool picture = false;  // a picture's own texture (not a gloss, not unnamed)
        bool atlas = false;    // the land's atlas: no picture's name, the maps of its tiles are laid out as it is
        bool back = false;     // the picture is a back overlay
        const std::array<IDirect3DTexture9 *, 4> *maps = nullptr;
    };
    std::unordered_map<IDirect3DBaseTexture9 *, Seen> maps_seen;
    WorldOverlayMaterial<IDirect3DBaseTexture9> overlay_material;
    // The maps of the land's atlases, as this frame found them (their textures belong to CBottomTextureUnion).
    std::unordered_map<IDirect3DBaseTexture9 *, std::array<IDirect3DTexture9 *, 4>> atlas_maps;
    std::chrono::steady_clock::duration maps_spent{};
    // The world pass owns these texture slots and constants until world_end.
    std::array<IDirect3DBaseTexture9 *, 7> world_map_textures{};
    std::array<DWORD, 2> world_map_address{};
    std::optional<std::array<D3DXVECTOR4, 5>> world_map_constants;
    // The world shader reads a resource pack's _s (its smoothness, its metal): the pack lights the shine of a picture
    // that has one, and the game's own gloss is not drawn over it (gloss()). Which pictures have an _s, by name (kept)
    // and by texture (this frame's); black: the gloss's place then.
    bool world_shine = false;
    std::unordered_map<std::wstring, bool> shine_of;
    std::unordered_map<IDirect3DBaseTexture9 *, bool> shine_seen;
    IDirect3DTexture9 *black = nullptr;
    // Where the game's water shows on the screen, for a pass that reads it (WaterMask, WaterSeen): the water drawn
    // again into it, behind the same depth (water_mask_begin).
    bool water_wanted = false;
    IDirect3DTexture9 *water_mask = nullptr;
    IDirect3DSurface9 *water_mask_surface = nullptr;
    IDirect3DSurface9 *water_mask_before = nullptr;  // the target it stood in for
    D3DVIEWPORT9 water_mask_viewport{};
    bool water_mask_drawn = false;  // this frame
    IDirect3DPixelShader9 *lightning_reflection = nullptr;
    IDirect3DVertexShader9 *lightning_vertex = nullptr;
    IDirect3DTexture9 *water_lightning = nullptr;
    IDirect3DSurface9 *water_lightning_surface = nullptr;
    struct MirrorView {
        IDirect3DTexture9 *color = nullptr, *depth = nullptr, *emission = nullptr;
        IDirect3DSurface9 *color_surface = nullptr, *depth_surface = nullptr, *emission_surface = nullptr;
        D3DXMATRIX view_proj{}, inverse{};
        float level = WATER_LEVEL;
        bool drawn = false, emission_ready = false;
    };
    MirrorView water_mirror;
    struct MaterialMirror {
        MirrorView view;
        float level = WATER_LEVEL;
        std::optional<float> replacement;
        unsigned missed = 0, absent = 0;
        float weight = 0;
        bool active = false;
        const MirrorView *sample = nullptr;
    };
    std::array<MaterialMirror, 2> material_mirrors;
    IDirect3DTexture9 *mirror_history = nullptr;
    IDirect3DSurface9 *mirror_history_surface = nullptr;
    bool mirror_history_ready = false;
    MirrorView *drawing_mirror = nullptr;
    IDirect3DSurface9 *mirror_survey = nullptr;
    IDirect3DQuery9 *mirror_survey_ready = nullptr;
    unsigned mirror_survey_cooldown = 0;
    bool mirror_survey_pending = false;
    bool mirror_water = false, mirror_materials = false;
    bool sky_wanted = false;
    bool lab_sky = false;
    IDirect3DTexture9 *sky_atlas = nullptr;
    IDirect3DTexture9 *sky_gloss = nullptr;
    bool mirrored_reflections = false;
    D3DXMATRIX reflection_frustum{};
    float reflection_clip_z = WATER_LEVEL;
    D3DXVECTOR4 bolt_bounds{};
    bool reflection_glow = false;
    bool reflection_metal = false;
    struct ReflectionMaterial {
        IDirect3DTexture9 *shine = nullptr, *emission = nullptr;
    };
    std::unordered_map<std::wstring, ReflectionMaterial> reflection_maps;
    std::unordered_map<IDirect3DBaseTexture9 *, ReflectionMaterial> reflection_maps_seen;
    bool water_lightning_drawn = false;
    CTextureManaged *lightning_texture = nullptr;
    std::vector<SBillboardVertex> lightning_vertices;
    bool world_plane_set = false;
    // The water by the pack (Water=): the engine's vertex shader for the water's vertices and the pack's pixel
    // shader; the picture and the depth just before it (UnderTex, DepthTex: copies, the picture's own are drawn into).
    IDirect3DVertexShader9 *water_vertex = nullptr;
    IDirect3DPixelShader9 *water = nullptr;
    IDirect3DTexture9 *under = nullptr, *depth_copy = nullptr;
    IDirect3DSurface9 *under_surface = nullptr, *depth_copy_surface = nullptr;
    IDirect3DPixelShader9 *copy = nullptr;  // the depth (INTZ) into depth_copy
    D3DXVECTOR4 water_light{0, 0, 0, 0};  // towards the game's light (w: the normal's factor, set by each part)
    // The effects by the pack (Effects=): its code (the prelude, its file) and its files for #include, the profile
    // the card takes (shader model 2: the game's vertex processing goes on); a pixel shader for each kind of draw
    // met (by its stages; null: one the code cannot do).
    std::string effects_source;
    std::shared_ptr<const ShaderPacks::Files> files;
    const char *effects_profile = nullptr;
    std::map<EffectKey, IDirect3DPixelShader9 *> effects;
    // A kind's code being compiled beside the drawing (one at a time; meanwhile such effects are the game's): its
    // stages' key, the compiled code or the compiler's words, since when.
    EffectKey effects_key{};
    std::future<std::pair<std::string, std::string>> effects_build;
    std::chrono::steady_clock::time_point effects_started;
    bool effects_drawing = false;
    IDirect3DStateBlock9 *saved = nullptr;
    // This frame's: the screen and its depth, given back after the passes.
    bool taken = false;
    bool waiting = false;  // the passes before Interface= drawn: the later ones wait for the interface
    IDirect3DSurface9 *screen = nullptr, *screen_depth = nullptr;
    D3DXMATRIX previous_view_proj;
    D3DXVECTOR3 previous_eye{0, 0, 0};
    bool has_previous = false;
    DWORD started = 0;
    DWORD last_frame = 0;  // timeGetTime() of the previous frame's passes
    float frame = 0;
    float history = 0;  // frames drawn since the targets were made (what they keep is the previous frame's)
    std::wstring problem;
};
State g_state;

// Measuring (time_begin): a set of the card's timestamps for each of the last frames (read a few frames later, when
// the card has them: no waiting), and the sums of the frames read.
const bool log_timing = [] {
    const char *value = std::getenv("PBO_SHADER_TIMING");
    return value && value[0] == '1';
}();
bool g_timing = log_timing;
constexpr int timing_sets = 4;
constexpr int timing_parts = int(Part::Count);
struct TimingSet {
    IDirect3DQuery9 *disjoint = nullptr, *frequency = nullptr;
    IDirect3DQuery9 *begin[timing_parts]{}, *end[timing_parts]{};
    bool used[timing_parts]{};
    bool issued = false;
    std::chrono::steady_clock::time_point started[timing_parts];
    double submit_ms[timing_parts]{};
    unsigned world_draw_setups = 0;
};
struct Timing {
    TimingSet sets[timing_sets];
    int now = 0;  // this frame's set
    double sums[timing_parts]{};
    double submit_ms[timing_parts]{};
    int counts[timing_parts]{};
    int frames = 0;
    DWORD started = 0;  // timeGetTime() of the first frame summed
    unsigned world_draw_setups = 0;
    bool broken = false;  // the card gives no timestamps
    // The lights over the same frames: the most a frame collected, of them the camera might see, frames that had
    // more than the collection keeps.
    std::size_t lights_most = 0, lights_seen_most = 0;
    int lights_full = 0;
    int water_parts = 0, water_parts_most = 0;  // the water's parts this frame, the most of a frame
};
Timing g_timing_state;

void timing_drop() {
    for (auto &set : g_timing_state.sets) {
        if (set.disjoint) set.disjoint->Release();
        if (set.frequency) set.frequency->Release();
        set.disjoint = set.frequency = nullptr;
        for (int i = 0; i < timing_parts; ++i) {
            if (set.begin[i]) set.begin[i]->Release();
            if (set.end[i]) set.end[i]->Release();
            set.begin[i] = set.end[i] = nullptr;
            set.used[i] = false;
        }
        set.issued = false;
    }
    g_timing_state = {};
}

const char *part_name(int part) {
    static const char *const names[timing_parts] = {"preparation", "objects", "selection redraw", "terrain", "game shadows",
                                                  "shadow map", "world pass", "water", "effects", "passes", "frame"};
    return names[part];
}

std::size_t format_bytes(D3DFORMAT format) {
    switch (format) {
        case D3DFMT_A16B16G16R16F: return 8;
        case D3DFMT_R5G6B5: return 2;
        default: return 4;
    }
}

// The voxel copy of the map (the pack's Voxels=, while its setting has it on): the grid, its 3D texture (managed: it
// outlives a lost device), the things still to be put into it (a few each frame).
struct VoxelCopy {
    float wanted = 0;  // the pack's voxel size (0: none)
    float built = 0;   // the size the grid was made for
    const void *map = nullptr;
    std::uintptr_t generation = 0;
    ShaderVoxels::Grid grid;
    IDirect3DVolumeTexture9 *texture = nullptr;
    int tx = 0, ty = 0, tz = 0;  // the texture's sides (powers of two over the grid's)
    std::deque<CMatrixMapStatic *> queue;
    std::unordered_set<const CMatrixMapStatic *> queued;
    int scan_in = 0;       // frames till the map's things are looked over again (new ones)
    bool refused = false;  // the card has no such textures (said once)
    bool complete = false;  // the map's things all in it once (then what comes is built later)
    double build_ms = 0;    // the time its things took, and over how many frames (measured)
    int build_frames = 0;
};
VoxelCopy g_voxels;

void voxels_drop() {
    drop(g_voxels.texture);
    g_voxels.grid.reset({});
    g_voxels.queue.clear();
    g_voxels.queued.clear();
    g_voxels.map = nullptr;
    g_voxels.built = 0;
    g_voxels.complete = false;
    g_voxels.build_ms = 0;
    g_voxels.build_frames = 0;
}

// The game settings the drawn pack decides (ShaderPacks::game_settings).
std::uintptr_t g_map_generation = 1;  // (map_changed: a map cleared, another may come at the same address)

bool g_game_fog = true;
bool g_shadows_decided = false;  // g_Config's shadows are the pack's: the person's come back when it stops

void decide_game_settings(bool drawing) {
    const auto decided = [&](const char *name) -> std::optional<bool> {
        if (!drawing) return std::nullopt;
        const auto found = g_state.pack.game.find(name);
        return found == g_state.pack.game.end() ? std::nullopt : std::optional<bool>(found->second);
    };
    g_game_fog = decided("Fog").value_or(true);
    const auto stencil = decided("StencilShadows"), projected = decided("ProjectedShadows");
    if (!stencil && !projected && !g_shadows_decided) return;  // (the person's, as the settings or the console set)
    const auto &values = StandaloneSettings::current();
    g_Config.m_ShowStencilShadows = stencil.value_or(values.stencil_shadows);
    g_Config.m_ShowProjShadows = projected.value_or(values.projected_shadows);
    g_shadows_decided = stencil || projected;
}

void release_frame_surfaces() {
    drop(g_state.screen);
    drop(g_state.screen_depth);
    g_state.taken = false;
    g_state.waiting = false;
}

void release_mirror(State::MirrorView &view) {
    drop(view.color_surface);
    drop(view.depth_surface);
    drop(view.emission_surface);
    drop(view.color);
    drop(view.depth);
    drop(view.emission);
}

void reset_material_mirrors() {
    for (auto &plane : g_state.material_mirrors) {
        plane.active = false;
        plane.weight = 0;
        plane.missed = 0;
        plane.absent = 0;
        plane.replacement.reset();
        plane.sample = nullptr;
    }
    g_state.mirror_survey_pending = false;
    g_state.mirror_survey_cooldown = 0;
    g_state.mirror_history_ready = false;
}

void release_default() {
    drop(g_state.instance_stream);
    g_state.instance_cursor = 0;
    g_state.instance_shader = nullptr;
    reset_material_mirrors();
    drop(g_state.mirror_survey_ready);
    drop(g_state.mirror_survey);
    drop(g_state.mirror_history_surface);
    drop(g_state.mirror_history);
    release_frame_surfaces();
    drop(g_state.scene_surface);
    drop(g_state.depth_surface);
    drop(g_state.solid_surface);
    drop(g_state.relief_surface);
    drop(g_state.relief);
    drop(g_state.water_mask_surface);
    drop(g_state.water_mask);
    release_mirror(g_state.water_mirror);
    for (auto &plane : g_state.material_mirrors) release_mirror(plane.view);
    drop(g_state.water_lightning_surface);
    drop(g_state.water_lightning);
    drop(g_state.scene);
    drop(g_state.depth);
    drop(g_state.solid);
    for (auto *&surface : g_state.target_surfaces) drop(surface);
    for (auto *&texture : g_state.targets) drop(texture);
    g_state.target_surfaces.clear();
    g_state.targets.clear();
    drop(g_state.shadow_surface);
    drop(g_state.shadow_color);
    drop(g_state.shadow);
    g_state.shadow_drawn = false;
    drop(g_state.world_depth);
    drop(g_state.under_surface);
    drop(g_state.under);
    drop(g_state.depth_copy_surface);
    drop(g_state.depth_copy);
    drop(g_state.overlay_surface);
    drop(g_state.overlay);
    drop(g_state.saved);
    g_state.width = g_state.height = 0;
    g_state.has_previous = false;
    g_state.history = 0;
}

void release_code() {
    for (auto &pass : g_state.passes) drop(pass.shader);
    g_state.passes.clear();
    for (auto *&texture : g_state.textures) drop(texture);
    g_state.textures.clear();
    drop(g_state.vertex);
    drop(g_state.sky_gloss);
    drop(g_state.sky_atlas);
    drop(g_state.white);
    drop(g_state.black);
    g_state.world_shine = false;
    drop(g_state.world);
    drop(g_state.land);
    g_state.land_map = nullptr;
    g_state.world_maps = false;
    forget_pack_maps();
    g_state.world_now.clear();
    g_state.world_before.clear();
    for (auto &[format, shader] : g_state.world_vertices) drop(shader);
    g_state.world_vertices.clear();
    drop(g_state.instance_layout);
    drop(g_state.depth_pixel);
    drop(g_state.cutout_pixel);
    for (auto &pixel:g_state.material_pixels) drop(pixel);
    g_state.overlay_pending=false;
    g_state.instance_failed = false;
    g_state.world_outputs.clear();
    drop(g_state.water_vertex);
    drop(g_state.water);
    drop(g_state.lightning_reflection);
    drop(g_state.lightning_vertex);
    drop(g_state.copy);
    if (g_state.effects_build.valid()) g_state.effects_build.wait();
    g_state.effects_build = {};
    for (auto &[key, shader] : g_state.effects) drop(shader);
    g_state.effects.clear();
    g_state.effects_source.clear();
    g_state.effects_profile = nullptr;
    g_state.files.reset();
    g_state.ready = false;
}

void fail(std::wstring why) {
    lgr.error("Shaders: {}")(utils::from_wstring(why));
    g_state.problem = std::move(why);
    release_code();
    release_default();
}

std::wstring wide(const std::string &text) {
    try {
        return utils::to_wstring(text);
    }
    catch (...) {
        return std::wstring(text.begin(), text.end());
    }
}

// A shader's code by what it was compiled from (its entry, its profile, its source).
using CodeByKey = std::map<std::string, std::string>;
std::string code_key(const std::string &source, const char *entry, const char *profile) {
    return std::string(entry) + '\n' + profile + '\n' + source;
}

// A pack chosen in a battle, compiled beside the drawing (the compiler takes seconds for a whole pack: in the drawing
// they were a stop of the battle, of every player's in a network one). The pack drawn so far stays until it is done;
// build() then takes its code from here.
struct Pending {
    std::uint32_t version = 0;  // the choice it was begun for (0: none)
    std::chrono::steady_clock::time_point started;
    std::future<CodeByKey> code;
} g_pending;
const CodeByKey *g_ready_code = nullptr;  // while build() takes such code
bool g_drawn_once = false;                // a frame began in this run: later packs are compiled beside the drawing

std::optional<std::string> compile(const std::string &source, const char *name, const char *entry, const char *profile,
                                   ID3DXInclude *include, std::wstring &error) {
    if (g_ready_code)
        if (const auto found = g_ready_code->find(code_key(source, entry, profile)); found != g_ready_code->end())
            return found->second;
    ID3DXBuffer *code = nullptr, *messages = nullptr;
    const HRESULT result = D3DXCompileShader(source.data(), UINT(source.size()), nullptr, include, entry, profile, 0,
                                             &code, &messages, nullptr);
    std::string text;
    if (messages) text.assign(static_cast<const char *>(messages->GetBufferPointer()), messages->GetBufferSize());
    drop(messages);
    if (FAILED(result) || !code) {
        drop(code);
        while (!text.empty() && (text.back() == '\0' || text.back() == '\n' || text.back() == '\r')) text.pop_back();
        // The first error is enough for the settings' line; test.log has them all.
        lgr.error("Shaders: {} did not compile:\n{}")(name, text);
        const auto line_end = text.find('\n');
        error = wide(line_end == std::string::npos ? text : text.substr(0, line_end));  // (it names the file)
        return std::nullopt;
    }
    std::string bytes(static_cast<const char *>(code->GetBufferPointer()), code->GetBufferSize());
    drop(code);
    return bytes;
}

D3DFORMAT d3d_format(ShaderPacks::Format format) {
    switch (format) {
        case ShaderPacks::Format::RGBA16F: return D3DFMT_A16B16G16R16F;
        case ShaderPacks::Format::RG16F: return D3DFMT_G16R16F;
        case ShaderPacks::Format::R32F: return D3DFMT_R32F;
        default: return D3DFMT_A8R8G8B8;
    }
}

D3DFORMAT display_format() {
    D3DDISPLAYMODE mode{};
    if (FAILED(g_D3D->GetAdapterDisplayMode(D3DADAPTER_DEFAULT, &mode))) return D3DFMT_X8R8G8B8;
    return mode.Format;
}

bool supported(D3DFORMAT format, DWORD usage) {
    return SUCCEEDED(g_D3D->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, display_format(), usage,
                                              D3DRTYPE_TEXTURE, format));
}

// The chosen pack's code and textures; false (and problem) when it cannot be.
bool build() {
    release_code();
    release_default();
    g_state.problem.clear();
    const auto &choice = ShaderPacks::choice();
    const ShaderPacks::Pack *pack = ShaderPacks::find(ShaderPacks::installed(), choice.pack);
    if (!pack) {
        fail(L"no pack " + choice.pack + L" in shaders");
        return false;
    }
    if (!pack->problem.empty()) {
        fail(pack->id + L": " + pack->problem);
        return false;
    }
    if (g_D3DDCaps.PixelShaderVersion < D3DPS_VERSION(3, 0) || g_D3DDCaps.VertexShaderVersion < D3DVS_VERSION(3, 0)) {
        fail(L"the video card has no Shader Model 3");
        return false;
    }
    g_state.pack = *pack;
    g_voxels.wanted = ShaderPacks::voxels_on(*pack, choice.settings) ? pack->voxels.size : 0;
    g_state.shadow_size = ShaderPacks::shadow_on(*pack, choice.settings) ? pack->shadow.size : 0;
    std::string error;
    const auto files = ShaderPacks::load_files(std::filesystem::path(ShaderPacks::folder) / pack->id, error);
    if (!files) {
        fail(pack->id + L": " + wide(error));
        return false;
    }
    std::wstring problem;
    const auto vertex = compile(quad_vs, "quad", "main", "vs_3_0", nullptr, problem);
    if (!vertex || FAILED(g_D3DD->CreateVertexShader(reinterpret_cast<const DWORD *>(vertex->data()), &g_state.vertex))) {
        fail(L"the engine's vertex shader: " + problem);
        return false;
    }
    Include include(*files);
    for (const auto &pass : pack->passes) {
        const std::string name = utils::from_wstring(pass.file);
        // (the scan saw the file; the pack may have changed on disk since)
        const auto text = ShaderPacks::file(*files, pass.file);
        if (!text) {
            fail(pack->id + L": no " + pass.file);
            return false;
        }
        PassCode built;
        built.inputs = ShaderPacks::pass_inputs(*pack, *files, pass);
        if (int(built.inputs.size()) > ShaderPacks::max_pass_pictures) {
            fail(pass.file + L" reads more than " + std::to_wstring(ShaderPacks::max_pass_pictures) +
                 L" targets and textures");
            return false;
        }
        const std::string source = ShaderPacks::prelude(*pack, choice.settings, built.inputs) + "#line 1 \"" + name +
                                   "\"\n" + *text;
        const auto code = compile(source, name.c_str(), pass.entry.c_str(), "ps_3_0", &include, problem);
        if (!code ||
            FAILED(g_D3DD->CreatePixelShader(reinterpret_cast<const DWORD *>(code->data()), &built.shader))) {
            fail(problem.empty() ? wide(name) + L": the video card refused it" : problem);
            return false;
        }
        if (pass.output != "screen")
            built.output = int(std::ranges::find(pack->targets, pass.output, &ShaderPacks::Target::name) -
                               pack->targets.begin());
        g_state.passes.push_back(built);
    }
    g_state.relief_wanted = std::ranges::any_of(g_state.passes, [](const PassCode &p) { return p.inputs.relief; });
    const bool water_lightning =
            std::ranges::any_of(g_state.passes, [](const PassCode &p) { return p.inputs.water_lightning; });
    const auto setting = [&](std::string_view id) {
        const auto line = std::ranges::find(pack->settings, id, &Mods::SettingLine::id);
        return line == pack->settings.end() ? std::wstring{} : ShaderPacks::setting_value(*pack, *line, choice.settings);
    };
    const auto number = [&](std::string_view id) { return std::wcstof(setting(id).c_str(), nullptr); };
    const bool water_reflections = number("REFLECT") > 0;
    const bool lab_pbr = setting("MATERIALS") == L"2" || setting("PBR") == L"2";
    const bool metal_reflections = lab_pbr && number("SURFREFL") > 0;
    g_state.lab_sky = metal_reflections;
    g_state.sky_wanted = (water_lightning || metal_reflections) && setting("SKYREFL") == L"On";
    g_state.mirrored_reflections = water_lightning && setting("REFLSYSTEM") == L"Mirrored";
    g_state.mirror_water = g_state.mirrored_reflections && water_reflections;
    g_state.mirror_materials = g_state.mirrored_reflections && metal_reflections;
    g_state.reflection_glow = g_state.mirrored_reflections && lab_pbr && number("PACKGLOW") > 0;
    g_state.reflection_metal = g_state.mirrored_reflections && lab_pbr && number("NIGHT") > 0 &&
                               (g_D3DDCaps.TextureOpCaps & D3DTEXOPCAPS_DOTPRODUCT3) &&
                               (g_D3DDCaps.PrimitiveMiscCaps & D3DPMISCCAPS_PERSTAGECONSTANT);
    D3DCAPS9 caps{};
    const bool separate_alpha = SUCCEEDED(g_D3DD->GetDeviceCaps(&caps)) &&
                                (caps.PrimitiveMiscCaps & D3DPMISCCAPS_SEPARATEALPHABLEND);
    g_state.effect_coverage_wanted = separate_alpha &&
            std::ranges::any_of(g_state.passes, [](const PassCode &p) { return p.inputs.effect_coverage; });
    g_state.water_wanted = water_lightning ||
                          std::ranges::any_of(g_state.passes, [](const PassCode &p) { return p.inputs.water; });
    if (water_lightning && water_reflections) {
        if (g_state.mirrored_reflections || (separate_alpha && (caps.PrimitiveMiscCaps & D3DPMISCCAPS_BLENDOP))) {
            std::wstring optional_problem;
            const auto code = compile(lightning_reflection_ps, "lightning reflection", "main", "ps_3_0", nullptr,
                                      optional_problem);
            if (code)
                g_D3DD->CreatePixelShader(reinterpret_cast<const DWORD *>(code->data()), &g_state.lightning_reflection);
            const auto vcode = compile(lightning_reflection_vs, "lightning reflection vertex", "main", "vs_3_0",
                                       nullptr, optional_problem);
            if (vcode)
                g_D3DD->CreateVertexShader(reinterpret_cast<const DWORD *>(vcode->data()), &g_state.lightning_vertex);
        }
    }
    g_state.split = pack->interface_from >= 0 ? std::size_t(pack->interface_from) : g_state.passes.size();
    g_state.over_interface = ShaderPacks::interface_on(*pack, choice.settings);
    // The world pass: the pack's code between the engine's prelude and the entry that calls its main.
    if (ShaderPacks::world_on(*pack, choice.settings)) {
        const std::string name = utils::from_wstring(pack->world.file);
        const auto text = ShaderPacks::file(*files, pack->world.file);
        if (!text) {
            fail(pack->id + L": no " + pack->world.file);
            return false;
        }
        if (g_D3DDCaps.NumSimultaneousRTs < pack->world.outputs.size())
            lgr.warning("Shaders: the video card draws into {} targets at once, the world pass wants {}: drawn without it")(
                    g_D3DDCaps.NumSimultaneousRTs, pack->world.outputs.size());
        else {
            const std::string source = ShaderPacks::world_prelude(*pack, choice.settings) + "#line 1 \"" + name +
                                       "\"\n" + *text + ShaderPacks::world_wrapper(*pack);
            const auto code = compile(source, name.c_str(), ShaderPacks::world_entry, "ps_3_0", &include, problem);
            if (!code ||
                FAILED(g_D3DD->CreatePixelShader(reinterpret_cast<const DWORD *>(code->data()), &g_state.world))) {
                fail(problem.empty() ? wide(name) + L": the video card refused it" : problem);
                return false;
            }
            // (a resource pack's maps only for a world shader that reads one: the compiler leaves out the rest)
            ID3DXConstantTable *table = nullptr;
            if (SUCCEEDED(D3DXGetShaderConstantTable(reinterpret_cast<const DWORD *>(code->data()), &table))) {
                for (const char *map : {"PBO_MapN", "PBO_MapS", "PBO_MapE", "PBO_MapES", "PBO_MapTex",
                                        "PBO_MapBackE", "PBO_MapBackMask", "PBO_BackUV0", "PBO_BackUV1"})
                    if (table->GetConstantByName(nullptr, map)) g_state.world_maps = true;
                g_state.world_shine = table->GetConstantByName(nullptr, "PBO_MapS") != nullptr;
                table->Release();
            }
            for (const auto &output : pack->world.outputs)
                g_state.world_outputs.push_back(int(
                        std::ranges::find(pack->targets, output, &ShaderPacks::Target::name) - pack->targets.begin()));
        }
    }
    // The water: the engine's vertex shader (the game's light on it, its reflection's place, its fog), the pack's
    // code between the prelude and the entry that calls its main.
    if (ShaderPacks::water_on(*pack, choice.settings)) {
        const std::string name = utils::from_wstring(pack->water.file);
        const auto text = ShaderPacks::file(*files, pack->water.file);
        const auto vertex_code = compile(water_vs, "water vertex", "main", "vs_3_0", nullptr, problem);
        if (!vertex_code || FAILED(g_D3DD->CreateVertexShader(reinterpret_cast<const DWORD *>(vertex_code->data()),
                                                              &g_state.water_vertex))) {
            fail(L"the engine's water vertex shader: " + problem);
            return false;
        }
        const auto code = text ? compile(ShaderPacks::water_prelude(*pack, choice.settings) + "#line 1 \"" + name +
                                                 "\"\n" + *text + ShaderPacks::water_wrapper(),
                                         name.c_str(), ShaderPacks::water_entry, "ps_3_0", &include, problem)
                               : std::optional<std::string>{};
        if (!code || FAILED(g_D3DD->CreatePixelShader(reinterpret_cast<const DWORD *>(code->data()), &g_state.water))) {
            fail(!text ? pack->id + L": no " + pack->water.file
                       : problem.empty() ? wide(name) + L": the video card refused it" : problem);
            return false;
        }
    }
    // The effects: built for each kind of draw as it comes; once now (a plain one) so that an error is said at once,
    // in the first shader model 2 profile the card takes.
    if (ShaderPacks::effects_on(*pack, choice.settings)) {
        const std::string name = utils::from_wstring(pack->effects.file);
        const auto text = ShaderPacks::file(*files, pack->effects.file);
        if (!text) {
            fail(pack->id + L": no " + pack->effects.file);
            return false;
        }
        g_state.effects_source = ShaderPacks::effects_prelude(*pack, choice.settings) + "#line 1 \"" + name + "\"\n" + *text;
        ShaderPacks::Stages plain{};
        plain[0] = {D3DTOP_MODULATE, D3DTA_TEXTURE, D3DTA_DIFFUSE, D3DTOP_MODULATE, D3DTA_TEXTURE, D3DTA_DIFFUSE, false};
        const auto combine = ShaderPacks::combiner(plain);
        const std::string source = g_state.effects_source + ShaderPacks::effects_wrapper(plain, *combine);
        std::wstring first_problem;
        for (const char *profile : {"ps_2_a", "ps_2_b", "ps_2_0"}) {
            const auto code = compile(source, name.c_str(), ShaderPacks::effects_entry, profile, &include, problem);
            if (first_problem.empty()) first_problem = problem;
            IDirect3DPixelShader9 *shader = nullptr;
            if (code && SUCCEEDED(g_D3DD->CreatePixelShader(reinterpret_cast<const DWORD *>(code->data()), &shader))) {
                drop(shader);
                g_state.effects_profile = profile;
                break;
            }
        }
        if (!g_state.effects_profile) {
            fail(first_problem.empty() ? wide(name) + L": the video card refused it" : first_problem);
            return false;
        }
        lgr.notice("Shaders: the effects in {}")(g_state.effects_profile);
    }
    if (g_state.water || g_state.effects_profile) {
        const auto code = compile(copy_ps, "depth copy", "main", "ps_3_0", nullptr, problem);
        if (code) g_D3DD->CreatePixelShader(reinterpret_cast<const DWORD *>(code->data()), &g_state.copy);
        g_state.files = std::make_shared<const ShaderPacks::Files>(*files);
    }
    for (const auto &texture : pack->textures) {
        const auto found = files->find(texture.file);
        if (found == files->end()) {
            fail(pack->id + L": no " + texture.file);
            return false;
        }
        const std::string &bytes = found->second;
        IDirect3DTexture9 *made = nullptr;
        if (FAILED(D3DXCreateTextureFromFileInMemoryEx(g_D3DD, bytes.data(), UINT(bytes.size()), D3DX_DEFAULT_NONPOW2,
                                                       D3DX_DEFAULT_NONPOW2, D3DX_DEFAULT, 0, D3DFMT_UNKNOWN,
                                                       D3DPOOL_MANAGED, D3DX_DEFAULT, D3DX_DEFAULT, 0, nullptr, nullptr,
                                                       &made))) {
            fail(texture.file + L": not an image the game can read");
            return false;
        }
        g_state.textures.push_back(made);
    }
    if (SUCCEEDED(g_D3DD->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_state.white, nullptr))) {
        D3DLOCKED_RECT locked;
        if (SUCCEEDED(g_state.white->LockRect(0, &locked, nullptr, 0))) {
            *static_cast<DWORD *>(locked.pBits) = 0xffffffff;
            g_state.white->UnlockRect(0);
        }
    }
    if (g_state.world_shine &&
        SUCCEEDED(g_D3DD->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_state.black, nullptr))) {
        D3DLOCKED_RECT locked;
        if (SUCCEEDED(g_state.black->LockRect(0, &locked, nullptr, 0))) {
            *static_cast<DWORD *>(locked.pBits) = 0xff000000;
            g_state.black->UnlockRect(0);
        }
    }
    g_state.ready = true;
    lgr.notice("Shaders: {} ({} passes) built")(utils::from_wstring(pack->id), g_state.passes.size());
    return true;
}

// On another thread: the code build() will ask for this pack and its settings, each made from the very sources
// build() makes (by their keys); what does not compile is left out, build() then says why. No call of the device.
CodeByKey precompile(ShaderPacks::Pack pack, Mods::SettingValues settings, DWORD simultaneous) {
    CodeByKey out;
    std::string error;
    const auto files = ShaderPacks::load_files(std::filesystem::path(ShaderPacks::folder) / pack.id, error);
    if (!files) return out;
    Include include(*files);
    const auto add = [&](const std::string &source, const char *entry, const char *profile, ID3DXInclude *with) {
        ID3DXBuffer *code = nullptr;
        if (SUCCEEDED(D3DXCompileShader(source.data(), UINT(source.size()), nullptr, with, entry, profile, 0, &code,
                                        nullptr, nullptr)) &&
            code)
            out.emplace(code_key(source, entry, profile),
                        std::string(static_cast<const char *>(code->GetBufferPointer()), code->GetBufferSize()));
        drop(code);
    };
    const auto headed = [](const std::wstring &file, const std::string &text) {
        return "#line 1 \"" + utils::from_wstring(file) + "\"\n" + text;
    };
    add(quad_vs, "main", "vs_3_0", nullptr);
    for (const auto &pass : pack.passes)
        if (const auto text = ShaderPacks::file(*files, pass.file))
            add(ShaderPacks::prelude(pack, settings, ShaderPacks::pass_inputs(pack, *files, pass)) + headed(pass.file, *text),
                pass.entry.c_str(), "ps_3_0", &include);
    if (ShaderPacks::world_on(pack, settings) && simultaneous >= pack.world.outputs.size())
        if (const auto text = ShaderPacks::file(*files, pack.world.file))
            add(ShaderPacks::world_prelude(pack, settings) + headed(pack.world.file, *text) +
                        ShaderPacks::world_wrapper(pack),
                ShaderPacks::world_entry, "ps_3_0", &include);
    const bool water = ShaderPacks::water_on(pack, settings), effects = ShaderPacks::effects_on(pack, settings);
    if (water) {
        add(water_vs, "main", "vs_3_0", nullptr);
        if (const auto text = ShaderPacks::file(*files, pack.water.file))
            add(ShaderPacks::water_prelude(pack, settings) + headed(pack.water.file, *text) + ShaderPacks::water_wrapper(),
                ShaderPacks::water_entry, "ps_3_0", &include);
    }
    if (effects)
        if (const auto text = ShaderPacks::file(*files, pack.effects.file)) {
            ShaderPacks::Stages plain{};
            plain[0] = {D3DTOP_MODULATE, D3DTA_TEXTURE, D3DTA_DIFFUSE, D3DTOP_MODULATE, D3DTA_TEXTURE, D3DTA_DIFFUSE, false};
            if (const auto combine = ShaderPacks::combiner(plain))
                add(ShaderPacks::effects_prelude(pack, settings) + headed(pack.effects.file, *text) +
                            ShaderPacks::effects_wrapper(plain, *combine),
                    ShaderPacks::effects_entry, "ps_2_a", &include);
        }
    if (water || effects) add(copy_ps, "main", "ps_3_0", nullptr);
    return out;
}

// The shadow map's depth texture and the colour target beside it (one that keeps nothing where the card has such;
// else the smallest it gives). Without them the pack draws as with no map (ShadowInfo.w 0).
void make_shadow() {
    if (g_state.shadow_size <= 0) return;
    const UINT size = std::min({UINT(g_state.shadow_size), UINT(g_D3DDCaps.MaxTextureWidth),
                                UINT(g_D3DDCaps.MaxTextureHeight)});
    if (!supported(intz, D3DUSAGE_DEPTHSTENCIL) ||
        FAILED(g_D3DD->CreateTexture(size, size, 1, D3DUSAGE_DEPTHSTENCIL, intz, D3DPOOL_DEFAULT, &g_state.shadow,
                                     nullptr)) ||
        FAILED(g_state.shadow->GetSurfaceLevel(0, &g_state.shadow_surface))) {
        drop(g_state.shadow_surface);
        drop(g_state.shadow);
        lgr.warning("Shaders: no depth texture for the shadow map: drawn without it");
        return;
    }
    for (const D3DFORMAT format : {null_format, D3DFMT_R5G6B5, D3DFMT_X8R8G8B8, D3DFMT_A8R8G8B8}) {
        if (FAILED(g_D3D->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, display_format(), D3DUSAGE_RENDERTARGET,
                                            D3DRTYPE_SURFACE, format)))
            continue;
        if (SUCCEEDED(g_D3DD->CreateRenderTarget(size, size, format, D3DMULTISAMPLE_NONE, 0, FALSE,
                                                 &g_state.shadow_color, nullptr)))
            break;
        drop(g_state.shadow_color);
    }
    if (!g_state.shadow_color) {
        drop(g_state.shadow_surface);
        drop(g_state.shadow);
        lgr.warning("Shaders: no target for the shadow map: drawn without it");
        return;
    }
    g_state.shadow_size = int(size);
}

// The textures of the screen's size; false (and problem) when the card cannot make them.
constexpr UINT mirror_survey_width = 48, mirror_survey_height = 27;

bool make_surfaces(UINT width, UINT height) {
    release_default();
    // The picture in half floats where the card blends into them: what the effects add over a bright place (a day's
    // sky) is kept whole, not cut at white, so a pack sees it as over anything else (8 bits: as before).
    // (and reads them smoothly: the passes do)
    const D3DFORMAT picture = supported(D3DFMT_A16B16G16R16F, D3DUSAGE_RENDERTARGET | D3DUSAGE_QUERY_FILTER |
                                                                      D3DUSAGE_QUERY_POSTPIXELSHADER_BLENDING)
                                      ? D3DFMT_A16B16G16R16F
                                      : D3DFMT_A8R8G8B8;
    if (FAILED(g_D3DD->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, picture, D3DPOOL_DEFAULT,
                                     &g_state.scene, nullptr)) ||
        FAILED(g_state.scene->GetSurfaceLevel(0, &g_state.scene_surface))) {
        fail(L"no texture for the picture (video memory?)");
        return false;
    }
    if (FAILED(g_D3DD->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, picture, D3DPOOL_DEFAULT,
                                     &g_state.solid, nullptr)) ||
        FAILED(g_state.solid->GetSurfaceLevel(0, &g_state.solid_surface))) {
        fail(L"no texture for the picture without the effects (video memory?)");
        return false;
    }
    // (without it the relief reads SolidTex, marks and all)
    if (g_state.relief_wanted &&
        (FAILED(g_D3DD->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, picture, D3DPOOL_DEFAULT,
                                      &g_state.relief, nullptr)) ||
         FAILED(g_state.relief->GetSurfaceLevel(0, &g_state.relief_surface)))) {
        drop(g_state.relief);
        lgr.warning("Shaders: no texture for the relief's picture: it reads the interface's marks too");
    }
    // (without it all at the water's level counts as water)
    if (g_state.water_wanted &&
        (FAILED(g_D3DD->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
                                      &g_state.water_mask, nullptr)) ||
         FAILED(g_state.water_mask->GetSurfaceLevel(0, &g_state.water_mask_surface)))) {
        drop(g_state.water_mask);
        lgr.warning("Shaders: no texture for where the water shows: all at the water's level counts as water");
    }
    if (!g_state.mirrored_reflections && g_state.water_mask && g_state.lightning_reflection && g_state.lightning_vertex &&
        (FAILED(g_D3DD->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, picture,
                                     D3DPOOL_DEFAULT, &g_state.water_lightning, nullptr)) ||
         FAILED(g_state.water_lightning->GetSurfaceLevel(0, &g_state.water_lightning_surface)))) {
        drop(g_state.water_lightning);
        lgr.warning("Shaders: no render target for screen-space lightning reflections");
    }
    const auto make_mirror = [&](State::MirrorView &view) {
        const UINT w = std::max(width / 2, 1u), h = std::max(height / 2, 1u);
        const auto texture = [&](DWORD usage, D3DFORMAT format, auto *&out, auto *&surface) {
            return SUCCEEDED(g_D3DD->CreateTexture(w, h, 1, usage, format, D3DPOOL_DEFAULT, &out, nullptr)) &&
                   SUCCEEDED(out->GetSurfaceLevel(0, &surface));
        };
        if (!supported(intz, D3DUSAGE_DEPTHSTENCIL) ||
            !texture(D3DUSAGE_RENDERTARGET, picture, view.color, view.color_surface) ||
            !texture(D3DUSAGE_DEPTHSTENCIL, intz, view.depth, view.depth_surface) ||
            !texture(D3DUSAGE_RENDERTARGET, picture, view.emission, view.emission_surface)) {
            release_mirror(view);
            lgr.warning("Shaders: no target for a mirrored view");
        }
    };
    if (g_state.mirror_water) make_mirror(g_state.water_mirror);
    if (g_state.mirror_materials) {
        for (auto &plane : g_state.material_mirrors) make_mirror(plane.view);
        if (FAILED(g_D3DD->CreateRenderTarget(mirror_survey_width, mirror_survey_height, D3DFMT_A8R8G8B8,
                                               D3DMULTISAMPLE_NONE, 0, TRUE, &g_state.mirror_survey, nullptr)) ||
            FAILED(g_D3DD->CreateQuery(D3DQUERYTYPE_EVENT, &g_state.mirror_survey_ready))) {
            drop(g_state.mirror_survey);
            drop(g_state.mirror_survey_ready);
            lgr.warning("Shaders: no readback target for LabPBR reflection planes");
        }
    }
    // The depth the passes read (INTZ: every card of the last 15 years); without it a depth surface of our own.
    if (supported(intz, D3DUSAGE_DEPTHSTENCIL) &&
        SUCCEEDED(g_D3DD->CreateTexture(width, height, 1, D3DUSAGE_DEPTHSTENCIL, intz, D3DPOOL_DEFAULT, &g_state.depth,
                                        nullptr)))
        g_state.depth->GetSurfaceLevel(0, &g_state.depth_surface);
    else {
        drop(g_state.depth);
        lgr.warning("Shaders: the video card gives no depth texture (INTZ): passes see everything far");
        if (FAILED(g_D3DD->CreateDepthStencilSurface(width, height, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, TRUE,
                                                     &g_state.depth_surface, nullptr))) {
            fail(L"no depth surface for the picture");
            return false;
        }
    }
    for (const auto &target : g_state.pack.targets) {
        // (read smoothly by the passes: a format the card cannot filter would read as nothing)
        D3DFORMAT format = d3d_format(target.format);
        DWORD usage = D3DUSAGE_RENDERTARGET | D3DUSAGE_QUERY_FILTER;
        if (g_state.mirror_materials && target.name == "SRefl") usage |= D3DUSAGE_QUERY_POSTPIXELSHADER_BLENDING;
        if (!supported(format, usage)) format = D3DFMT_A8R8G8B8;
        const UINT w = target.width ? UINT(target.width) : std::max(1u, UINT(float(width) * target.scale + 0.5f));
        const UINT h = target.height ? UINT(target.height) : std::max(1u, UINT(float(height) * target.scale + 0.5f));
        IDirect3DTexture9 *texture = nullptr;
        IDirect3DSurface9 *surface = nullptr;
        if (FAILED(g_D3DD->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, format, D3DPOOL_DEFAULT, &texture, nullptr)) ||
            FAILED(texture->GetSurfaceLevel(0, &surface))) {
            drop(texture);
            fail(L"no texture for the target " + wide(target.name) + L" (video memory?)");
            return false;
        }
        g_state.targets.push_back(texture);
        g_state.target_surfaces.push_back(surface);
        if (g_state.mirror_materials && target.name == "SRefl" &&
            std::ranges::any_of(g_state.passes, [](const PassCode &pass) { return pass.inputs.mirror_history; }) &&
            (FAILED(g_D3DD->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, format, D3DPOOL_DEFAULT,
                                          &g_state.mirror_history, nullptr)) ||
             FAILED(g_state.mirror_history->GetSurfaceLevel(0, &g_state.mirror_history_surface)))) {
            drop(g_state.mirror_history);
        }
        // Black at first: a pass that reads what a target kept from the previous frame finds nothing there.
        g_D3DD->SetRenderTarget(0, surface);
        g_D3DD->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.0f, 0);
    }
    if (FAILED(g_D3DD->CreateStateBlock(D3DSBT_ALL, &g_state.saved))) {
        fail(L"no state block");
        return false;
    }
    make_shadow();
    // The water's and the effects' copies: the picture before the water, the depth.
    if (g_state.water && (FAILED(g_D3DD->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, picture, D3DPOOL_DEFAULT,
                                                       &g_state.under, nullptr)) ||
                          FAILED(g_state.under->GetSurfaceLevel(0, &g_state.under_surface)))) {
        drop(g_state.under);
        lgr.warning("Shaders: no texture for the picture under the water: the water sees black there");
    }
    if ((g_state.water || g_state.effects_profile) && g_state.depth && g_state.copy &&
        supported(D3DFMT_R32F, D3DUSAGE_RENDERTARGET) &&
        (FAILED(g_D3DD->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT,
                                      &g_state.depth_copy, nullptr)) ||
         FAILED(g_state.depth_copy->GetSurfaceLevel(0, &g_state.depth_copy_surface)))) {
        drop(g_state.depth_copy);
        lgr.warning("Shaders: no texture for a copy of the depth: the water and the effects see everything far");
    }
    // The screen under the passes after Interface=, in its own format (a copy of it: no conversion).
    D3DFORMAT screen_format = display_format();
    if (IDirect3DSurface9 *back = nullptr; SUCCEEDED(g_D3DD->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back))) {
        D3DSURFACE_DESC desc{};
        if (SUCCEEDED(back->GetDesc(&desc))) screen_format = desc.Format;
        drop(back);
    }
    if (g_state.split < g_state.passes.size() &&
        (FAILED(g_D3DD->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, screen_format, D3DPOOL_DEFAULT,
                                      &g_state.overlay, nullptr)) ||
         FAILED(g_state.overlay->GetSurfaceLevel(0, &g_state.overlay_surface)))) {
        drop(g_state.overlay);
        fail(L"no texture for the screen under the interface's passes (video memory?)");
        return false;
    }
    if (g_state.world) {
        for (const D3DFORMAT format : {D3DFMT_D24S8, D3DFMT_D24X8, D3DFMT_D16})
            if (SUCCEEDED(g_D3DD->CreateDepthStencilSurface(width, height, format, D3DMULTISAMPLE_NONE, 0, TRUE,
                                                            &g_state.world_depth, nullptr)))
                break;
        if (!g_state.world_depth) lgr.warning("Shaders: no depth surface for the world pass: drawn without it");
    }
    g_state.width = width;
    g_state.height = height;
    if (g_timing) {
        // The video memory of the textures the pack draws with (the default pool's).
        const std::size_t pixels = std::size_t(width) * height;
        std::size_t bytes = pixels * (2 * format_bytes(picture) + 4);  // the picture, SolidTex, the depth
        for (auto *texture : g_state.targets) {
            D3DSURFACE_DESC desc{};
            texture->GetLevelDesc(0, &desc);
            bytes += std::size_t(desc.Width) * desc.Height * format_bytes(desc.Format);
        }
        if (g_state.shadow) bytes += std::size_t(g_state.shadow_size) * g_state.shadow_size * 4;
        if (g_state.world_depth) bytes += pixels * 4;
        if (g_state.under) bytes += pixels * format_bytes(picture);
        if (g_state.depth_copy) bytes += pixels * 4;
        if (g_state.water_lightning) bytes += pixels * 8;
        if (g_state.water_mirror.color) bytes += pixels * 5;
        if (g_state.mirror_history) {
            D3DSURFACE_DESC desc{};
            g_state.mirror_history->GetLevelDesc(0, &desc);
            bytes += std::size_t(desc.Width) * desc.Height * format_bytes(desc.Format);
        }
        for (const auto &plane : g_state.material_mirrors)
            if (plane.view.color) bytes += pixels * 5;
        if (g_state.overlay) bytes += pixels * 4;
        lgr.notice("Shaders: {}x{}: the pack's textures {:.1f} MB of video memory")(width, height,
                                                                                   double(bytes) / (1024.0 * 1024.0));
    }
    return true;
}

D3DXVECTOR4 color(DWORD argb, float w = 0) {
    return {float((argb >> 16) & 0xff) / 255.0f, float((argb >> 8) & 0xff) / 255.0f, float(argb & 0xff) / 255.0f, w};
}

// The colour of the map's sky just above the horizon: its skybox's four sides averaged over the band a camera sees
// there (DrawSky draws a side down to about 0.55 of its height), the lower the more. A map's sky colour (its fog's)
// may be far from its sky (Module: a dark brown under a bright orange one). w: 1 from the skybox, 0 the sky colour
// standing in (no skybox, or its pictures in a format not read here). Worked out once per map and sky.
struct Horizon {
    const void *key[7]{};
    D3DXVECTOR4 color{0, 0, 0, 0};
    int tries = 0;  // frames its skybox could not be read (a texture lost just then): tried again for a while
};
Horizon g_horizon;
constexpr int sky_side = 256;

// Reuse the CPU copy already read for the horizon. Each wall can be a flipped subrectangle.
bool copy_sky_wall(int index, const SSkyTex &side, const D3DLOCKED_RECT &src, const D3DSURFACE_DESC &desc) {
    RECT rect{index * sky_side, 0, (index + 1) * sky_side, sky_side};
    D3DLOCKED_RECT dst{};
    if (FAILED(g_state.sky_atlas->LockRect(0, &dst, &rect, 0))) return false;
    const auto pixel = [](float a, float b, int i, UINT size) {
        return std::clamp(int((a + (b - a) * ((float(i) + 0.5f) / sky_side)) * float(size)), 0, int(size) - 1);
    };
    for (int y = 0; y < sky_side; ++y) {
        const int row = pixel(side.v0, side.v1, y, desc.Height);
        const auto *in = reinterpret_cast<const DWORD *>(static_cast<const BYTE *>(src.pBits) + row * src.Pitch);
        auto *out = reinterpret_cast<DWORD *>(static_cast<BYTE *>(dst.pBits) + y * dst.Pitch);
        for (int x = 0; x < sky_side; ++x) out[x] = in[pixel(side.u0, side.u1, x, desc.Width)];
    }
    return SUCCEEDED(g_state.sky_atlas->UnlockRect(0));
}

// Legacy gloss stages accept two coordinates. Project the sky hemisphere onto a disk once per sky.
void build_gloss_sky() {
    constexpr int size = 2 * sky_side;
    IDirect3DTexture9 *disk = nullptr;
    if (FAILED(g_D3DD->CreateTexture(size, size, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &disk, nullptr))) return;
    D3DLOCKED_RECT src{}, dst{};
    if (FAILED(g_state.sky_atlas->LockRect(0, &src, nullptr, D3DLOCK_READONLY)) ||
        FAILED(disk->LockRect(0, &dst, nullptr, 0))) {
        if (src.pBits) g_state.sky_atlas->UnlockRect(0);
        drop(disk);
        return;
    }
    for (int j = 0; j < size; ++j) {
        auto *row = reinterpret_cast<DWORD *>(static_cast<BYTE *>(dst.pBits) + j * dst.Pitch);
        for (int i = 0; i < size; ++i) {
            const float x = (float(i) + 0.5f) / sky_side - 1, y = (float(j) + 0.5f) / sky_side - 1;
            const float z = std::sqrt(std::max(0.f, 1 - x*x - y*y));
            const bool side = std::abs(x) > std::abs(y);
            const int face = side ? (x > 0 ? SKY_RITE : SKY_LEFT) : (y > 0 ? SKY_FORE : SKY_BACK);
            const float u = side ? -y / x : x / y;
            const float v = -z / std::max(std::abs(x), std::abs(y));
            const auto pixel = [](float t) { return std::clamp(int((1 + t) * (sky_side / 2)), 0, sky_side - 1); };
            const auto *wall = reinterpret_cast<const DWORD *>(static_cast<const BYTE *>(src.pBits) + pixel(v) * src.Pitch);
            row[i] = wall[face * sky_side + pixel(u)];
        }
    }
    g_state.sky_atlas->UnlockRect(0);
    disk->UnlockRect(0);
    g_state.sky_gloss = disk;
}

void update_horizon(CMatrixMap &map) {
    const void *key[7] = {reinterpret_cast<const void *>(g_map_generation), &map, map.m_SkyTex[0].tex, map.m_SkyTex[1].tex, map.m_SkyTex[2].tex, map.m_SkyTex[3].tex,
                          reinterpret_cast<const void *>(std::uintptr_t(map.m_SkyColor) ^
                                                         (std::uintptr_t(g_Config.m_SkyBox) << 24))};
    const bool need_sky = g_state.sky_wanted && g_Config.m_SkyBox && map.m_SkyTex[0].tex;
    const bool same_sky = std::equal(std::begin(key), std::end(key), std::begin(g_horizon.key));
    if (!same_sky) g_horizon.tries = 0;
    else if (g_horizon.tries > 120 || (g_horizon.tries == 0 && (!need_sky || g_state.sky_atlas))) return;
    drop(g_state.sky_gloss);
    drop(g_state.sky_atlas);
    if (need_sky)
        g_D3DD->CreateTexture(4 * sky_side, sky_side, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                              &g_state.sky_atlas, nullptr);
    int walls = 0;
    std::copy(std::begin(key), std::end(key), std::begin(g_horizon.key));
    g_horizon.color = color(map.m_SkyColor, 0);
    D3DXVECTOR3 sum{0, 0, 0};
    float weight = 0;
    bool sides = false;
    for (int index = 0; index < 4; ++index) {
        const SSkyTex &side = map.m_SkyTex[index];
        if (g_Config.m_SkyBox == 0 || !side.tex) continue;
        sides = true;
        IDirect3DTexture9 *texture = side.tex->Tex();
        IDirect3DSurface9 *source = nullptr, *copy = nullptr;
        D3DSURFACE_DESC desc{};
        // A plain 32-bit copy of it in system memory, whatever its format (the low quality sky's: compressed).
        if (!texture || FAILED(texture->GetSurfaceLevel(0, &source)) || FAILED(source->GetDesc(&desc)) ||
            FAILED(g_D3DD->CreateOffscreenPlainSurface(desc.Width, desc.Height, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM,
                                                       &copy, nullptr)) ||
            FAILED(D3DXLoadSurfaceFromSurface(copy, nullptr, nullptr, source, nullptr, nullptr, D3DX_FILTER_NONE, 0))) {
            drop(source);
            drop(copy);
            continue;
        }
        drop(source);
        D3DLOCKED_RECT locked{};
        if (SUCCEEDED(copy->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
            if (g_state.sky_atlas && copy_sky_wall(index, side, locked, desc)) ++walls;
            for (int j = 0; j < 16; ++j) {
                const float down = 0.40f + 0.16f * (float(j) + 0.5f) / 16.0f;  // of the side's height, from its top
                const float v = side.v0 + (side.v1 - side.v0) * down;
                const int y = std::clamp(int(v * float(desc.Height)), 0, int(desc.Height) - 1);
                const auto *row = reinterpret_cast<const DWORD *>(static_cast<const BYTE *>(locked.pBits) +
                                                                  std::size_t(y) * std::size_t(locked.Pitch));
                const float w = 0.5f + float(j) / 16.0f;
                for (int i = 0; i < 32; ++i) {
                    const float u = side.u0 + (side.u1 - side.u0) * (float(i) + 0.5f) / 32.0f;
                    const DWORD c = row[std::clamp(int(u * float(desc.Width)), 0, int(desc.Width) - 1)];
                    sum += D3DXVECTOR3(float((c >> 16) & 0xff), float((c >> 8) & 0xff), float(c & 0xff)) * (w / 255.0f);
                    weight += w;
                }
            }
            copy->UnlockRect();
        }
        drop(copy);
    }
    if (weight > 0) {
        const D3DXVECTOR3 average = sum / weight;
        g_horizon.color = {average.x, average.y, average.z, 1};
    }
    // A skybox there but none of it read: again on the next frames (said once it is read, or given up).
    if (walls != 4) drop(g_state.sky_atlas);
    else build_gloss_sky();
    if ((sides && weight <= 0) || (need_sky && !g_state.sky_atlas)) {
        if (++g_horizon.tries <= 120) return;
    }
    else g_horizon.tries = 0;
    lgr.notice("Shaders: the sky at the horizon {:.2f} {:.2f} {:.2f} ({})")(
            g_horizon.color.x, g_horizon.color.y, g_horizon.color.z, weight > 0 ? "its skybox" : "its sky colour");
}

// This frame's constants as constants() set them: the passes after Interface= are given the same (constants() moves
// the frame on: the previous camera, the time's step, the lights collected).
// (to the last register a pass reads, the mods' numbers' c143: the shadow's colour, the horizon, the shadow map's
// matrix and the rest past the lights are given again too)
constexpr int constants_count = 144;
static_assert(constants_count >= lights_register + 1 + 3 * ShaderLights::max_lights);
std::array<D3DXVECTOR4, constants_count> g_constants{};

void put_constants(int reg, const float *values, int count) {
    g_D3DD->SetPixelShaderConstantF(UINT(reg), values, UINT(count));
    if (reg >= 0 && reg + count <= int(g_constants.size())) std::memcpy(&g_constants[reg].x, values, sizeof(float) * 4 * count);
}

void again_constants() {
    g_D3DD->SetPixelShaderConstantF(1, &g_constants[1].x, UINT(g_constants.size() - 1));  // (0: each pass's own)
}

void constants(const CMatrixMap &map) {
    const auto set = [](int reg, const D3DXVECTOR4 &value) { put_constants(reg, &value.x, 1); };
    const auto matrix = [](int reg, const D3DXMATRIX &value) { put_constants(reg, &value._11, 4); };
    const auto &camera = map.m_Camera;
    const D3DXMATRIX &view = camera.GetViewMatrix();
    const D3DXMATRIX &proj = camera.GetProjMatrix();
    D3DXMATRIX view_proj = view * proj, inverse;
    if (!D3DXMatrixInverse(&inverse, nullptr, &view_proj)) D3DXMatrixIdentity(&inverse);
    const float w = float(g_state.width), h = float(g_state.height);
    set(1, {w, h, 1.0f / w, 1.0f / h});
    const DWORD now = timeGetTime();
    const float seconds = float(now - g_state.started) / 1000.0f;
    const float step = g_state.last_frame ? std::min(float(now - g_state.last_frame) / 1000.0f, 1.0f) : 0.0f;
    g_state.last_frame = now;
    set(2, {seconds, float(map.GetTime()) / 1000.0f, g_state.frame, step});
    static_assert(ShaderPacks::max_mod_values == 8);
    put_constants(142, ShaderPacks::mod_value_registers(), 2);  // the mods' numbers (ShaderValue=: MOD_<NAME>)
    const D3DXVECTOR3 &eye = camera.GetFrustumCenter();
    set(3, {eye.x, eye.y, eye.z, 1});
    set(4, {-map.m_LightMain.x, -map.m_LightMain.y, -map.m_LightMain.z, 0});
    set(5, color(map.m_LightMainColor, 1));
    set(6, color(map.m_AmbientColor, 1));
    const bool fog = FLAG(map.m_Flags, MMFLAG_FOG_ON);
    set(7, color(map.m_SkyColor, fog ? 1.0f : 0.0f));
    set(8, {float(MAX_VIEW_DISTANCE * FOG_NEAR_K), float(MAX_VIEW_DISTANCE * FOG_FAR_K), MAX_VIEW_DISTANCE, 0});
    const float near_plane = proj._33 != 0 ? -proj._43 / proj._33 : 1.0f;
    const float far_plane = proj._33 != 1 ? proj._43 / (1.0f - proj._33) : MAX_VIEW_DISTANCE;
    set(9, {proj._33, proj._43, near_plane, far_plane});
    set(10, {FLAG(map.m_Flags, MMFLAG_PAUSE) ? 1.0f : 0.0f, StandaloneSettings::current().view_scale(), g_state.history,
             g_state.solid_taken ? 1.0f : 0.0f});
    set(11, {WATER_LEVEL, float(map.m_Size.x) * GLOBAL_SCALE, float(map.m_Size.y) * GLOBAL_SCALE, 0});
    set(130, g_horizon.color);
    // What the game's volumetric shadow laid where SolidTex.a is 0: the colour and its share (the map's shadow colour
    // as DrawShadows draws it, by its texture factor 0xC0).
    {
        const D3DXVECTOR4 shadow = color(map.m_ShadowColor, float((map.m_ShadowColor >> 24) & 0xff) / 255.0f);
        constexpr float factor = float(0xC0) / 255.0f;
        set(129, {shadow.x * factor, shadow.y * factor, shadow.z * factor, shadow.w * factor});
    }
    matrix(12, view);
    matrix(16, proj);
    matrix(20, view_proj);
    matrix(24, inverse);
    matrix(28, g_state.has_previous ? g_state.previous_view_proj : view_proj);
    const D3DXVECTOR3 before = g_state.has_previous ? g_state.previous_eye : eye;
    set(131, {before.x, before.y, before.z, 1});
    // The shadow map: a point of the world into it, its size, a pixel's and its depth's share of the world (w 0: no
    // map this frame).
    {
        D3DXMATRIX none;
        D3DXMatrixIdentity(&none);
        matrix(132, g_state.shadow_drawn ? g_state.shadow_view_proj : none);
        const float size = float(std::max(g_state.shadow_size, 1));
        set(136, {size, 1.0f / size, g_state.shadow_texel, g_state.shadow_drawn ? g_state.shadow_depth : 0.0f});
    }
    g_state.previous_eye = eye;
    g_state.previous_view_proj = view_proj;
    g_state.has_previous = true;

    // The voxel copy: its lowest corner and a voxel's size; a place into its texture (w 0: no copy); its size in
    // the world.
    {
        const auto &shape = g_voxels.grid.shape();
        const bool there = g_voxels.texture && shape.size > 0;
        set(139, {shape.x0, shape.y0, shape.z0, shape.size});
        set(140, there ? D3DXVECTOR4{1.0f / (float(g_voxels.tx) * shape.size), 1.0f / (float(g_voxels.ty) * shape.size),
                                     1.0f / (float(g_voxels.tz) * shape.size), 1.0f}
                       : D3DXVECTOR4{0, 0, 0, 0});
        set(141, {float(shape.nx) * shape.size, float(shape.ny) * shape.size, float(shape.nz) * shape.size, 0});
    }

    // The lights the camera may see, the strongest near it first.
    std::size_t seen = 0;
    const auto lights = ShaderLights::pick(ShaderLights::collected(), eye.x, eye.y, eye.z, ShaderLights::max_lights,
                                           [&](const ShaderLights::Light &light) {
                                               const bool in = camera.IsInFrustum(
                                                       D3DXVECTOR3(light.x, light.y, light.z), light.radius);
                                               seen += in;
                                               return in;
                                           });
    if (g_timing) {
        auto &t = g_timing_state;
        const std::size_t all = ShaderLights::collected().size() + ShaderLights::refused();
        t.lights_most = std::max(t.lights_most, all);
        t.lights_seen_most = std::max(t.lights_seen_most, seen);
        t.lights_full += ShaderLights::refused() > 0;
    }
    ShaderLights::clear();
    constexpr int n = ShaderLights::max_lights;
    std::array<D3DXVECTOR4, 1 + 3 * n> block{};
    block[0] = {float(lights.size()), float(n), 0, 0};
    for (std::size_t i = 0; i < lights.size(); ++i) {
        const auto &light = lights[i];
        block[1 + i] = {light.x, light.y, light.z, light.radius};
        block[1 + n + i] = {light.r, light.g, light.b, 1};
        block[1 + 2 * n + i] = {float(int(light.kind)), light.seed, light.blast, 0};
    }
    put_constants(lights_register, &block[0].x, int(block.size()));
}

void sampler(int index, IDirect3DBaseTexture9 *texture, bool clamp, bool point) {
    g_D3DD->SetTexture(index, texture);
    const DWORD address = clamp ? D3DTADDRESS_CLAMP : D3DTADDRESS_WRAP;
    const DWORD filter = point ? D3DTEXF_POINT : D3DTEXF_LINEAR;
    g_D3DD->SetSamplerState(index, D3DSAMP_ADDRESSU, address);
    g_D3DD->SetSamplerState(index, D3DSAMP_ADDRESSV, address);
    g_D3DD->SetSamplerState(index, D3DSAMP_ADDRESSW, address);
    g_D3DD->SetSamplerState(index, D3DSAMP_MINFILTER, filter);
    g_D3DD->SetSamplerState(index, D3DSAMP_MAGFILTER, filter);
    g_D3DD->SetSamplerState(index, D3DSAMP_MIPFILTER, point ? D3DTEXF_NONE : D3DTEXF_LINEAR);
    g_D3DD->SetSamplerState(index, D3DSAMP_SRGBTEXTURE, FALSE);
    g_D3DD->SetSamplerState(index, D3DSAMP_MAXMIPLEVEL, 0);
    g_D3DD->SetSamplerState(index, D3DSAMP_MIPMAPLODBIAS, 0);
}

// The land's height at a place, between the map's points (the map's edge beyond it).
float land_height(CMatrixMap &map, float wx, float wy) {
    const float fx = std::clamp(wx / GLOBAL_SCALE, 0.0f, float(map.m_Size.x));
    const float fy = std::clamp(wy / GLOBAL_SCALE, 0.0f, float(map.m_Size.y));
    const int x = std::min(int(fx), map.m_Size.x - 1), y = std::min(int(fy), map.m_Size.y - 1);
    const float tx = fx - float(x), ty = fy - float(y);
    const float a = map.PointGet(x, y)->z, b = map.PointGet(x + 1, y)->z;
    const float c = map.PointGet(x, y + 1)->z, d = map.PointGet(x + 1, y + 1)->z;
    return (a * (1 - tx) + b * tx) * (1 - ty) + (c * (1 - tx) + d * tx) * ty;
}

// A thing of the map into the grid: rays through it along each of the three axes, a voxel's width apart, by the
// thing's own test (the one a click on it goes by); every place a ray meets it is a voxel of it. Three ways: a wall
// a ray runs along is met by the rays across.
void voxelize(CMatrixMapStatic *object) {
    auto &grid = g_voxels.grid;
    const auto &shape = grid.shape();
    const D3DXVECTOR3 centre = object->GetGeoCenter();
    const float radius = std::min(object->GetRadius(), 600.0f);
    const float low[3] = {centre.x - radius, centre.y - radius, centre.z - radius};
    const float origin[3] = {shape.x0, shape.y0, shape.z0};
    const int sides[3] = {shape.nx, shape.ny, shape.nz};
    int from[3], to[3];
    for (int i = 0; i < 3; ++i) {
        from[i] = std::clamp(int(std::floor((low[i] - origin[i]) / shape.size)), 0, sides[i] - 1);
        to[i] = std::clamp(int(std::floor((low[i] + radius * 2 - origin[i]) / shape.size)), 0, sides[i] - 1);
    }
    std::vector<std::uint32_t> voxels;
    for (int axis = 0; axis < 3; ++axis) {
        const int a = (axis + 1) % 3, b = (axis + 2) % 3;
        D3DXVECTOR3 dir(0, 0, 0);
        (&dir.x)[axis] = 1.0f;
        const float start = origin[axis] + float(from[axis]) * shape.size - shape.size;
        const float end = origin[axis] + float(to[axis] + 1) * shape.size + shape.size;
        for (int ia = from[a]; ia <= to[a]; ++ia)
            for (int ib = from[b]; ib <= to[b]; ++ib) {
                D3DXVECTOR3 at;
                (&at.x)[axis] = start;
                (&at.x)[a] = origin[a] + (float(ia) + 0.5f) * shape.size;
                (&at.x)[b] = origin[b] + (float(ib) + 0.5f) * shape.size;
                for (int hit = 0; hit < 16; ++hit) {
                    float t = 1e20f;
                    if (!object->Pick(at, dir, &t) || !(t >= 0) || (&at.x)[axis] + t > end) break;
                    at += dir * t;
                    int x, y, z;
                    if (grid.voxel_of(at.x, at.y, at.z, x, y, z)) voxels.push_back(grid.index(x, y, z));
                    at += dir * (shape.size * 0.5f);
                }
            }
    }
    auto material = ShaderPacks::Material::Object;
    if (object->IsBuilding()) material = ShaderPacks::Material::Building;
    else if (object->IsCannon()) material = ShaderPacks::Material::Cannon;
    grid.add(object, std::uint8_t(material), std::move(voxels));
}

// The grid for this map (made once: the land at once, the things over the next frames), what is new on the map,
// and what changed into the texture.
void voxels_update(CMatrixMap &map) {
    auto &v = g_voxels;
    if (v.wanted <= 0) {
        if (v.map) voxels_drop();
        return;
    }
    if (v.refused) return;
    if (v.map != &map || v.generation != g_map_generation || v.built != v.wanted) {
        voxels_drop();
        if (!(g_D3DDCaps.TextureCaps & D3DPTEXTURECAPS_VOLUMEMAP) ||
            FAILED(g_D3D->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, display_format(), 0,
                                            D3DRTYPE_VOLUMETEXTURE, D3DFMT_L8))) {
            lgr.warning("Shaders: the video card has no 3D textures: no voxel copy");
            v.refused = true;
            return;
        }
        float low = 1e30f, high = -1e30f;
        for (int y = 0; y <= map.m_Size.y; ++y)
            for (int x = 0; x <= map.m_Size.x; ++x) {
                low = std::min(low, map.PointGet(x, y)->z);
                high = std::max(high, map.PointGet(x, y)->z);
            }
        low = std::max(low, float(WATER_LEVEL));  // (the land under the water: its surface is what counts)
        high = std::max(high, low);
        auto shape = ShaderVoxels::shape(float(map.m_Size.x) * GLOBAL_SCALE, float(map.m_Size.y) * GLOBAL_SCALE, low,
                                         high, v.wanted);
        const int tx = ShaderVoxels::texture_side(shape.nx), ty = ShaderVoxels::texture_side(shape.ny);
        const int tz = ShaderVoxels::texture_side(shape.nz);
        if (DWORD(std::max({tx, ty, tz})) > g_D3DDCaps.MaxVolumeExtent ||
            FAILED(g_D3DD->CreateVolumeTexture(UINT(tx), UINT(ty), UINT(tz), 1, 0, D3DFMT_L8, D3DPOOL_MANAGED,
                                               &v.texture, nullptr))) {
            lgr.warning("Shaders: no 3D texture of {}x{}x{} for the voxel copy")(tx, ty, tz);
            v.refused = true;
            return;
        }
        v.tx = tx, v.ty = ty, v.tz = tz;
        v.grid.reset(shape);
        for (int y = 0; y < shape.ny; ++y)
            for (int x = 0; x < shape.nx; ++x)
                v.grid.fill_land(x, y, land_height(map, (float(x) + 0.5f) * shape.size, (float(y) + 0.5f) * shape.size),
                                 std::uint8_t(ShaderPacks::Material::Land));
        v.map = &map;
        v.generation = g_map_generation;
        v.built = v.wanted;
        v.scan_in = 0;
        lgr.notice("Shaders: the voxel copy {}x{}x{}, a voxel {} of the world's units")(shape.nx, shape.ny, shape.nz,
                                                                                      shape.size);
    }
    // What stands on the map and is not in the grid yet (at first: everything; later: what was built).
    if (--v.scan_in <= 0) {
        v.scan_in = 30;
        for (int i = 0; i < map.m_GroupSize.x * map.m_GroupSize.y; ++i) {
            const CMatrixMapGroup *group = map.m_Group[i];
            if (!group) continue;
            for (int j = 0; j < group->ObjectsCnt(); ++j) {
                CMatrixMapStatic *object = group->GetObject(j);
                if (!object || object->IsDIP() || !object->IsVisible()) continue;
                const auto type = object->GetObjectType();
                if (type != OBJECT_TYPE_MAPOBJECT && type != OBJECT_TYPE_BUILDING && type != OBJECT_TYPE_CANNON) continue;
                if (v.grid.has(object) || !v.queued.insert(object).second) continue;
                v.queue.push_back(object);
            }
        }
    }
    // A couple of milliseconds of them a frame.
    const auto started = std::chrono::steady_clock::now();
    const bool had = !v.queue.empty();
    while (!v.queue.empty() && std::chrono::steady_clock::now() - started < std::chrono::milliseconds(2)) {
        CMatrixMapStatic *object = v.queue.front();
        v.queue.pop_front();
        v.queued.erase(object);
        voxelize(object);
        if (g_timing && v.complete)
            lgr.notice("Shaders: voxels: {} added ({} things)")(object->IsBuilding() ? "a building"
                                                                : object->IsCannon() ? "a turret"
                                                                                     : "an object", v.grid.things());
    }
    if (had) {
        v.build_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        v.build_frames += 1;
    }
    if (had && v.queue.empty() && !v.complete) {
        v.complete = true;
        const auto &shape = v.grid.shape();
        lgr.notice("Shaders: the voxel copy has the map's {} things: {:.0f} ms of building over {} frames; {:.1f} MB "
                   "(the grid {:.1f}, the texture {:.1f} twice: the game's copy and the card's)")(
                v.grid.things(), v.build_ms, v.build_frames,
                (double(v.grid.memory()) + 2.0 * double(v.tx) * v.ty * v.tz) / (1024.0 * 1024.0),
                double(v.grid.memory()) / (1024.0 * 1024.0), double(v.tx) * v.ty * v.tz / (1024.0 * 1024.0));
        (void)shape;
    }
    const auto dirty = v.grid.take_dirty();
    if (dirty.empty()) return;
    const D3DBOX box{UINT(dirty.x0), UINT(dirty.y0), UINT(dirty.x1 + 1), UINT(dirty.y1 + 1), UINT(dirty.z0),
                     UINT(dirty.z1 + 1)};
    D3DLOCKED_BOX locked;
    if (FAILED(v.texture->LockBox(0, &locked, &box, 0))) return;
    const auto &cells = v.grid.cells();
    const std::size_t row = std::size_t(dirty.x1 - dirty.x0 + 1);
    for (int z = dirty.z0; z <= dirty.z1; ++z)
        for (int y = dirty.y0; y <= dirty.y1; ++y)
            std::memcpy(static_cast<BYTE *>(locked.pBits) + std::size_t(z - dirty.z0) * std::size_t(locked.SlicePitch) +
                                std::size_t(y - dirty.y0) * std::size_t(locked.RowPitch),
                        &cells[v.grid.index(dirty.x0, y, z)], row);
    v.texture->UnlockBox(0);
}

}  // namespace

// A thing of the map is going: out of the voxel copy, and of those waiting to get into it.
void voxels_forget(const CMatrixMapStatic *object) {
    if (!g_voxels.map) return;
    if (g_voxels.queued.erase(object)) std::erase(g_voxels.queue, object);
    if (g_timing && g_voxels.grid.has(object))
        lgr.notice("Shaders: voxels: {} gone ({} things left)")(object->IsBuilding() ? "a building"
                                                               : object->IsCannon() ? "a turret"
                                                                                    : "an object",
                                                               g_voxels.grid.things() - 1);
    g_voxels.grid.remove(object);
}

void begin_frame() {
    const auto &choice = ShaderPacks::choice();
    if (!choice.on || choice.pack.empty()) {
        g_drawn_once = true;  // (shaders turned on later: a change in the battle, compiled beside the drawing)
        if (g_state.version) {
            release_code();
            release_default();
            g_state.version = 0;
            g_state.problem.clear();
        }
        decide_game_settings(false);
        ShaderLights::set_collecting(false);
        g_voxels.wanted = 0;
        if (g_voxels.map) voxels_drop();
        return;
    }
    if (const std::uint32_t wanted = ShaderPacks::choice_version(); g_state.version != wanted) {
        if (!g_drawn_once) {
            // The first in this run (the battle's start): built at once.
            g_drawn_once = true;
            g_state.version = wanted;
            g_state.started = timeGetTime();
            build();
        }
        else if (!g_pending.code.valid()) {
            // A change in the battle: compiled beside the drawing; what is drawn now stays meanwhile.
            if (const ShaderPacks::Pack *pack = ShaderPacks::find(ShaderPacks::installed(), choice.pack)) {
                g_pending.version = wanted;
                g_pending.started = std::chrono::steady_clock::now();
                g_pending.code = std::async(std::launch::async, precompile, *pack, choice.settings,
                                            DWORD(g_D3DDCaps.NumSimultaneousRTs));
            }
            else {
                g_state.version = wanted;
                build();  // (it says there is no such pack)
            }
        }
        else if (g_pending.code.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            const CodeByKey code = g_pending.code.get();
            // (the code of a choice changed again meanwhile is dropped: the next frame begins the newest)
            if (g_pending.version == wanted) {
                const double ms =
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_pending.started)
                                .count();
                g_state.version = wanted;
                g_state.started = timeGetTime();
                g_ready_code = &code;
                const auto building = std::chrono::steady_clock::now();
                build();
                g_ready_code = nullptr;
                lgr.notice("Shaders: compiled beside the drawing in {:.0f} ms, built in {:.1f} ms")(
                        ms, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - building).count());
            }
            g_pending.version = 0;
        }
    }
    decide_game_settings(g_state.ready);
    ShaderLights::set_collecting(g_state.ready);
    if (!g_state.ready) return;
    if (g_state.taken) release_frame_surfaces();  // (a frame that never reached its end)
    if (g_MatrixMap) update_horizon(*g_MatrixMap);  // (before the frame: its pictures are read, not drawn)
    if (g_MatrixMap) voxels_update(*g_MatrixMap);
    IDirect3DSurface9 *screen = nullptr;
    if (FAILED(g_D3DD->GetRenderTarget(0, &screen))) return;
    D3DSURFACE_DESC desc{};
    screen->GetDesc(&desc);
    if ((desc.Width != g_state.width || desc.Height != g_state.height) && !make_surfaces(desc.Width, desc.Height)) {
        g_D3DD->SetRenderTarget(0, screen);  // (make_surfaces cleared the targets it made by drawing into them)
        drop(screen);
        return;
    }
    g_state.screen = screen;
    g_D3DD->GetDepthStencilSurface(&g_state.screen_depth);
    g_D3DD->SetRenderTarget(0, g_state.scene_surface);
    g_D3DD->SetDepthStencilSurface(g_state.depth_surface);
    g_state.taken = true;
    g_state.shine_seen.clear();
    g_state.solid_taken = false;
    g_state.effect_coverage_drawn = false;
    g_state.relief_taken = false;
    g_state.water_mask_drawn = false;
    g_state.water_lightning_drawn = false;
    g_state.water_mirror.drawn = false;
    for (auto &plane : g_state.material_mirrors) {
        plane.view.drawn = false;
        plane.sample = nullptr;
    }
    g_state.lightning_vertices.clear();
    g_state.lightning_texture = nullptr;
    g_state.shadow_drawn = false;
}

void timing_frame_begin() {
    g_timing = log_timing || RenderStats::active;
    if (g_timing && !g_timing_state.broken) {
        auto &t = g_timing_state;
        t.now = (t.now + 1) % timing_sets;
        TimingSet &set = t.sets[t.now];
        if (!set.disjoint) {
            bool made = SUCCEEDED(g_D3DD->CreateQuery(D3DQUERYTYPE_TIMESTAMPDISJOINT, &set.disjoint)) &&
                        SUCCEEDED(g_D3DD->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &set.frequency));
            for (int i = 0; made && i < timing_parts; ++i)
                made = SUCCEEDED(g_D3DD->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &set.begin[i])) &&
                       SUCCEEDED(g_D3DD->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &set.end[i]));
            if (!made) {
                timing_drop();
                t.broken = true;
                lgr.warning("Shaders: the video card gives no timestamps: nothing measured");
                return;
            }
        }
        std::fill(std::begin(set.used), std::end(set.used), false);
        set.disjoint->Issue(D3DISSUE_BEGIN);
        set.frequency->Issue(D3DISSUE_END);
        set.issued = true;
        time_begin(Part::Frame);
    }
}

void time_begin(Part part) {
    if (!g_timing || g_timing_state.broken) return;
    TimingSet &set = g_timing_state.sets[g_timing_state.now];
    if (!set.issued || !set.begin[int(part)]) return;
    if (part == Part::World) set.world_draw_setups = 0;
    set.started[int(part)] = std::chrono::steady_clock::now();
    set.begin[int(part)]->Issue(D3DISSUE_END);
}

void time_end(Part part) {
    if (!g_timing || g_timing_state.broken) return;
    TimingSet &set = g_timing_state.sets[g_timing_state.now];
    if (!set.issued || !set.end[int(part)]) return;
    set.end[int(part)]->Issue(D3DISSUE_END);
    set.used[int(part)] = true;
    set.submit_ms[int(part)] = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - set.started[int(part)]).count();
}

// The frame's last timestamps, then the oldest set's (issued some frames ago) into the sums; every 120 frames the
// averages into test.log.
void timing_frame_end() {
    if (!g_timing || g_timing_state.broken) return;
    auto &t = g_timing_state;
    TimingSet &set = t.sets[t.now];
    if (!set.issued) return;
    time_end(Part::Frame);
    t.water_parts_most = std::max(t.water_parts_most, t.water_parts);
    t.water_parts = 0;
    set.disjoint->Issue(D3DISSUE_END);
    TimingSet &old = t.sets[(t.now + 1) % timing_sets];
    if (!old.issued) return;
    BOOL disjoint = TRUE;
    UINT64 frequency = 0;
    if (old.disjoint->GetData(&disjoint, sizeof(disjoint), 0) != S_OK ||
        old.frequency->GetData(&frequency, sizeof(frequency), 0) != S_OK)
        return;  // (not yet: the next frame reads the next set)
    old.issued = false;
    if (disjoint || frequency == 0) return;
    for (int i = 0; i < timing_parts; ++i) {
        if (!old.used[i]) continue;
        UINT64 a = 0, b = 0;
        if (old.begin[i]->GetData(&a, sizeof(a), 0) != S_OK || old.end[i]->GetData(&b, sizeof(b), 0) != S_OK || b < a)
            continue;
        const double ms = double(b - a) * 1000.0 / double(frequency);
        t.sums[i] += ms;
        if (RenderStats::active && i == int(Part::Frame))
            RenderStats::gpu = RenderStats::gpu > 0 ? .9 * RenderStats::gpu + .1 * ms : ms;
        t.submit_ms[i] += old.submit_ms[i];
        t.counts[i] += 1;
        if (i == int(Part::World)) t.world_draw_setups += old.world_draw_setups;
    }
    if (t.frames == 0) t.started = timeGetTime();
    if (++t.frames < 120) return;
    std::string line, submission;
    for (int i = timing_parts - 1; i >= 0; --i) {
        if (!t.counts[i]) continue;
        line += std::format("{} {:.2f}, ", part_name(i), t.sums[i] / t.counts[i]);
        if (!submission.empty()) submission += ", ";
        submission += std::format("{} {:.2f}", part_name(i), t.submit_ms[i] / t.counts[i]);
    }
    const double wall = double(timeGetTime() - t.started) / double(t.frames - 1);
    lgr.notice("Shaders: the card's ms a frame over {} frames: {}a frame every {:.1f} ms; lights at most {} ({} seen), "
               "{} frames had more than kept; water parts at most {}")(t.frames, line, wall, t.lights_most, t.lights_seen_most,
                                                         t.lights_full, t.water_parts_most);
    lgr.notice("Shaders: CPU submission ms a frame over {} frames: {}")(t.frames, submission);
    if (const int count = t.counts[int(Part::World)]; count != 0)
        lgr.notice("Shaders: world submission {:.2f} ms wall time and {:.1f} draw setups per frame over {} frames")(
                t.submit_ms[int(Part::World)] / count, double(t.world_draw_setups) / count, count);
    const auto &stats = RenderStats::frame;
    if (RenderStats::active) {
        lgr.notice("Models: {} candidates, {} in view, {} hidden ({} cannons), {} draws, {} triangles, {} merged, {} instances in {} batches")(
            stats.tested, stats.visible, stats.hidden, stats.hidden_cannons, stats.draws, stats.triangles, stats.merged, stats.instances, stats.batches);
    }
    if (RenderStats::active) {
        lgr.notice("Geometry: {} triangles skipped, {} spatial candidates, {} cached pairs, {} pairs loaded, {} solids, {} AutoLOD triangles saved, {} HLOD groups ({} props, {} backfaces skipped)")(
            stats.trimmed, stats.pairs, stats.cached, stats.loaded, stats.solids, stats.lod_saved, stats.clusters, stats.clustered, stats.cluster_saved);
    }
    t.world_draw_setups = 0;
    t.water_parts_most = 0;
    t.lights_most = t.lights_seen_most = 0;
    t.lights_full = 0;
    std::fill(std::begin(t.sums), std::end(t.sums), 0.0);
    std::fill(std::begin(t.submit_ms), std::end(t.submit_ms), 0.0);
    std::fill(std::begin(t.counts), std::end(t.counts), 0);
    t.frames = 0;
}

// The map light's view over what the camera sees (ShaderShadow::fit), into the shadow map's depth. The engine then
// draws what casts shadows with its own code (the fixed pipeline: only the view and the projection are other).
bool shadow_begin() {
    if (!g_state.taken || !g_state.shadow_surface || !g_MatrixMap) return false;
    const CMatrixMap &map = *g_MatrixMap;
    const auto light = ShaderShadow::normalized({map.m_LightMain.x, map.m_LightMain.y, map.m_LightMain.z});
    if (!(light.z < -0.05f)) return false;  // (a light from under the ground: no shadows to keep)
    const auto &camera = map.m_Camera;
    D3DXMATRIX view_proj = camera.GetViewMatrix() * camera.GetProjMatrix(), inverse;
    if (!D3DXMatrixInverse(&inverse, nullptr, &view_proj)) return false;
    const D3DXVECTOR3 &eye = camera.GetFrustumCenter();
    ShaderShadow::Vec corners[4];
    for (int i = 0; i < 4; ++i) {
        const D3DXVECTOR3 at(i % 2 ? 1.0f : -1.0f, i < 2 ? 1.0f : -1.0f, 1.0f);
        D3DXVECTOR3 far_point;
        D3DXVec3TransformCoord(&far_point, &at, &inverse);
        corners[i] = {far_point.x - eye.x, far_point.y - eye.y, far_point.z - eye.z};
    }
    const float distance = std::min(g_state.pack.shadow.distance, float(MAX_VIEW_DISTANCE));
    const auto fit = ShaderShadow::fit({eye.x, eye.y, eye.z}, corners, WATER_LEVEL, distance, light,
                                       g_state.shadow_size);
    const D3DXMATRIX view(fit.view), proj(fit.proj);
    g_D3DD->GetViewport(&g_state.viewport);
    if (FAILED(g_D3DD->SetRenderTarget(0, g_state.shadow_color)) ||
        FAILED(g_D3DD->SetDepthStencilSurface(g_state.shadow_surface))) {
        shadow_end();
        return false;
    }
    g_D3DD->Clear(0, nullptr, D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, 0, 1.0f, 0);
    g_D3DD->SetTransform(D3DTS_VIEW, &view);
    g_D3DD->SetTransform(D3DTS_PROJECTION, &proj);
    g_D3DD->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
    g_state.shadow_view_proj = view * proj;
    g_state.shadow_fit = fit;
    g_state.shadow_texel = fit.texel;
    g_state.shadow_depth = fit.depth;
    g_state.shadow_drawn = true;
    return true;
}

namespace {

// The vertex shader for a vertex format of the world's drawing: the place, and what of the normal, the colour and the
// texture's coordinates the format has (the others as nothing). The place in the world goes on to the pixel shader.
IDirect3DVertexShader9 *world_vertex(DWORD format, bool instances = false) {
    if ((format & D3DFVF_POSITION_MASK) != D3DFVF_XYZ) return nullptr;
    const bool normal = format & D3DFVF_NORMAL, color = format & D3DFVF_DIFFUSE;
    const bool uv = (format & D3DFVF_TEXCOUNT_MASK) != 0;
    const DWORD key = (normal ? 1 : 0) | (color ? 2 : 0) | (uv ? 4 : 0) | (instances ? 8 : 0);
    if (const auto found = g_state.world_vertices.find(key); found != g_state.world_vertices.end())
        return found->second;
    const std::string source =
            std::string("row_major float4x4 WorldM : register(c0);\n"
                        "row_major float4x4 ViewProjM : register(c4);\n"
                        "row_major float4x4 WorldBeforeM : register(c8);\n"
                        "row_major float4x4 ViewProjBeforeM : register(c12);\n"
                        "struct In {\n    float4 pos : POSITION;\n") +
            (normal ? "    float3 normal : NORMAL;\n" : "") + (color ? "    float4 color : COLOR0;\n" : "") +
            (uv ? "    float2 uv : TEXCOORD0;\n" : "") +
            (instances ? "float4 a:TEXCOORD1; float4 b:TEXCOORD2; float4 c:TEXCOORD3; float4 d:TEXCOORD4;\n" : "") +
            "};\n"
            "struct Out {\n"
            "    float4 hpos : POSITION;\n"
            "    float3 pos : TEXCOORD0;\n"
            "    float3 normal : TEXCOORD1;\n"
            "    float2 uv : TEXCOORD2;\n"
            "    float4 now : TEXCOORD3;\n"
            "    float4 before : TEXCOORD4;\n"
            "    float4 color : COLOR0;\n"
            "};\n"
            "Out main(In i) {\n"
            "    Out o;\n" +
            (instances ? "float4x4 M=float4x4(i.a,i.b,i.c,i.d);\n#define WorldM M\n#define WorldBeforeM M\n" : "") +
            "    float4 p = mul(float4(i.pos.xyz, 1), WorldM);\n"
            "    o.hpos = mul(p, ViewProjM);\n"
            "    o.pos = p.xyz;\n"
            "    o.now = o.hpos;\n"
            "    o.before = mul(mul(float4(i.pos.xyz, 1), WorldBeforeM), ViewProjBeforeM);\n"
            "    o.normal = " +
            (normal ? "mul(i.normal, (float3x3)WorldM)" : "float3(0, 0, 0)") + ";\n    o.uv = " +
            (uv ? "i.uv" : "float2(0, 0)") + ";\n    o.color = " + (color ? "i.color" : "float4(1, 1, 1, 1)") +
            ";\n    return o;\n}\n";
    std::wstring problem;
    IDirect3DVertexShader9 *shader = nullptr;
    const auto code = compile(source, "world vertex", "main", "vs_3_0", nullptr, problem);
    if (!code || FAILED(g_D3DD->CreateVertexShader(reinterpret_cast<const DWORD *>(code->data()), &shader)))
        shader = nullptr;
    g_state.world_vertices[key] = shader;
    return shader;
}

// The map's normals at its points into a texture (once a map): the land's mesh keeps none, and each triangle's own
// shows the mesh.
void make_land(CMatrixMap &map) {
    const int width = map.m_Size.x + 1, height = map.m_Size.y + 1;
    const bool smooth = StandaloneSettings::current().smooth_normals;
    if (g_state.smooth_land == smooth && g_state.land_map == &map && g_state.land_generation == g_map_generation && g_state.land_width == width &&
        g_state.land_height == height)
        return;
    drop(g_state.land);
    g_state.smooth_land = smooth;
    g_state.land_map = &map;
    g_state.land_generation = g_map_generation;
    g_state.land_width = width;
    g_state.land_height = height;
    if (width < 2 || height < 2 || DWORD(width) > g_D3DDCaps.MaxTextureWidth ||
        DWORD(height) > g_D3DDCaps.MaxTextureHeight)
        return;
    if (FAILED(g_D3DD->CreateTexture(UINT(width), UINT(height), 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_state.land,
                                     nullptr)))
        return;
    D3DLOCKED_RECT locked;
    if (FAILED(g_state.land->LockRect(0, &locked, nullptr, 0))) {
        drop(g_state.land);
        return;
    }
    for (int y = 0; y < height; ++y) {
        DWORD *row = reinterpret_cast<DWORD *>(static_cast<BYTE *>(locked.pBits) + y * locked.Pitch);
        for (int x = 0; x < width; ++x) {
            D3DXVECTOR3 n = smooth ? TerrainSmoothing::normal(map, x, y) : map.PointGet(x, y)->n;
            if (D3DXVec3LengthSq(&n) < 1e-6f) n = D3DXVECTOR3(0, 0, 1);
            D3DXVec3Normalize(&n, &n);
            const auto byte = [](float v) { return DWORD(std::clamp(v * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f + 0.5f); };
            row[x] = 0xff000000u | (byte(n.x) << 16) | (byte(n.y) << 8) | byte(n.z);
        }
    }
    g_state.land->UnlockRect(0);
}

// The name of the picture a texture was read from as the maps go by it: small letters, "\" between folders.
std::wstring picture_name(IDirect3DBaseTexture9 *texture) {
    std::wstring picture = TextureName::get(texture);
    for (auto &ch : picture) ch = ch == L'/' ? L'\\' : wchar_t(std::towlower(ch));
    while (picture.starts_with(L".\\")) picture.erase(0, 2);
    return picture;
}

// A resource pack's map of a picture (its name and the map's suffix): only from a pack (the game has no such
// pictures; its own robots' "_e" pictures, the enemies' look of old, are not maps), at most 4096 a side, as it is.
IDirect3DTexture9 *pack_map(const std::wstring &picture, const wchar_t *suffix) {
    std::wstring file;
    if (!Base::CFile::FileExist(file, (picture + suffix).c_str(), CacheExtsTex) || !Base::CFile::InPackRoots(file))
        return nullptr;
    Base::CBuf buf;
    try {
        buf.LoadFromFile(file);
    } catch (...) {
        return nullptr;
    }
    D3DXIMAGE_INFO info{};
    if (buf.Len() == 0 || FAILED(D3DXGetImageInfoFromFileInMemory(buf.Get(), UINT(buf.Len()), &info)) ||
        info.Width == 0 || info.Height == 0 || info.Width > 4096 || info.Height > 4096) {
        lgr.warning("Resource pack map {}: not a picture of at most 4096 a side, not used")(utils::from_wstring(file));
        return nullptr;
    }
    // (32 bits: a map's channels are numbers, compression would change them)
    IDirect3DTexture9 *texture = nullptr;
    if (FAILED(D3DXCreateTextureFromFileInMemoryEx(g_D3DD, buf.Get(), UINT(buf.Len()), 0, 0, 0, 0, D3DFMT_A8R8G8B8,
                                                   D3DPOOL_MANAGED, D3DX_FILTER_TRIANGLE, D3DX_FILTER_BOX, 0, nullptr,
                                                   nullptr, &texture))) {
        lgr.warning("Resource pack map {}: not loaded")(utils::from_wstring(file));
        return nullptr;
    }
    return texture;
}

// Whether the game's fixed pipeline reads a stage's texture in this draw, by the coordinates the world pass has (the
// vertex's first): a stage the draw leaves alone keeps the texture of an earlier draw (the land after a robot: the
// robot's picture in stage 2, which the land's stages only blend with; its maps were laid on the ground).
bool stage_reads(DWORD stage) {
    DWORD index = 0;
    g_D3DD->GetTextureStageState(stage, D3DTSS_TEXCOORDINDEX, &index);
    if (index != 0) return false;
    for (const auto arg : {D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2}) {
        DWORD value = 0;
        g_D3DD->GetTextureStageState(stage, arg, &value);
        if ((value & D3DTA_SELECTMASK) == D3DTA_TEXTURE) return true;
    }
    return false;
}

// The maps of the picture a draw has into s9..s12, which of them in c139 (none: all 0); the picture itself into s13
// (c140.x 1): of the active stages read by the vertex's first coordinates, the first named texture that is not a
// gloss, reflection or back overlay (a model can have the back picture in a later stage; the land its tiles,
// unnamed, then the macrotexture by other coordinates).
// A picture's maps are read the first time it is drawn, while this frame has spent less than 4 ms on them. Back
// emission maps load even after that budget so a later overlay cannot be starved by earlier materials.
void bind_maps() {
    const std::array<IDirect3DTexture9 *, 4> *found = nullptr;
    const std::array<IDirect3DTexture9 *, 4> *back = nullptr;
    IDirect3DBaseTexture9 *back_mask = nullptr;
    DWORD back_stage = 0;
    IDirect3DBaseTexture9 *own = nullptr;
    DWORD own_stage = 0;
    IDirect3DBaseTexture9 *reflection =
            g_MatrixMap && g_MatrixMap->GetReflectionTexture() ? g_MatrixMap->GetReflectionTexture()->Tex() : nullptr;
    for (DWORD stage = 0; stage < g_D3DDCaps.MaxTextureBlendStages; ++stage) {
        DWORD op = D3DTOP_DISABLE;
        g_D3DD->GetTextureStageState(stage, D3DTSS_COLOROP, &op);
        if (op == D3DTOP_DISABLE) break;
        if (!stage_reads(stage)) continue;
        IDirect3DBaseTexture9 *texture = nullptr;
        g_D3DD->GetTexture(stage, &texture);
        if (!texture) continue;
        texture->Release();  // (the game's stage keeps it)
        if (texture == reflection || texture == g_state.sky_gloss) continue;
        texture = g_state.overlay_material.resolve(texture);
        auto seen = g_state.maps_seen.find(texture);
        if (seen == g_state.maps_seen.end()) {
            const std::wstring picture = picture_name(texture);
            State::Seen now;
            now.picture = !picture.empty() && !picture.ends_with(L"_gloss");
            now.back = now.picture && picture.ends_with(L"_back");
            if (now.picture) {
                if (const auto kept = g_state.maps.find(picture); kept != g_state.maps.end()) now.maps = &kept->second;
                else if (g_state.maps_spent < std::chrono::milliseconds(4) || now.back) {
                    const auto from = std::chrono::steady_clock::now();
                    std::array<IDirect3DTexture9 *, 4> read{};
                    static const wchar_t *const suffixes[] = {L"_n", L"_s", L"_e", L"_e_s"};
                    if (now.back) {
                        read[2] = pack_map(picture, suffixes[2]);
                    } else {
                        for (int i = 0; i < 4; ++i) read[i] = pack_map(picture, suffixes[i]);
                    }
                    if (std::ranges::any_of(read, [](auto *map) { return map != nullptr; }))
                        lgr.notice("Resource pack maps of {}:{}{}{}{}")(utils::from_wstring(picture), read[0] ? " _n" : "",
                                                                         read[1] ? " _s" : "", read[2] ? " _e" : "",
                                                                         read[3] ? " _e_s" : "");
                    now.maps = &(g_state.maps[picture] = read);
                    g_state.maps_spent += std::chrono::steady_clock::now() - from;
                }
                // Maps that wait for a later frame are looked for again then.
            }
            else if (picture.empty() && g_state.world_land) {
                // The land's atlas has no name: the pack's maps of its tiles, made as it was (BuildTexUnions).
                if (CBottomTextureUnion *atlas = CBottomTextureUnion::BoundFor(texture)) {
                    std::array<IDirect3DTexture9 *, 4> read{};
                    if (atlas->GetMaps(read)) {
                        now.atlas = true;
                        now.maps = &(g_state.atlas_maps[texture] = read);
                    }
                }
            }
            seen = g_state.maps_seen.emplace(texture, now).first;
        }
        if (seen->second.atlas) {
            if (!found && !own) {
                found = seen->second.maps;
                own_stage = stage;  // (the edge addressing the atlas has)
            }
            continue;
        }
        if (seen->second.picture && !seen->second.back && !own) {
            own = texture;
            own_stage = stage;
            found = seen->second.maps;
        } else if (seen->second.back) {
            back = seen->second.maps;
            back_stage = stage;
            if (stage > 0 && stage_reads(stage - 1)) {
                IDirect3DBaseTexture9 *mask = nullptr;
                g_D3DD->GetTexture(stage - 1, &mask);
                if (mask && mask != reflection) back_mask = mask;
                if (mask) mask->Release();
            }
        }
    }
    IDirect3DTexture9 *back_e = back ? (*back)[2] : nullptr;
    std::array<IDirect3DBaseTexture9 *, 7> textures{nullptr, nullptr, nullptr, nullptr, own, back_e, back_mask};
    if (found) std::copy(found->begin(), found->end(), textures.begin());
    for (DWORD i = 0; i < textures.size(); ++i) {
        auto *&bound = g_state.world_map_textures[i];
        if (bound != textures[i] && SUCCEEDED(g_D3DD->SetTexture(9 + i, textures[i]))) bound = textures[i];
    }

    // Material maps must use the picture's edge addressing, including clamped TerTop cutouts.
    constexpr D3DSAMPLERSTATETYPE address_states[] = {D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV};
    for (std::size_t axis = 0; axis < std::size(address_states); ++axis) {
        const auto state = address_states[axis];
        DWORD address = D3DTADDRESS_WRAP;
        g_D3DD->GetSamplerState(own_stage, state, &address);
        auto &bound = g_state.world_map_address[axis];
        if (bound == address) continue;
        bool applied = true;
        for (DWORD slot = 9; slot <= 13; ++slot)
            if (FAILED(g_D3DD->SetSamplerState(slot, state, address))) applied = false;
        bound = applied ? address : 0;
    }
    DWORD zwrite = TRUE;
    if (g_state.world_land) g_D3DD->GetRenderState(D3DRS_ZWRITEENABLE, &zwrite);
    const bool terrain_layer = !zwrite;
    bool extra_pass = false;
    float opacity = 1.0f;
    if (terrain_layer) {
        DWORD src = D3DBLEND_ONE, dst = D3DBLEND_ZERO;
        g_D3DD->GetRenderState(D3DRS_SRCBLEND, &src);
        g_D3DD->GetRenderState(D3DRS_DESTBLEND, &dst);
        extra_pass = (src == D3DBLEND_ZERO && dst == D3DBLEND_SRCCOLOR) ||
                     (src == D3DBLEND_ONE && dst == D3DBLEND_ONE);
        DWORD alpha_op = D3DTOP_DISABLE;
        g_D3DD->GetTextureStageState(own_stage, D3DTSS_ALPHAOP, &alpha_op);
        if (alpha_op == D3DTOP_MODULATE) {
            DWORD alpha1 = 0, alpha2 = 0;
            g_D3DD->GetTextureStageState(own_stage, D3DTSS_ALPHAARG1, &alpha1);
            g_D3DD->GetTextureStageState(own_stage, D3DTSS_ALPHAARG2, &alpha2);
            if ((alpha1 & D3DTA_SELECTMASK) == D3DTA_TFACTOR || (alpha2 & D3DTA_SELECTMASK) == D3DTA_TFACTOR) {
                DWORD factor = 0xffffffff;
                g_D3DD->GetRenderState(D3DRS_TEXTUREFACTOR, &factor);
                opacity = float(factor >> 24) / 255.0f;
            }
        }
    }

    D3DXMATRIX back_transform;
    D3DXMatrixIdentity(&back_transform);
    DWORD transform_flags = D3DTTFF_DISABLE;
    if (back_e) {
        g_D3DD->GetTextureStageState(back_stage, D3DTSS_TEXTURETRANSFORMFLAGS, &transform_flags);
        if (transform_flags & D3DTTFF_COUNT2)
            g_D3DD->GetTransform(D3DTRANSFORMSTATETYPE(D3DTS_TEXTURE0 + back_stage), &back_transform);
    }
    const std::array<D3DXVECTOR4, 5> constants{{
            {float(textures[0] != nullptr), float(textures[1] != nullptr),
             float(textures[2] != nullptr), float(textures[3] != nullptr)},
            {float(own != nullptr), float(terrain_layer), float(extra_pass), opacity},
            {float(back_e != nullptr), float(back_e && back_mask), 0, 0},
            {back_transform._11, back_transform._21, back_transform._31, 0},
            {back_transform._12, back_transform._22, back_transform._32, 0},
    }};
    if (g_state.world_map_constants != constants &&
        SUCCEEDED(g_D3DD->SetPixelShaderConstantF(139, &constants.front().x, UINT(constants.size()))))
        g_state.world_map_constants = constants;
}

// Before a draw of the world pass (g_WorldDrawHook): the game has set the draw's states and textures for its fixed
// pipeline; the shaders take its place. Material records are written without blending; terrain coverage is resolved
// by the pixel wrapper, since target alpha channels contain unrelated material data. The game's clip
// plane (a robot's chassis by halves) is moved into the shader's space, where a vertex shader's planes are.
void world_hook(bool visible) {
    if (g_timing && !g_timing_state.broken) ++g_timing_state.sets[g_timing_state.now].world_draw_setups;
    DWORD format = 0;
    g_D3DD->GetFVF(&format);
    IDirect3DVertexShader9 *vertex = g_state.instance_shader ? g_state.instance_shader : world_vertex(format);
    // The uninterrupted land pass owns both shaders until the material changes.
    if (!vertex || !g_state.world_land || vertex!=g_state.land_vertex) {
        HRESULT vs=g_D3DD->SetVertexShader(vertex);
        HRESULT ps=g_D3DD->SetPixelShader(vertex ? g_state.world : nullptr);
        g_state.land_vertex=g_state.world_land && SUCCEEDED(vs) && SUCCEEDED(ps) ? vertex : nullptr;
    }
    D3DXMATRIX world;
    g_D3DD->GetTransform(D3DTS_WORLD, &world);
    if (g_state.world_transform != world && SUCCEEDED(g_D3DD->SetVertexShaderConstantF(0, &world._11, 4)))
        g_state.world_transform = world;
    // Where this draw's vertices were a frame ago: the same draw of the same thing then (a thing not drawn then,
    // and the land: where they are).
    const D3DXMATRIX *before = &world;
    if (g_state.world_who) {
        const std::pair<const void *, int> key{g_state.world_who, g_state.world_index++};
        if (const auto found = g_state.world_before.find(key); found != g_state.world_before.end())
            before = &found->second;
        g_state.world_now[key] = world;
    }
    if (g_state.world_transform_before != *before && SUCCEEDED(g_D3DD->SetVertexShaderConstantF(8, &before->_11, 4)))
        g_state.world_transform_before = *before;
    const bool material_visible = visible || g_state.world_land;
    if (g_state.world_maps && material_visible && vertex) bind_maps();
    g_state.overlay_material.clear();
    g_D3DD->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    // A depth-only terrain tile still occludes objects in this material pass. Replace their records with
    // plain terrain, including target zero; the caller restores its colour mask after this draw.
    if (!visible && g_state.world_land && vertex)
        g_D3DD->SetRenderState(D3DRS_COLORWRITEENABLE, 0xf);
    // Unknown vertex formats and other depth-only draws do not write material targets.
    // (the game sets none of the further targets' own: set again only when they change)
    const DWORD write = material_visible && vertex ? 0xf : 0;
    if (write != g_state.world_write) {
        g_state.world_write = write;
        g_D3DD->SetRenderState(D3DRS_COLORWRITEENABLE1, write);
        g_D3DD->SetRenderState(D3DRS_COLORWRITEENABLE2, write);
        g_D3DD->SetRenderState(D3DRS_COLORWRITEENABLE3, write);
    }
    DWORD planes = 0;
    g_D3DD->GetRenderState(D3DRS_CLIPPLANEENABLE, &planes);
    if (planes & D3DCLIPPLANE0) {
        float plane[4]{};
        g_D3DD->GetClipPlane(0, plane);
        if (!g_state.world_plane_set || std::memcmp(plane, g_state.world_plane, sizeof(plane)) != 0) {
            D3DXMATRIX into;
            if (D3DXMatrixInverse(&into, nullptr, &g_state.world_view_proj)) {
                D3DXMatrixTranspose(&into, &into);
                const D3DXPLANE from(plane[0], plane[1], plane[2], plane[3]);
                D3DXPLANE moved;
                D3DXPlaneTransform(&moved, &from, &into);
                std::memcpy(g_state.world_plane, &moved.a, sizeof(plane));
                g_D3DD->SetClipPlane(0, g_state.world_plane);
                g_state.world_plane_set = true;
            }
        }
    }
}

}  // namespace

// Stream 0 keeps the ordinary map mesh. Stream 1 advances by one world transform per copy.
void instance_overlay() {
    if (g_state.overlay_pending) {
        g_D3DD->SetPixelShader(g_state.material_pixels[3]);
        g_state.overlay_pending=false;
    }
}

void end_instances() {
    g_state.overlay_pending=false;
    g_D3DD->SetStreamSourceFreq(0, 1);
    g_D3DD->SetStreamSourceFreq(1, 1);
    g_D3DD->SetStreamSource(1, nullptr, 0, 0);
    g_D3DD->SetFVF(VO_FVF);
    g_D3DD->SetVertexShader(nullptr);
    g_D3DD->SetPixelShader(nullptr);
    g_state.instance_shader = nullptr;
    RenderStats::copies = 1;
}

// Match the ordinary object stages, including linear table fog.
// Affine matrices leave the last column free for terrain RGB and the normal multiplier.
// Camera-space reflection vector to sky disk. Fixed-function and instanced models share this transform.
static D3DXMATRIX gloss_transform() {
    D3DXMATRIX m;
    D3DXMatrixIdentity(&m);
    if (!g_state.taken || !g_state.sky_gloss || !g_MatrixMap) return m;
    const auto &inverse = g_MatrixMap->m_Camera.GetViewInversedMatrix();
    const float c = std::cos(g_MatrixMap->m_SkyAngle), s = std::sin(g_MatrixMap->m_SkyAngle);
    for (int i = 0; i < 3; ++i) {
        m(i, 0) = 0.499f * (inverse(i, 0) * c + inverse(i, 1) * s);
        m(i, 1) = 0.499f * (inverse(i, 0) * s - inverse(i, 1) * c);
    }
    m._41 = m._42 = 0.5f;
    return m;
}

void bind_gloss_reflection() {
    if (g_state.taken && g_state.sky_gloss) {
        const auto transform = gloss_transform();
        g_D3DD->SetTransform(D3DTS_TEXTURE1, &transform);
        g_D3DD->SetTexture(1, g_state.sky_gloss);
    }
    else g_D3DD->SetTexture(1, g_MatrixMap->GetReflectionTexture()->Tex());
}

void clear_gloss_reflection() {
    if (g_state.taken && g_state.sky_gloss) g_D3DD->SetTransform(D3DTS_TEXTURE1, &g_MatrixMap->GetIdentityMatrix());
}

static IDirect3DVertexShader9 *plain_vertex(bool gloss, bool team) {
    const DWORD key = 16 + unsigned(gloss) + 2*unsigned(team); // world_vertex uses four flag bits
    auto &cache = g_state.world_vertices;
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    constexpr auto source = R"(
        row_major float4x4 vp : register(c0);
        float4 sun : register(c4);
        float4 diffuse : register(c5);
        float4 ambient : register(c6);
        row_major float4x4 view : register(c7);
        row_major float4x4 environment : register(c11);
        struct Out { float4 pos:POSITION; float2 uv:TEXCOORD0; float4 color:COLOR0; float2 depth:TEXCOORD1;
#ifdef TEAM
            float3 tint:TEXCOORD3;
#endif
#ifdef GLOSS
            float2 reflection:TEXCOORD2;
#endif
        };
        Out main(float3 pos:POSITION, float3 normal:NORMAL, float2 uv:TEXCOORD0,
                 float4 a:TEXCOORD1, float4 b:TEXCOORD2, float4 c:TEXCOORD3, float4 d:TEXCOORD4) {
            Out o;
            float3x3 basis = float3x3(a.xyz,b.xyz,c.xyz);
            o.pos = mul(float4(mul(pos,basis)+d.xyz,1),vp);
            o.depth = o.pos.zw;
            float3 n = mul(normal,basis)*d.w;
#ifdef GLOSS
            float3 eye = mul(float4(mul(pos,basis)+d.xyz,1),view).xyz;
            o.reflection = mul(float4(reflect(normalize(eye),mul(n,(float3x3)view)),1),environment).xy;
#endif
            float3 lit = saturate(ambient.rgb + diffuse.rgb * max(0,dot(n,-sun.xyz)));
#ifdef TEAM
            o.tint = float3(a.w,b.w,c.w);
            o.color = float4(lit,1);
#else
            o.color = float4(lit*float3(a.w,b.w,c.w),1);
#endif
            o.uv = uv;
            return o;
        })";
    std::wstring error;
    auto code = compile(std::string(team ? "#define TEAM\n" : "") + (gloss ? "#define GLOSS\n" : "") + source, "plain instances", "main", "vs_3_0", nullptr, error);
    auto &shader = cache[key];
    if (!code || FAILED(g_D3DD->CreateVertexShader(reinterpret_cast<const DWORD *>(code->data()), &shader)))
        return nullptr;
    return shader;
}

// Match sampler order in obj_ord_tex4, including the scrolling second pass.
static bool prepare_pixel(unsigned variant) {
    auto &pixel=g_state.material_pixels[variant];
    if (pixel) return true;
    static constexpr const char *entries[]={"basic","gloss","masked","overlay","side","sideGloss"};
    std::wstring problem;
    auto code=compile(R"(
        sampler2D sBase:register(s0);
        sampler2D sLayer:register(s1);
        sampler2D sThird:register(s2);
        sampler2D sTeam:register(s3);
        float4 fog:register(c0);
        float4 params:register(c1);
        float4 offset:register(c2);
        float4 finish(float4 pixel,float2 depth) {
            float z=params.z>0 ? depth.y : depth.x/depth.y;
            return float4(lerp(pixel.rgb,fog.rgb,saturate((z-params.x)*params.y)),pixel.a);
        }
        float4 basic(float2 uv:TEXCOORD0,float4 color:COLOR0,float2 depth:TEXCOORD1):COLOR0 {
            return finish(tex2D(sBase,uv)*color,depth);
        }
        float4 gloss(float2 uv:TEXCOORD0,float4 color:COLOR0,float2 depth:TEXCOORD1,float2 r:TEXCOORD2):COLOR0 {
            float4 p=tex2D(sThird,uv)*color;
            p.rgb=saturate(p.rgb+tex2D(sBase,uv).rgb*tex2D(sLayer,r).rgb);
            return finish(p,depth);
        }
        float4 masked(float2 uv:TEXCOORD0,float4 color:COLOR0,float2 depth:TEXCOORD1):COLOR0 {
            float4 p=tex2D(sBase,uv)*color;
            p.rgb=lerp(p.rgb,tex2D(sThird,uv+offset.xy).rgb,tex2D(sLayer,uv).a);
            return finish(p,depth);
        }
        float4 side(float2 uv:TEXCOORD0,float4 color:COLOR0,float2 depth:TEXCOORD1,float3 tint:TEXCOORD3):COLOR0 {
            float4 p=tex2D(sBase,uv);
            p.rgb=lerp(tex2D(sLayer,uv).rgb,p.rgb*tint,p.a)*color.rgb;
            return finish(p,depth);
        }
        float4 sideGloss(float2 uv:TEXCOORD0,float4 color:COLOR0,float2 depth:TEXCOORD1,float2 r:TEXCOORD2,float3 tint:TEXCOORD3):COLOR0 {
            float4 p=tex2D(sThird,uv);
            p.rgb=lerp(tex2D(sTeam,uv).rgb,p.rgb*tint,p.a)*color.rgb;
            p.rgb=saturate(p.rgb+tex2D(sBase,uv).rgb*tex2D(sLayer,r).rgb);
            return finish(p,depth);
        }
        float4 overlay(float2 uv:TEXCOORD0,float2 depth:TEXCOORD1):COLOR0 {
            return finish(float4(tex2D(sLayer,uv+offset.xy).rgb,tex2D(sBase,uv).a),depth);
        })","instance material",entries[variant],"ps_3_0",nullptr,problem);
    return code && SUCCEEDED(g_D3DD->CreatePixelShader(reinterpret_cast<const DWORD *>(code->data()), &pixel));
}

static bool upload_instance_constants() {
    DWORD enabled=0, fogColor=0, start=0, end=0;
    if (FAILED(g_D3DD->GetRenderState(D3DRS_FOGENABLE, &enabled)) ||
        FAILED(g_D3DD->GetRenderState(D3DRS_FOGCOLOR, &fogColor)) ||
        FAILED(g_D3DD->GetRenderState(D3DRS_FOGSTART, &start)) ||
        FAILED(g_D3DD->GetRenderState(D3DRS_FOGEND, &end))) return false;
    float nearFog = std::bit_cast<float>(start), farFog = std::bit_cast<float>(end);
    D3DXVECTOR4 fog(GetColorR(fogColor), GetColorG(fogColor), GetColorB(fogColor), 1);
    D3DXVECTOR4 params(nearFog, enabled && farFog > nearFog ? 1.f/(farFog-nearFog) : 0.f,
                       (g_D3DDCaps.RasterCaps & D3DPRASTERCAPS_WFOG) ? 1.f : 0.f, 0);
    const D3DXVECTOR4 pixel[] = {fog, params};
    if (FAILED(g_D3DD->SetPixelShaderConstantF(0, &pixel[0].x, 2))) return false;
    D3DXMATRIX view, projection;
    D3DLIGHT9 light{};
    DWORD color = 0;
    if (FAILED(g_D3DD->GetTransform(D3DTS_VIEW, &view)) ||
        FAILED(g_D3DD->GetTransform(D3DTS_PROJECTION, &projection)) ||
        FAILED(g_D3DD->GetLight(0, &light)) || light.Type != D3DLIGHT_DIRECTIONAL ||
        FAILED(g_D3DD->GetRenderState(D3DRS_AMBIENT, &color))) return false;
    auto vp = view * projection;
    D3DXVECTOR3 dir(light.Direction);
    D3DXVec3Normalize(&dir, &dir);
    D3DXVECTOR4 sun(dir.x, dir.y, dir.z, 0), ambient(GetColorR(color), GetColorG(color), GetColorB(color), 1);
    const auto environment = gloss_transform();
    // The next batch may need gloss even when the first one does not.
    const D3DXVECTOR4 lighting[] = {sun, D3DXVECTOR4(light.Diffuse.r, light.Diffuse.g,
                                                    light.Diffuse.b, light.Diffuse.a), ambient};
    return SUCCEEDED(g_D3DD->SetVertexShaderConstantF(0, &vp._11, 4)) &&
           SUCCEEDED(g_D3DD->SetVertexShaderConstantF(4, &lighting[0].x, 3)) &&
           SUCCEEDED(g_D3DD->SetVertexShaderConstantF(7, &view._11, 4)) &&
           SUCCEEDED(g_D3DD->SetVertexShaderConstantF(11, &environment._11, 4));
}

bool begin_instances(const D3DXMATRIX *matrices, unsigned count, bool depth, bool cutout, bool plain,
                     InstanceMaterial material, float u, float v, bool reuse_constants) {
    auto &s = g_state;
    constexpr unsigned capacity = 2048;
    if (s.instance_failed || count < 2 || count > capacity || (plain ? (depth || g_WorldDrawHook != nullptr) : (!depth && g_WorldDrawHook != world_hook)) ||
        g_D3DDCaps.VertexShaderVersion < D3DVS_VERSION(3, 0) || g_D3DDCaps.MaxStreams < 2) return false;
    static const D3DVERTEXELEMENT9 layout[] = {
        {0, 0, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_POSITION, 0},
        {0, 12, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_NORMAL, 0},
        {0, 24, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, 0},
        {1, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 1},
        {1, 16, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 2},
        {1, 32, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 3},
        {1, 48, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 4}, D3DDECL_END()};
    auto fail = [&] {
        s.instance_failed = true;
        lgr.warning("GPU instancing unavailable, using individual draws");
        return false;
    };
    const bool team=material==InstanceMaterial::Side || material==InstanceMaterial::SideGloss;
    const bool gloss=material==InstanceMaterial::Gloss || material==InstanceMaterial::GlossMask || material==InstanceMaterial::SideGloss;
    const unsigned variant=team ? (gloss ? 5 : 4) : gloss ? 1 : material==InstanceMaterial::Mask ? 2 : 0;
    auto *shader = plain ? plain_vertex(gloss,team) : world_vertex(VO_FVF, true);
    if (plain && shader) {
        if (!prepare_pixel(variant) || (material==InstanceMaterial::GlossMask && !prepare_pixel(3))) return fail();
        if (variant==2 || material==InstanceMaterial::GlossMask) {
            D3DXVECTOR4 offset(u,v,0,0);
            if (FAILED(g_D3DD->SetPixelShaderConstantF(2,&offset.x,1))) return false;
        }
        if (!reuse_constants && !upload_instance_constants()) return false;
    }
    if (!shader) return fail();
    auto &pixel = cutout ? s.cutout_pixel : s.depth_pixel;
    if (depth && !pixel) {
        std::wstring problem;
        auto code = compile(cutout ? "sampler2D tex:register(s0); float4 main(float2 uv:TEXCOORD2):COLOR0{return tex2D(tex,uv);}"
                                   : "float4 main():COLOR0{return 0;}", "instance depth", "main", "ps_3_0", nullptr, problem);
        if (!code || FAILED(g_D3DD->CreatePixelShader(reinterpret_cast<const DWORD *>(code->data()), &pixel)))
            return fail();
    }
    if (!s.instance_layout && FAILED(g_D3DD->CreateVertexDeclaration(layout, &s.instance_layout))) return fail();
    if (!s.instance_stream && FAILED(g_D3DD->CreateVertexBuffer(sizeof(D3DXMATRIX) * capacity,
            D3DUSAGE_WRITEONLY | D3DUSAGE_DYNAMIC, 0, D3DPOOL_DEFAULT, &s.instance_stream, nullptr))) return fail();
    void *data = nullptr;
    const unsigned bytes = count * sizeof(D3DXMATRIX);
    // Append to untouched ranges until the stream wraps. Drivers without
    // stream offsets still get one DISCARD per draw at byte zero.
    const unsigned first = (g_D3DDCaps.DevCaps2 & D3DDEVCAPS2_STREAMOFFSET) &&
                           s.instance_cursor + count <= capacity ? s.instance_cursor : 0;
    const unsigned offset = first * sizeof(D3DXMATRIX);
    if (FAILED(s.instance_stream->Lock(offset, bytes, &data, first ? D3DLOCK_NOOVERWRITE : D3DLOCK_DISCARD))) return false;
    std::memcpy(data, matrices, bytes);
    if (FAILED(s.instance_stream->Unlock())) return fail();
    s.instance_cursor = first + count;
    if (FAILED(g_D3DD->SetVertexDeclaration(s.instance_layout)) ||
        FAILED(g_D3DD->SetStreamSource(1, s.instance_stream, offset, sizeof(D3DXMATRIX))) ||
        FAILED(g_D3DD->SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | count)) ||
        FAILED(g_D3DD->SetStreamSourceFreq(1, D3DSTREAMSOURCE_INSTANCEDATA | 1)) ||
        FAILED(g_D3DD->SetVertexShader(shader)) ||
        (plain && FAILED(g_D3DD->SetPixelShader(s.material_pixels[variant]))) ||
        (depth && (FAILED(g_D3DD->SetPixelShader(pixel)) ||
                   FAILED(g_D3DD->SetVertexShaderConstantF(4, &s.shadow_view_proj._11, 4))))) {
        end_instances();
        return fail();
    }
    s.overlay_pending=material==InstanceMaterial::GlossMask;
    s.instance_shader = shader;
    RenderStats::copies = count;
    return true;
}

IDirect3DTexture9 *gloss(IDirect3DTexture9 *gloss, IDirect3DTexture9 *picture) {
    if (!g_state.taken || !g_state.world || !g_state.world_shine || !g_state.black || !picture) return gloss;
    auto seen = g_state.shine_seen.find(picture);
    if (seen == g_state.shine_seen.end()) {
        const std::wstring name = picture_name(picture);
        bool has = false;
        if (!name.empty()) {
            if (const auto kept = g_state.shine_of.find(name); kept != g_state.shine_of.end()) has = kept->second;
            else {
                std::wstring file;
                has = Base::CFile::FileExist(file, (name + L"_s").c_str(), CacheExtsTex) &&
                      Base::CFile::InPackRoots(file);
                g_state.shine_of.emplace(name, has);
            }
        }
        seen = g_state.shine_seen.emplace(picture, has).first;
    }
    return seen->second ? g_state.black : gloss;
}

void forget_pack_maps() {
    for (auto &[name, maps] : g_state.maps)
        for (auto *&map : maps) drop(map);
    g_state.maps.clear();
    g_state.maps_seen.clear();
    g_state.atlas_maps.clear();
    g_state.shine_of.clear();
    g_state.shine_seen.clear();
    for (auto &[picture, material] : g_state.reflection_maps) {
        drop(material.shine);
        drop(material.emission);
    }
    g_state.reflection_maps.clear();
    g_state.reflection_maps_seen.clear();
}

bool world_begin() {
    if (!g_state.taken || !g_state.world || !g_state.world_depth || !g_MatrixMap) return false;
    const CMatrixMap &map = *g_MatrixMap;
    g_D3DD->GetViewport(&g_state.viewport);
    for (std::size_t i = 0; i < g_state.world_outputs.size(); ++i)
        if (FAILED(g_D3DD->SetRenderTarget(DWORD(i), g_state.target_surfaces[g_state.world_outputs[i]]))) {
            world_end();
            return false;
        }
    g_D3DD->SetDepthStencilSurface(g_state.world_depth);
    g_D3DD->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
    // The constants a world shader has (a pass's, in its registers; the rest wait for the finished picture).
    const auto set = [](int reg, const D3DXVECTOR4 &value) { g_D3DD->SetPixelShaderConstantF(reg, &value.x, 1); };
    const auto &camera = map.m_Camera;
    const D3DXMATRIX &view = camera.GetViewMatrix(), &proj = camera.GetProjMatrix();
    g_state.world_view_proj = view * proj;
    const D3DXVECTOR3 &eye = camera.GetFrustumCenter();
    set(2, {float(timeGetTime() - g_state.started) / 1000.0f, float(map.GetTime()) / 1000.0f, g_state.frame, 0});
    set(3, {eye.x, eye.y, eye.z, 1});
    set(4, {-map.m_LightMain.x, -map.m_LightMain.y, -map.m_LightMain.z, 0});
    set(5, color(map.m_LightMainColor, 1));
    set(6, color(map.m_AmbientColor, 1));
    set(11, {WATER_LEVEL, float(map.m_Size.x) * GLOBAL_SCALE, float(map.m_Size.y) * GLOBAL_SCALE, 0});
    g_D3DD->SetPixelShaderConstantF(12, &view._11, 4);
    g_D3DD->SetPixelShaderConstantF(16, &proj._11, 4);
    g_D3DD->SetPixelShaderConstantF(20, &g_state.world_view_proj._11, 4);
    g_D3DD->SetVertexShaderConstantF(4, &g_state.world_view_proj._11, 4);
    // The previous frame's camera (finish_scene keeps it) and things' places.
    const D3DXMATRIX &view_proj_before = g_state.has_previous ? g_state.previous_view_proj : g_state.world_view_proj;
    g_D3DD->SetVertexShaderConstantF(12, &view_proj_before._11, 4);
    g_state.world_before.swap(g_state.world_now);
    g_state.world_now.clear();
    // The land's normals (a sampler the game's drawing does not use), a point's place in them.
    make_land(*g_MatrixMap);
    if (g_state.land) {
        sampler(8, g_state.land, true, false);
        set(138, {1.0f / GLOBAL_SCALE, 0, 1.0f / float(g_state.land_width), 1.0f / float(g_state.land_height)});
    }
    // The packs' maps: tiled as the textures are, smooth, with their small copies far off.
    if (g_state.world_maps) {
        for (int i = 9; i <= 15; ++i) sampler(i, nullptr, false, false);
        g_state.world_map_textures.fill(nullptr);
        g_state.world_map_address.fill(D3DTADDRESS_WRAP);
        g_state.world_map_constants.reset();
        set(139, {0, 0, 0, 0});
        set(140, {0, 0, 0, 0});
        set(141, {0, 0, 0, 0});
        g_state.maps_seen.clear();
        g_state.atlas_maps.clear();
        g_state.maps_spent = {};
    }
    g_state.world_transform.reset();
    g_state.world_transform_before.reset();
    g_state.world_material_constant.reset();
    world_material(0, nullptr);
    g_state.world_plane_set = false;
    g_state.world_write = 0x100;  // (none set yet)
    g_WorldDrawHook = world_hook;
    return true;
}

void world_material(int material, const void *who) {
    g_state.overlay_material.clear();
    g_state.world_who = who;
    g_state.world_index = 0;
    g_state.land_vertex = nullptr;
    g_state.world_land = material == int(ShaderPacks::Material::Land);
    const D3DXVECTOR4 info{float(material), g_state.land ? 1.0f : 0.0f, 0, 0};
    if (g_state.world_material_constant != info && SUCCEEDED(g_D3DD->SetPixelShaderConstantF(137, &info.x, 1)))
        g_state.world_material_constant = info;
}

// The game's fixed pipeline and the picture again.
void world_overlay_material(IDirect3DTexture9 *picture, IDirect3DTexture9 *mask) {
    if (g_WorldDrawHook == world_hook) g_state.overlay_material = {picture, mask};
}

void world_end() {
    g_state.overlay_material.clear();
    g_WorldDrawHook = nullptr;
    g_D3DD->SetVertexShader(nullptr);
    g_D3DD->SetPixelShader(nullptr);
    for (DWORD i = 1; i < DWORD(ShaderPacks::max_world_outputs); ++i) g_D3DD->SetRenderTarget(i, nullptr);
    g_D3DD->SetTexture(8, nullptr);
    for (DWORD i = 9; i <= 15; ++i) g_D3DD->SetTexture(i, nullptr);
    g_D3DD->SetRenderState(D3DRS_COLORWRITEENABLE1, 0xf);
    g_D3DD->SetRenderState(D3DRS_COLORWRITEENABLE2, 0xf);
    g_D3DD->SetRenderState(D3DRS_COLORWRITEENABLE3, 0xf);
    g_D3DD->SetRenderTarget(0, g_state.scene_surface);
    g_D3DD->SetDepthStencilSurface(g_state.depth_surface);
    g_D3DD->SetViewport(&g_state.viewport);
}

bool shadow_keeps(float x, float y, float z, float radius) {
    return ShaderShadow::covers(g_state.shadow_fit, {x, y, z}, radius);
}

bool world_keeps(float x, float y, float z, float radius) {
    if (!g_MatrixMap) return true;
    // Small scenery still draws in the main scene. Skip its extra material draw when the half-size lighting
    // pass would see a radius of fewer than four samples.
    constexpr float least = 8.0f;
    const auto &camera = g_MatrixMap->m_Camera;
    const D3DXMATRIX &view = camera.GetViewMatrix(), &proj = camera.GetProjMatrix();
    const float depth = x * view._13 + y * view._23 + z * view._33 + view._43;
    if (depth <= radius) return true;
    // (its radius in the screen's pixels)
    return radius / depth * proj._22 * float(g_state.viewport.Height) * 0.5f >= least;
}

// The picture is the target again (its view and projection: the caller's, set next).
void shadow_end() {
    g_D3DD->SetRenderTarget(0, g_state.scene_surface);
    g_D3DD->SetDepthStencilSurface(g_state.depth_surface);
    g_D3DD->SetViewport(&g_state.viewport);
    g_D3DD->SetRenderState(D3DRS_COLORWRITEENABLE, 0xf);
}

namespace {

// The depth so far into depth_copy (the picture and its depth the targets again after it). The caller keeps the
// states (a state block): this changes them.
bool copy_depth() {
    if (!g_state.depth || !g_state.depth_copy_surface || !g_state.copy) return false;
    g_D3DD->SetDepthStencilSurface(nullptr);
    g_D3DD->SetRenderTarget(0, g_state.depth_copy_surface);
    for (const auto &[state, value] : std::initializer_list<std::pair<D3DRENDERSTATETYPE, DWORD>>{
             {D3DRS_ZENABLE, D3DZB_FALSE}, {D3DRS_ZWRITEENABLE, FALSE}, {D3DRS_ALPHABLENDENABLE, FALSE},
             {D3DRS_ALPHATESTENABLE, FALSE}, {D3DRS_CULLMODE, D3DCULL_NONE}, {D3DRS_FOGENABLE, FALSE},
             {D3DRS_STENCILENABLE, FALSE}, {D3DRS_SCISSORTESTENABLE, FALSE}, {D3DRS_SRGBWRITEENABLE, FALSE},
             {D3DRS_COLORWRITEENABLE, 0xf}, {D3DRS_FILLMODE, D3DFILL_SOLID}, {D3DRS_CLIPPLANEENABLE, 0}})
        g_D3DD->SetRenderState(state, value);
    g_D3DD->SetVertexShader(g_state.vertex);
    g_D3DD->SetPixelShader(g_state.copy);
    g_D3DD->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
    const D3DXVECTOR4 half{1.0f / float(g_state.width), 1.0f / float(g_state.height), 0, 0};
    g_D3DD->SetVertexShaderConstantF(0, &half.x, 1);
    sampler(0, g_state.depth, true, true);
    g_D3DD->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad.data(), sizeof(Vertex));
    g_D3DD->SetTexture(0, nullptr);
    g_D3DD->SetRenderTarget(0, g_state.scene_surface);
    g_D3DD->SetDepthStencilSurface(g_state.depth_surface);
    return true;
}

// The constants the water's and the effects' code share with a pass's (ShaderPacks' view_constants).
void view_constants(const CMatrixMap &map) {
    const auto set = [](int reg, const D3DXVECTOR4 &value) { g_D3DD->SetPixelShaderConstantF(reg, &value.x, 1); };
    const auto &camera = map.m_Camera;
    const D3DXMATRIX &view = camera.GetViewMatrix(), &proj = camera.GetProjMatrix();
    D3DXMATRIX view_proj = view * proj, inverse;
    if (!D3DXMatrixInverse(&inverse, nullptr, &view_proj)) D3DXMatrixIdentity(&inverse);
    const float w = float(g_state.width), h = float(g_state.height);
    set(1, {w, h, 1.0f / w, 1.0f / h});
    set(2, {float(timeGetTime() - g_state.started) / 1000.0f, float(map.GetTime()) / 1000.0f, g_state.frame, 0});
    const D3DXVECTOR3 &eye = camera.GetFrustumCenter();
    set(3, {eye.x, eye.y, eye.z, 1});
    set(4, {-map.m_LightMain.x, -map.m_LightMain.y, -map.m_LightMain.z, 0});
    set(5, color(map.m_LightMainColor, 1));
    set(6, color(map.m_AmbientColor, 1));
    set(7, color(map.m_SkyColor, FLAG(map.m_Flags, MMFLAG_FOG_ON) && g_game_fog ? 1.0f : 0.0f));
    set(8, {float(MAX_VIEW_DISTANCE * FOG_NEAR_K), float(MAX_VIEW_DISTANCE * FOG_FAR_K), MAX_VIEW_DISTANCE, 0});
    const float near_plane = proj._33 != 0 ? -proj._43 / proj._33 : 1.0f;
    const float far_plane = proj._33 != 1 ? proj._43 / (1.0f - proj._33) : MAX_VIEW_DISTANCE;
    set(9, {proj._33, proj._43, near_plane, far_plane});
    set(11, {WATER_LEVEL, float(map.m_Size.x) * GLOBAL_SCALE, float(map.m_Size.y) * GLOBAL_SCALE, 0});
    g_D3DD->SetPixelShaderConstantF(12, &view._11, 4);
    g_D3DD->SetPixelShaderConstantF(16, &proj._11, 4);
    g_D3DD->SetPixelShaderConstantF(20, &view_proj._11, 4);
    g_D3DD->SetPixelShaderConstantF(24, &inverse._11, 4);
}

D3DXVECTOR4 times(const D3DCOLORVALUE &a, const D3DCOLORVALUE &b) { return {a.r * b.r, a.g * b.g, a.b * b.b, a.a * b.a}; }

}  // namespace

bool water_begin(IDirect3DTexture9 *texture, IDirect3DTexture9 *reflection) {
    if (!g_state.taken || !g_state.water || !g_state.water_vertex || !g_MatrixMap) return false;
    const CMatrixMap &map = *g_MatrixMap;
    g_state.saved->Capture();
    // The picture and the depth before the water.
    if (g_state.under_surface)
        g_D3DD->StretchRect(g_state.scene_surface, nullptr, g_state.under_surface, nullptr, D3DTEXF_NONE);
    const bool depth = copy_depth();
    g_state.saved->Apply();
    // The game's light on the water, as its fixed pipeline would light it: the water's colour for the ambient, the
    // first light if it is a directional one, the material.
    D3DMATERIAL9 material{};
    g_D3DD->GetMaterial(&material);
    D3DLIGHT9 light{};
    BOOL on = FALSE;
    g_D3DD->GetLight(0, &light);
    g_D3DD->GetLightEnable(0, &on);
    const bool directional = on && light.Type == D3DLIGHT_DIRECTIONAL;
    D3DCOLORVALUE water{};
    {
        const D3DXVECTOR4 c = color(map.m_WaterColor, 1);
        water = {c.x, c.y, c.z, 1};
    }
    D3DXVECTOR4 ambient = times(water, material.Ambient);
    if (on) ambient += times(light.Ambient, material.Ambient);
    ambient += D3DXVECTOR4(material.Emissive.r, material.Emissive.g, material.Emissive.b, 0);
    const D3DXVECTOR4 diffuse = directional ? times(light.Diffuse, material.Diffuse) : D3DXVECTOR4(0, 0, 0, 0);
    D3DXVECTOR3 towards(-light.Direction.x, -light.Direction.y, -light.Direction.z);
    if (D3DXVec3LengthSq(&towards) > 1e-12f) D3DXVec3Normalize(&towards, &towards);
    DWORD normalize = FALSE;
    g_D3DD->GetRenderState(D3DRS_NORMALIZENORMALS, &normalize);
    g_state.water_light = {towards.x, towards.y, towards.z, normalize ? 0.0f : 1.0f};
    // The game's fog (its table's: by the depth where the card can, else by the depth buffer's value).
    DWORD fog = FALSE, start = 0, end = 0;
    g_D3DD->GetRenderState(D3DRS_FOGENABLE, &fog);
    g_D3DD->GetRenderState(D3DRS_FOGSTART, &start);
    g_D3DD->GetRenderState(D3DRS_FOGEND, &end);
    float fog_start = 0, fog_end = 0;
    std::memcpy(&fog_start, &start, sizeof(float));
    std::memcpy(&fog_end, &end, sizeof(float));
    const auto &camera = map.m_Camera;
    const D3DXMATRIX &view = camera.GetViewMatrix();
    const D3DXMATRIX view_proj = view * camera.GetProjMatrix();
    g_D3DD->SetVertexShaderConstantF(4, &view_proj._11, 4);
    g_D3DD->SetVertexShaderConstantF(8, &view._11, 4);
    g_D3DD->SetVertexShaderConstantF(13, &diffuse.x, 1);
    g_D3DD->SetVertexShaderConstantF(14, &ambient.x, 1);
    const D3DXVECTOR4 fog_info{fog_start, fog_end, fog ? (map.m_Water->PlaneMask() ? 2.0f : 1.0f) : 0.0f,
                               (g_D3DDCaps.RasterCaps & D3DPRASTERCAPS_WFOG) ? 1.0f : 0.0f};
    g_D3DD->SetVertexShaderConstantF(15, &fog_info.x, 1);
    view_constants(map);
    // (the fog is the shader's: shader model 3 has none of its own)
    g_D3DD->SetRenderState(D3DRS_FOGENABLE, FALSE);
    g_D3DD->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    g_D3DD->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    g_D3DD->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    g_D3DD->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    g_D3DD->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    // The game's own textures read as it reads them (wrapped; their filter and bias as DrawWater set them).
    for (const auto &[index, made] : {std::pair{1, texture}, {2, reflection}}) {
        g_D3DD->SetTexture(index, made);
        g_D3DD->SetSamplerState(index, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
        g_D3DD->SetSamplerState(index, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
        g_D3DD->SetSamplerState(index, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
        g_D3DD->SetSamplerState(index, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
        g_D3DD->SetSamplerState(index, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
    }
    sampler(3, g_state.under ? static_cast<IDirect3DBaseTexture9 *>(g_state.under) : g_state.white, true, false);
    sampler(4, depth ? static_cast<IDirect3DBaseTexture9 *>(g_state.depth_copy) : g_state.white, true, true);
    g_D3DD->SetVertexShader(g_state.water_vertex);
    g_D3DD->SetPixelShader(g_state.water);
    return true;
}

void water_part(IDirect3DTexture9 *mask, const _D3DMATRIX &world) {
    ++g_timing_state.water_parts;
    sampler(0, mask ? static_cast<IDirect3DBaseTexture9 *>(mask) : g_state.white, true, false);
    g_D3DD->SetVertexShaderConstantF(0, &world._11, 4);
    // The normal as the game's lighting has it: scaled by the inverse of the world's scale, unless normalized.
    const float scale = std::sqrt(world._11 * world._11 + world._12 * world._12 + world._13 * world._13);
    D3DXVECTOR4 light = g_state.water_light;
    light.w = light.w > 0 && scale > 1e-6f ? 1.0f / scale : 0.0f;
    g_D3DD->SetVertexShaderConstantF(12, &light.x, 1);
}

void water_end() {
    g_state.saved->Apply();
    g_D3DD->SetVertexShader(nullptr);
    g_D3DD->SetPixelShader(nullptr);
}

bool water_mask_begin() {
    if (!g_state.taken || !g_state.water_mask_surface) return false;
    if (FAILED(g_D3DD->GetRenderTarget(0, &g_state.water_mask_before))) return false;
    g_state.saved->Capture();
    g_D3DD->GetViewport(&g_state.water_mask_viewport);
    g_D3DD->SetRenderTarget(0, g_state.water_mask_surface);
    g_D3DD->SetViewport(&g_state.water_mask_viewport);
    g_D3DD->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.0f, 0);
    g_D3DD->SetVertexShader(nullptr);
    g_D3DD->SetPixelShader(nullptr);
    for (const auto &[state, value] : std::initializer_list<std::pair<D3DRENDERSTATETYPE, DWORD>>{
             {D3DRS_ZENABLE, D3DZB_TRUE}, {D3DRS_ZWRITEENABLE, FALSE}, {D3DRS_ZFUNC, D3DCMP_LESSEQUAL},
             {D3DRS_ALPHABLENDENABLE, FALSE}, {D3DRS_ALPHATESTENABLE, FALSE}, {D3DRS_FOGENABLE, FALSE},
             {D3DRS_LIGHTING, FALSE}, {D3DRS_CULLMODE, D3DCULL_NONE}, {D3DRS_STENCILENABLE, FALSE},
             {D3DRS_COLORWRITEENABLE, 0xf}, {D3DRS_TEXTUREFACTOR, 0xffffffff}})
        g_D3DD->SetRenderState(state, value);
    // A part's mask (its first texture coordinates) as the colour: how much water the game shows there.
    g_D3DD->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    g_D3DD->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE | D3DTA_ALPHAREPLICATE);
    g_D3DD->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    g_D3DD->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    g_D3DD->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
    g_D3DD->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    g_D3DD->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    g_D3DD->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    g_D3DD->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    g_D3DD->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    g_D3DD->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    g_D3DD->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    g_D3DD->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    return true;
}

void water_mask_open() {
    g_D3DD->SetTexture(0, nullptr);
    g_D3DD->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TFACTOR);
    g_D3DD->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TFACTOR);
}

void water_mask_end() {
    g_D3DD->SetRenderTarget(0, g_state.water_mask_before);
    drop(g_state.water_mask_before);
    g_D3DD->SetViewport(&g_state.water_mask_viewport);
    g_state.saved->Apply();
    g_state.water_mask_drawn = true;
}

namespace {

// Before an effect's draw: the pack's shader for its stages (built the first time such stages come), the factor and
// how the game lays it; the game's own drawing for one the code cannot do, or one with a vertex shader of its own.
// facing: the effect is turned to the camera (sprites, smoke, fire, beams, booms); false: laid in the world (the light
// spots on the land, the capture spots, the rings on the ground and the water).
void effect_hook(bool facing) {
    DWORD dest = 0;
    if (g_state.effect_coverage_drawn) {
        g_D3DD->GetRenderState(D3DRS_DESTBLEND, &dest);
        const bool over = dest == D3DBLEND_INVSRCALPHA;
        g_D3DD->SetRenderState(D3DRS_SRCBLENDALPHA, over ? D3DBLEND_ONE : D3DBLEND_ZERO);
        g_D3DD->SetRenderState(D3DRS_DESTBLENDALPHA, over ? D3DBLEND_INVSRCALPHA : D3DBLEND_ONE);
    }
    if (!g_state.effects_profile) return;
    IDirect3DVertexShader9 *vertex = nullptr;
    g_D3DD->GetVertexShader(&vertex);
    if (vertex) {
        vertex->Release();
        g_D3DD->SetPixelShader(nullptr);
        return;
    }
    ShaderPacks::Stages stages{};
    EffectKey key{};
    bool plain = true;  // nothing the code cannot do (a stage's result into a temporary, a fourth stage)
    for (int s = 0; s < ShaderPacks::effect_stages; ++s) {
        auto &v=key[s];
        g_D3DD->GetTextureStageState(s, D3DTSS_COLOROP, &v[0]);
        if (v[0]==D3DTOP_DISABLE) { v[0]=0; break; }
        g_D3DD->GetTextureStageState(s, D3DTSS_COLORARG1, &v[1]);
        g_D3DD->GetTextureStageState(s, D3DTSS_COLORARG2, &v[2]);
        g_D3DD->GetTextureStageState(s, D3DTSS_ALPHAOP, &v[3]);
        g_D3DD->GetTextureStageState(s, D3DTSS_ALPHAARG1, &v[4]);
        g_D3DD->GetTextureStageState(s, D3DTSS_ALPHAARG2, &v[5]);
        g_D3DD->GetTextureStageState(s, D3DTSS_RESULTARG, &v[6]);
        IDirect3DBaseTexture9 *texture = nullptr;
        g_D3DD->GetTexture(s, &texture);
        const bool cube = texture && texture->GetType() == D3DRTYPE_CUBETEXTURE;
        if (texture) texture->Release();
        stages[s] = {v[0], v[1], v[2], v[3], v[4], v[5], cube};
        v[7]=cube;
        plain = plain && v[6] == D3DTA_CURRENT;
        if (s == ShaderPacks::effect_stages - 1) {
            DWORD next = D3DTOP_DISABLE;
            g_D3DD->GetTextureStageState(s + 1, D3DTSS_COLOROP, &next);
            plain = plain && next == D3DTOP_DISABLE;
        }
    }
    IDirect3DPixelShader9 *shader = nullptr;
    if (plain) {
        // A kind seen before; the one compiled beside the drawing, when it is done; else its compiling begun (the
        // compiler takes milliseconds: in the drawing they would be a jerk the first time an explosion comes).
        if (const auto found = g_state.effects.find(key); found != g_state.effects.end()) shader = found->second;
        else {
            auto &build = g_state.effects_build;
            if (build.valid() && build.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                const auto [bytes, words] = build.get();
                IDirect3DPixelShader9 *made = nullptr;
                if (!bytes.empty()) g_D3DD->CreatePixelShader(reinterpret_cast<const DWORD *>(bytes.data()), &made);
                if (!made)
                    lgr.warning("Shaders: effects of stages {}drawn as the game draws them: {}")(describe_effect(g_state.effects_key),
                                                                                               words);
                else if (g_timing)
                    lgr.notice("Shaders: a kind of effects built in {:.1f} ms beside the drawing")(
                            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                                      g_state.effects_started)
                                    .count());
                g_state.effects.emplace(g_state.effects_key, made);
                if (g_state.effects_key == key) shader = made;
            }
            if (!shader && !build.valid() && !g_state.effects.contains(key)) {
                const auto combine = ShaderPacks::combiner(stages);
                if (!combine || !g_state.files) {
                    lgr.warning("Shaders: effects of stages {}drawn as the game draws them")(describe_effect(key));
                    g_state.effects.emplace(key, nullptr);
                }
                else {
                    g_state.effects_key = key;
                    g_state.effects_started = std::chrono::steady_clock::now();
                    build = std::async(std::launch::async,
                                       [source = g_state.effects_source + ShaderPacks::effects_wrapper(stages, *combine),
                                        files = g_state.files, profile = g_state.effects_profile] {
                                           Include include(*files);
                                           ID3DXBuffer *code = nullptr, *messages = nullptr;
                                           const HRESULT result = D3DXCompileShader(
                                                   source.data(), UINT(source.size()), nullptr, &include,
                                                   ShaderPacks::effects_entry, profile, 0, &code, &messages, nullptr);
                                           std::pair<std::string, std::string> out;
                                           if (SUCCEEDED(result) && code)
                                               out.first.assign(static_cast<const char *>(code->GetBufferPointer()),
                                                                code->GetBufferSize());
                                           if (messages)
                                               out.second.assign(static_cast<const char *>(messages->GetBufferPointer()),
                                                                 messages->GetBufferSize());
                                           drop(code);
                                           drop(messages);
                                           return out;
                                       });
                }
            }
        }
    }
    if (shader) {
        DWORD format = 0, factor = 0, blend = FALSE, source = 0;
        g_D3DD->GetFVF(&format);
        g_D3DD->GetRenderState(D3DRS_TEXTUREFACTOR, &factor);
        g_D3DD->GetRenderState(D3DRS_ALPHABLENDENABLE, &blend);
        g_D3DD->GetRenderState(D3DRS_SRCBLEND, &source);
        if (!g_state.effect_coverage_drawn) g_D3DD->GetRenderState(D3DRS_DESTBLEND, &dest);
        const D3DXVECTOR4 tfactor = color(factor, float((factor >> 24) & 0xff) / 255.0f);
        g_D3DD->SetPixelShaderConstantF(0, &tfactor.x, 1);
        // What Faded scales: the alpha where the game lays it by its alpha, the colour (and the alpha) where it adds
        // it as it is; nothing where it lays it otherwise (multiplied, or not blended).
        const bool by_alpha = blend && source == D3DBLEND_SRCALPHA;
        const bool as_is = blend && source == D3DBLEND_ONE && (dest == D3DBLEND_ONE || dest == D3DBLEND_INVSRCALPHA);
        const bool placed = format != 0 && (format & D3DFVF_POSITION_MASK) != D3DFVF_XYZRHW;
        const D3DXVECTOR4 info{placed ? 1.0f : 0.0f, as_is ? 1.0f : 0.0f, (by_alpha || as_is) ? 1.0f : 0.0f,
                               facing ? 1.0f : 0.0f};
        g_D3DD->SetPixelShaderConstantF(10, &info.x, 1);
    }
    g_D3DD->SetPixelShader(shader);
}

}  // namespace

void effects_begin() {
    if (!g_state.taken || !g_MatrixMap || (!g_state.effects_profile && !g_state.effect_coverage_drawn)) return;
    if (g_state.effects_profile) {
        g_state.saved->Capture();
        const bool depth = copy_depth();
        g_state.saved->Apply();
        view_constants(*g_MatrixMap);
        sampler(14, depth ? static_cast<IDirect3DBaseTexture9 *>(g_state.depth_copy) : g_state.white, true, true);
        sampler(15, g_state.solid_taken ? static_cast<IDirect3DBaseTexture9 *>(g_state.solid) : g_state.white, true, false);
        // Use the last fixed-function texture coordinate for the effect's projected position.
        const D3DXMATRIX &proj = g_MatrixMap->m_Camera.GetProjMatrix();
        g_D3DD->SetTransform(D3DTS_TEXTURE7, &proj);
        g_D3DD->SetTextureStageState(7, D3DTSS_TEXCOORDINDEX, D3DTSS_TCI_CAMERASPACEPOSITION | 7);
        g_D3DD->SetTextureStageState(7, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT4);
    }
    if (g_state.effect_coverage_drawn) {
        g_D3DD->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, TRUE);
        g_D3DD->SetRenderState(D3DRS_SRCBLENDALPHA, D3DBLEND_ONE);
        g_D3DD->SetRenderState(D3DRS_DESTBLENDALPHA, D3DBLEND_INVSRCALPHA);
        g_D3DD->SetRenderState(D3DRS_BLENDOPALPHA, D3DBLENDOP_ADD);
    }
    g_state.effects_drawing = true;
    g_WorldDrawHook = effect_hook;
}

void effects_end() {
    if (!g_state.effects_drawing) return;
    g_state.effects_drawing = false;
    g_WorldDrawHook = nullptr;
    if (g_state.effect_coverage_drawn) {
        g_D3DD->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
        // Keep the coverage when the world-space UI marks and propellers are drawn.
        g_D3DD->SetRenderState(D3DRS_COLORWRITEENABLE, 7);
    }
    if (!g_state.effects_profile) return;
    g_D3DD->SetPixelShader(nullptr);
    g_D3DD->SetTexture(14, nullptr);
    g_D3DD->SetTexture(15, nullptr);
    g_D3DD->SetTextureStageState(7, D3DTSS_TEXCOORDINDEX, 7);
    g_D3DD->SetTextureStageState(7, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
}

void reflect_lightning(const CBillboardLine *lines, int count, CTextureManaged *texture) {
    if (!g_state.taken || !g_state.water_mask_drawn ||
        (!g_state.water_lightning_surface && !g_state.water_mirror.color_surface) || !texture)
        return;
    D3DXVECTOR3 eye = g_MatrixMap->m_Camera.GetFrustumCenter();
    if (eye.z <= WATER_LEVEL)
        return;
    if (g_state.mirrored_reflections) eye.z = 2 * WATER_LEVEL - eye.z;
    // Both lightning variants share the same beam texture.
    g_state.lightning_texture = texture;
    for (int i = 0; i < count; ++i) {
        SBillboardVertex quad[4];
        lines[i].UpdateVBSlot(quad, eye);
        if (std::ranges::all_of(quad, [](const auto &vertex) { return vertex.p.z <= WATER_LEVEL; }))
            continue;
        for (const int index : {0, 1, 2, 2, 1, 3})
            g_state.lightning_vertices.push_back(quad[index]);
    }
}

namespace {

void reflection_stage_texture(int stage, IDirect3DTexture9 *texture) {
    g_D3DD->SetTexture(stage, texture);
    g_D3DD->SetTextureStageState(stage, D3DTSS_TEXCOORDINDEX, 0);
    g_D3DD->SetTextureStageState(stage, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    g_D3DD->SetTextureStageState(stage, D3DTSS_RESULTARG, D3DTA_CURRENT);
}

CVectorObject::ReflectionStages planar_material_stages(int pass) {
    if (pass != 0) return {};
    const int stages = int(std::min({g_D3DDCaps.MaxTextureBlendStages, g_D3DDCaps.MaxSimultaneousTextures, DWORD(8)}));
    int next = 0;
    DWORD op = 0;
    for (; next < stages; ++next) {
        g_D3DD->GetTextureStageState(next, D3DTSS_COLOROP, &op);
        if (op == D3DTOP_DISABLE) break;
    }
    if (next == 0 || next >= stages) return {};
    State::ReflectionMaterial material;
    for (int i = 0; i < next; ++i) {
        if (!stage_reads(i)) continue;
        IDirect3DBaseTexture9 *texture = nullptr;
        g_D3DD->GetTexture(i, &texture);
        if (!texture) continue;
        texture->Release();
        auto [seen, new_texture] = g_state.reflection_maps_seen.try_emplace(texture);
        if (new_texture) {
            const auto picture = picture_name(texture);
            if (!picture.empty() && !picture.ends_with(L"_gloss")) {
                if (auto found = g_state.maps.find(picture); found != g_state.maps.end()) {
                    if (g_state.reflection_metal) seen->second.shine = found->second[1];
                    if (g_state.reflection_glow) seen->second.emission = found->second[2];
                }
                else {
                    auto [maps, inserted] = g_state.reflection_maps.try_emplace(picture);
                    if (inserted) {
                        if (g_state.reflection_metal) maps->second.shine = pack_map(picture, L"_s");
                        if (g_state.reflection_glow) maps->second.emission = pack_map(picture, L"_e");
                    }
                    seen->second = maps->second;
                }
            }
        }
        if (!material.shine) material.shine = seen->second.shine;
        if (!material.emission) material.emission = seen->second.emission;
        if (material.emission && (material.shine || !g_state.reflection_metal)) break;
    }
    if (!material.emission && !material.shine) return {};
    CVectorObject::ReflectionStages result{next};
    DWORD alpha_test = FALSE, alpha_blend = FALSE;
    g_D3DD->GetRenderState(D3DRS_ALPHATESTENABLE, &alpha_test);
    g_D3DD->GetRenderState(D3DRS_ALPHABLENDENABLE, &alpha_blend);
    if (material.shine && !alpha_test && !alpha_blend && next + int(material.emission != nullptr) < stages) {
        // DOTPRODUCT3 replicates the signed green channel of _s at half scale to all channels.
        // Retain its alpha for the metal tag and let the next stage supply the RGB emission.
        reflection_stage_texture(next, material.shine);
        g_D3DD->SetTextureStageState(next, D3DTSS_CONSTANT, D3DCOLOR_ARGB(0, 128, 191, 128));
        SetColorOp(next, D3DTOP_DOTPRODUCT3, D3DTA_TEXTURE, D3DTA_CONSTANT);
        SetAlphaOp(next, D3DTOP_DOTPRODUCT3, D3DTA_TEXTURE, D3DTA_CONSTANT);
        ++next;
        ++result.count;
        result.channels = D3DCOLORWRITEENABLE_ALPHA;
    }
    if (material.emission) {
        reflection_stage_texture(next, material.emission);
        // Match the world shader's _e.rgb * _e.a so transparent RGB cannot light up opaque metal.
        SetColorOp(next, D3DTOP_MODULATE, D3DTA_TEXTURE, D3DTA_TEXTURE | D3DTA_ALPHAREPLICATE);
        SetAlphaOpSelect(next, D3DTA_CURRENT);
        ++result.count;
        result.channels |= D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE;
    }
    return result;
}

void draw_reflection_bolts(const D3DXMATRIX &projection, bool planar) {
    if (g_state.lightning_vertices.empty() || !g_state.lightning_vertex || !g_state.lightning_reflection)
        return;
    if (!planar) {
        D3DXVECTOR4 bounds{1, 1, 0, 0};
        for (const auto &vertex : g_state.lightning_vertices) {
            D3DXVECTOR4 clip;
            D3DXVec3Transform(&clip, &vertex.p, &projection);
            if (clip.w <= 0.001f) {
                bounds = {0, 0, 1, 1};  // A triangle may cross the near plane.
                break;
            }
            const float u = 0.5f + 0.5f * clip.x / clip.w;
            const float v = 0.5f - 0.5f * clip.y / clip.w;
            bounds.x = std::min(bounds.x, u);
            bounds.y = std::min(bounds.y, v);
            bounds.z = std::max(bounds.z, u);
            bounds.w = std::max(bounds.w, v);
        }
        if (bounds.z <= 0 || bounds.w <= 0 || bounds.x >= 1 || bounds.y >= 1) return;
        const float dx = 1.0f / float(g_state.width), dy = 1.0f / float(g_state.height);
        g_state.bolt_bounds = {std::max(0.0f, bounds.x - dx), std::max(0.0f, bounds.y - dy),
                               std::min(1.0f, bounds.z + dx), std::min(1.0f, bounds.w + dy)};
    }
    g_D3DD->SetVertexShader(g_state.lightning_vertex);
    g_D3DD->SetPixelShader(g_state.lightning_reflection);
    g_D3DD->SetFVF(BILLBOARD_FVF);
    g_D3DD->SetVertexShaderConstantF(0, &projection._11, 4);
    for (const auto &[state, value] : std::initializer_list<std::pair<D3DRENDERSTATETYPE, DWORD>>{
             {D3DRS_ZENABLE, D3DZB_TRUE}, {D3DRS_ZFUNC, D3DCMP_LESSEQUAL}, {D3DRS_ZWRITEENABLE, FALSE},
             {D3DRS_STENCILENABLE, FALSE},
             {D3DRS_LIGHTING, FALSE}, {D3DRS_FOGENABLE, FALSE}, {D3DRS_CULLMODE, D3DCULL_NONE},
             {D3DRS_ALPHATESTENABLE, FALSE}, {D3DRS_ALPHABLENDENABLE, TRUE}, {D3DRS_BLENDOP, D3DBLENDOP_ADD},
             {D3DRS_SRCBLEND, D3DBLEND_ONE}, {D3DRS_DESTBLEND, D3DBLEND_ONE}, {D3DRS_COLORWRITEENABLE, 0xfu},
             {D3DRS_SEPARATEALPHABLENDENABLE, TRUE}, {D3DRS_SRCBLENDALPHA, D3DBLEND_ONE},
             {D3DRS_DESTBLENDALPHA, D3DBLEND_ONE}, {D3DRS_BLENDOPALPHA, D3DBLENDOP_MAX},
             {D3DRS_SRGBWRITEENABLE, FALSE}, {D3DRS_CLIPPLANEENABLE, 0}}) {
        g_D3DD->SetRenderState(state, value);
    }
    sampler(0, g_state.lightning_texture->Tex(), true, false);
    const D3DXVECTOR4 params{WATER_LEVEL, float(planar), 0, 0};
    g_D3DD->SetPixelShaderConstantF(0, &params.x, 1);
    g_state.water_lightning_drawn = SUCCEEDED(
            g_D3DD->DrawPrimitiveUP(D3DPT_TRIANGLELIST, UINT(g_state.lightning_vertices.size() / 3),
                                   g_state.lightning_vertices.data(), sizeof(SBillboardVertex)));
}

// Mark texels covered by opaque geometry, retaining the native water's sky in the rest of the texture.
bool mark_reflection_coverage() {
    g_D3DD->SetVertexShader(nullptr);
    g_D3DD->SetPixelShader(nullptr);
    g_D3DD->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    for (const auto &[state, value] : std::initializer_list<std::pair<D3DRENDERSTATETYPE, DWORD>>{
             {D3DRS_ZENABLE, D3DZB_TRUE}, {D3DRS_ZFUNC, D3DCMP_GREATER}, {D3DRS_ZWRITEENABLE, FALSE},
             {D3DRS_STENCILENABLE, FALSE}, {D3DRS_FOGENABLE, FALSE}, {D3DRS_ALPHABLENDENABLE, FALSE},
             {D3DRS_ALPHATESTENABLE, FALSE}, {D3DRS_CULLMODE, D3DCULL_NONE}, {D3DRS_CLIPPLANEENABLE, 0},
             {D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_ALPHA}})
        g_D3DD->SetRenderState(state, value);
    SetColorOpSelect(0, D3DTA_DIFFUSE);
    SetAlphaOpSelect(0, D3DTA_DIFFUSE);
    SetColorOpDisable(1);
    D3DVIEWPORT9 vp{};
    g_D3DD->GetViewport(&vp);
    struct Corner { float x, y, z, w; DWORD color; };
    const float w = float(vp.Width) - 0.5f, h = float(vp.Height) - 0.5f;
    const Corner points[] = {{-0.5f, h, 1, 1, ~0u}, {-0.5f, -0.5f, 1, 1, ~0u},
                             {w, h, 1, 1, ~0u}, {w, -0.5f, 1, 1, ~0u}};
    return SUCCEEDED(g_D3DD->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, points, sizeof(Corner)));
}

}  // namespace

bool begin_reflection_materials() {
    auto &view = *g_state.drawing_mirror;
    view.emission_ready =
            SUCCEEDED(g_D3DD->SetRenderTarget(0, view.emission_surface)) &&
            SUCCEEDED(g_D3DD->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1, 0));
    if (!view.emission_ready || (!g_state.reflection_glow && !g_state.reflection_metal))
        return false;
    g_state.reflection_maps_seen.clear();
    CVectorObject::m_SetupReflectionStages = planar_material_stages;
    g_D3DD->SetRenderState(D3DRS_ZFUNC, D3DCMP_EQUAL);
    g_D3DD->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    g_D3DD->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
    return true;
}

bool reflection_keeps(const D3DXVECTOR3 &p, float radius) {
    const auto &m = g_state.reflection_frustum;
    const D3DXVECTOR4 w{m._14, m._24, m._34, m._44};
    for (const D3DXVECTOR4 &axis : {D3DXVECTOR4{m._11, m._21, m._31, m._41},
                                   D3DXVECTOR4{m._12, m._22, m._32, m._42}}) {
        for (float sign : {-1.0f, 1.0f}) {
            const auto plane = w + axis * sign;
            const D3DXVECTOR3 normal{plane.x, plane.y, plane.z};
            if (D3DXVec3Dot(&normal, &p) + plane.w < -radius * D3DXVec3Length(&normal)) return false;
        }
    }
    return p.z + radius > g_state.reflection_clip_z &&
           p.x * w.x + p.y * w.y + p.z * w.z + w.w <= MAX_VIEW_DISTANCE + radius;
}

namespace {

float fallback_material_mirror_level(CMatrixMap &map) {
    const auto &camera = map.m_Camera;
    const auto eye = camera.GetFrustumCenter();
    // Sample the floor near the point of interest. Three agreeing hits keep posts and units from setting its height.
    const int x = g_state.width / 2, y = g_state.height / 2;
    const int dx = std::max(x / 8, 1), dy = std::max(y / 8, 1);
    std::array<float, 5> heights{eye.z, eye.z, eye.z, eye.z, eye.z};
    std::size_t count = 0;
    for (const CPoint &pixel : {CPoint(x, y), CPoint(x - dx, y), CPoint(x + dx, y),
                                CPoint(x, y - dy), CPoint(x, y + dy)}) {
        D3DXVECTOR3 dir, hit;
        camera.CalcPickVector(pixel, dir);
        if (dir.z < 0 && map.Trace(&hit, eye, eye + dir * MAX_VIEW_DISTANCE, TRACE_LANDSCAPE | TRACE_OBJECT, nullptr) &&
            hit.z > WATER_LEVEL + 2.0f && hit.z < eye.z - 1.0f)
            heights[count++] = hit.z;
    }
    std::sort(heights.begin(), heights.end());
    for (std::size_t i = 1; i + 1 < count; ++i) {
        if (heights[i + 1] - heights[i - 1] < 2.0f)
            return heights[i];
    }
    return WATER_LEVEL;
}

constexpr unsigned mirror_hold_surveys = 5, mirror_replace_surveys = 7, mirror_absent_surveys = 12;

void update_material_mirrors(std::array<std::optional<float>, 2> candidates) {
    auto &planes = g_state.material_mirrors;
    std::array<bool, 2> retained{};
    const auto select = [&](State::MaterialMirror &plane, float level) {
        plane.active = true;
        plane.level = level;
        plane.replacement.reset();
        plane.missed = 0;
        plane.absent = 0;
        g_state.mirror_history_ready = false;
        if (g_timing)
            lgr.notice("Shaders: LabPBR mirror {} selected at height {:.2f}")(&plane - planes.data() + 1, level);
    };
    for (std::size_t i = 0; i < planes.size(); ++i) {
        auto &plane = planes[i];
        if (!plane.active) continue;
        const auto same = std::ranges::find_if(candidates, [&](const auto &height) {
            return height && std::abs(*height - plane.level) <= 1.0f;
        });
        if (same != candidates.end()) {
            plane.missed = 0;
            plane.absent = 0;
            plane.replacement.reset();
            retained[i] = true;
            same->reset();
        }
    }
    for (auto &candidate : candidates) {
        if (!candidate) continue;
        const auto slot = std::ranges::find_if(planes, [&](const auto &plane) {
            return !plane.active && (plane.view.color_surface ||
                   (g_state.water_mirror.color_surface && *candidate == WATER_LEVEL));
        });
        if (slot == planes.end()) break;
        select(*slot, *candidate);
        retained[slot - planes.begin()] = true;
        candidate.reset();
    }
    // A replacement must persist. A different challenger or a brief occlusion keeps the current plane.
    for (std::size_t i = 0; i < planes.size(); ++i) {
        auto &plane = planes[i];
        if (!plane.active || retained[i]) continue;
        const auto next = std::ranges::find_if(candidates, [](const auto &height) { return height.has_value(); });
        const auto replacement = next != candidates.end() ? *next : std::nullopt;
        if (next != candidates.end()) next->reset();
        // A sparse survey can briefly miss a floor. Give it longer to return when no other floor needs the slot.
        if (!replacement) {
            plane.replacement.reset();
            plane.missed = 0;
            if (plane.absent < mirror_absent_surveys) ++plane.absent;
            if (plane.absent >= mirror_absent_surveys && plane.weight <= 0) plane.active = false;
            continue;
        }
        plane.absent = 0;
        if (!plane.replacement || std::abs(*replacement - *plane.replacement) > 1.0f) {
            plane.missed = 0;
            plane.replacement = replacement;
        }
        if (!plane.view.color_surface && !(g_state.water_mirror.color_surface && *replacement == WATER_LEVEL))
            continue;
        if (plane.missed < mirror_replace_surveys) ++plane.missed;
        if (plane.missed >= mirror_replace_surveys && plane.weight <= 0)
            select(plane, *replacement);
    }
}

void read_material_mirror_survey(CMatrixMap &map) {
    if (!g_state.mirror_survey) {
        update_material_mirrors({fallback_material_mirror_level(map), std::nullopt});
        return;
    }
    if (!g_state.mirror_survey_pending) return;
    const HRESULT ready = g_state.mirror_survey_ready->GetData(nullptr, 0, 0);
    if (ready == S_FALSE) return;
    g_state.mirror_survey_pending = false;
    if (ready != S_OK) return;

    D3DLOCKED_RECT locked{};
    if (FAILED(g_state.mirror_survey->LockRect(&locked, nullptr, D3DLOCK_READONLY))) return;
    std::array<float, mirror_survey_width * mirror_survey_height> heights;
    auto end = heights.begin();
    for (UINT y = 0; y < mirror_survey_height; ++y) {
        const auto *pixels = reinterpret_cast<const DWORD *>(static_cast<const char *>(locked.pBits) + y * locked.Pitch);
        for (UINT x = 0; x < mirror_survey_width; ++x) {
            if (pixels[x] >> 24)
                *end++ = (float((pixels[x] >> 8) & 0xffff) - 32768.0f) / 16.0f;
        }
    }
    g_state.mirror_survey->UnlockRect();
    std::sort(heights.begin(), end);

    // Every sample covers the same screen area. Find dense bands of nearly equal height,
    // with an area bonus for established planes so small changes in coverage keep their slot.
    std::array<std::optional<float>, 2> candidates;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        std::ptrdiff_t best_score = 0;
        auto last = heights.begin();
        for (auto first = heights.begin(); first != end; ++first) {
            while (last != end && *last - *first <= 1.0f) ++last;
            const auto count = last - first;
            if (count < 4) continue;
            const float height = first[count / 2];
            if (i != 0 && candidates[0] && std::abs(height - *candidates[0]) < 2.75f) continue;
            const bool established = std::ranges::any_of(g_state.material_mirrors, [&](const auto &plane) {
                return plane.active && std::abs(height - plane.level) <= 1.0f;
            });
            const auto score = count * (established ? 5 : 4);
            if (score > best_score) {
                best_score = score;
                candidates[i] = std::abs(height - WATER_LEVEL) <= 0.35f ? WATER_LEVEL : height;
            }
        }
    }
    update_material_mirrors(candidates);
}

void draw_mirror(CMatrixMap &map, State::MirrorView &mirror, float level, bool water) {
    if (!mirror.color_surface || FAILED(g_D3DD->SetRenderTarget(0, mirror.color_surface)) ||
        FAILED(g_D3DD->SetDepthStencilSurface(mirror.depth_surface)) ||
        FAILED(g_D3DD->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0, 1, 0)))
        return;
    const auto &camera = map.m_Camera;
    D3DXMATRIX reflect;
    const D3DXPLANE plane{0, 0, 1, -level};
    D3DXMatrixReflect(&reflect, &plane);
    const D3DXMATRIX view = reflect * camera.GetViewMatrix();
    D3DXMATRIX proj = camera.GetProjMatrix(), inverse;
    // The X flip preserves triangle winding. Give materials a wider view beyond the screen.
    const bool water_plane = level == WATER_LEVEL;
    proj._11 *= water_plane ? -1.0f : -0.75f;
    if (!water_plane) proj._22 *= 0.75f;
    g_state.reflection_frustum = view * proj;
    if (!D3DXMatrixInverse(&inverse, nullptr, &g_state.reflection_frustum)) return;
    const float clip_z = water_plane ? level : level + 0.35f;
    float scale = 0;
    for (float x : {-1.0f, 1.0f}) for (float y : {-1.0f, 1.0f}) {
        const D3DXVECTOR4 corner{x, y, 1, 1};
        D3DXVECTOR4 world;
        D3DXVec4Transform(&world, &corner, &inverse);
        scale = std::max(scale, world.z - clip_z * world.w);
    }
    if (scale <= 0.00001f) return;
    // Make the reflection plane the near clip plane, including for objects with their own user clip planes.
    const D3DXVECTOR4 clip{0, 0, 1.0f / scale, -clip_z / scale};
    D3DXVECTOR4 in_view;
    D3DXMatrixInverse(&inverse, nullptr, &view);
    D3DXMatrixTranspose(&inverse, &inverse);
    D3DXVec4Transform(&in_view, &clip, &inverse);
    proj._13 = in_view.x; proj._23 = in_view.y; proj._33 = in_view.z; proj._43 = in_view.w;
    mirror.view_proj = view * proj;
    if (!D3DXMatrixInverse(&mirror.inverse, nullptr, &mirror.view_proj)) return;
    mirror.level = level;
    g_state.reflection_clip_z = clip_z;
    g_D3DD->SetTransform(D3DTS_VIEW, &view);
    g_D3DD->SetTransform(D3DTS_PROJECTION, &proj);
    for (const auto &[state, value] : std::initializer_list<std::pair<D3DRENDERSTATETYPE, DWORD>>{
             {D3DRS_ZENABLE, D3DZB_TRUE}, {D3DRS_ZFUNC, D3DCMP_LESSEQUAL}, {D3DRS_ZWRITEENABLE, TRUE},
             {D3DRS_STENCILENABLE, FALSE}, {D3DRS_CLIPPLANEENABLE, 0}, {D3DRS_COLORWRITEENABLE, 7},
             {D3DRS_CULLMODE, D3DCULL_CCW}, {D3DRS_ALPHABLENDENABLE, FALSE}})
        g_D3DD->SetRenderState(state, value);
    g_state.drawing_mirror = &mirror;
    map.DrawReflectionScene();
    g_state.drawing_mirror = nullptr;
    if (water && mirror.emission_ready) draw_reflection_bolts(mirror.view_proj, true);
    if (SUCCEEDED(g_D3DD->SetRenderTarget(0, mirror.color_surface)))
        mirror.drawn = mark_reflection_coverage();
}

}  // namespace

void draw_water_reflections(CMatrixMap &map) {
    const auto &camera = map.m_Camera;
    if (!g_state.taken) return;
    const float eye_z = camera.GetFrustumCenter().z;
    const bool water_visible = g_state.water_mask_drawn && eye_z > WATER_LEVEL;
    const bool water = g_state.water_mirror.color_surface && water_visible;
    const bool materials = g_state.mirror_materials && (water || std::ranges::any_of(
            g_state.material_mirrors, [](const auto &plane) { return plane.view.color_surface != nullptr; }));
    const bool bolts = !g_state.mirrored_reflections && g_state.water_lightning_surface &&
                       water_visible && !g_state.lightning_vertices.empty();
    if ((!water && !materials && !bolts) || FAILED(g_state.saved->Capture())) return;
    if (bolts && SUCCEEDED(g_D3DD->SetRenderTarget(0, g_state.water_lightning_surface)) &&
        SUCCEEDED(g_D3DD->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1, 0)))
        draw_reflection_bolts(camera.GetViewMatrix() * camera.GetProjMatrix(), false);
    if (materials) read_material_mirror_survey(map);
    if (water) draw_mirror(map, g_state.water_mirror, WATER_LEVEL, true);
    if (materials) {
        for (auto &plane : g_state.material_mirrors) {
            if (!plane.active) continue;
            const bool fading = plane.missed >= mirror_hold_surveys || plane.absent >= mirror_absent_surveys;
            plane.weight = std::clamp(plane.weight + (fading ? -0.25f : 0.25f), 0.0f, 1.0f);
            if (plane.weight <= 0 || eye_z <= plane.level + 1.0f) continue;
            if (plane.level == WATER_LEVEL && g_state.water_mirror.drawn) {
                plane.sample = &g_state.water_mirror;
            } else if (plane.view.color_surface) {
                g_state.saved->Apply();
                draw_mirror(map, plane.view, plane.level, false);
                if (plane.view.drawn) plane.sample = &plane.view;
            }
        }
    }
    g_D3DD->SetRenderTarget(0, g_state.scene_surface);
    g_D3DD->SetDepthStencilSurface(g_state.depth_surface);
    g_state.saved->Apply();
}

// SolidTex's alpha: 0 where the game's volumetric shadows fell, 1 elsewhere. They were just drawn by the stencil
// (CMatrixMap::DrawShadows: a quad of ShadowColor where it is 1 or more), which still holds them: the same test marks
// them, so a pack can take them out and lay them again after its own light (a night's fog veiled them).
void mark_shadows() {
    struct Corner {
        float x, y, z, rhw;
        D3DCOLOR color;
    };
    const float w = float(g_state.width), h = float(g_state.height);
    const auto quad = [&](D3DCOLOR color) {
        const Corner corners[4] = {{-0.5f, h - 0.5f, 0, 1, color}, {-0.5f, -0.5f, 0, 1, color},
                                   {w - 0.5f, h - 0.5f, 0, 1, color}, {w - 0.5f, -0.5f, 0, 1, color}};
        g_D3DD->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, sizeof(Corner));
    };
    g_state.saved->Capture();
    g_D3DD->SetRenderTarget(0, g_state.solid_surface);
    for (const auto &[state, value] : std::initializer_list<std::pair<D3DRENDERSTATETYPE, DWORD>>{
             {D3DRS_ZENABLE, D3DZB_FALSE}, {D3DRS_ZWRITEENABLE, FALSE}, {D3DRS_ALPHABLENDENABLE, FALSE},
             {D3DRS_ALPHATESTENABLE, FALSE}, {D3DRS_CULLMODE, D3DCULL_NONE}, {D3DRS_FOGENABLE, FALSE},
             {D3DRS_SCISSORTESTENABLE, FALSE}, {D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_ALPHA},
             {D3DRS_FILLMODE, D3DFILL_SOLID}, {D3DRS_TWOSIDEDSTENCILMODE, FALSE}, {D3DRS_STENCILENABLE, FALSE}})
        g_D3DD->SetRenderState(state, value);
    g_D3DD->SetVertexShader(nullptr);
    g_D3DD->SetPixelShader(nullptr);
    g_D3DD->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    g_D3DD->SetTexture(0, nullptr);
    g_D3DD->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    g_D3DD->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    g_D3DD->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    g_D3DD->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    g_D3DD->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    g_D3DD->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    quad(0xffffffff);
    if (FLAG(g_Flags, GFLAG_STENCILAVAILABLE)) {
        for (const auto &[state, value] : std::initializer_list<std::pair<D3DRENDERSTATETYPE, DWORD>>{
                 {D3DRS_STENCILENABLE, TRUE}, {D3DRS_STENCILFUNC, D3DCMP_LESSEQUAL}, {D3DRS_STENCILREF, 1},
                 {D3DRS_STENCILMASK, 0xffffffff}, {D3DRS_STENCILPASS, D3DSTENCILOP_KEEP},
                 {D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP}, {D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP}})
            g_D3DD->SetRenderState(state, value);
        quad(0x00000000);
    }
    if (SUCCEEDED(g_D3DD->SetRenderTarget(0, g_state.scene_surface)) && g_state.effect_coverage_wanted) {
        g_D3DD->SetRenderState(D3DRS_STENCILENABLE, FALSE);
        quad(0x00000000);
        g_state.effect_coverage_drawn = true;
    }
    g_state.saved->Apply();
    g_D3DD->SetRenderTarget(0, g_state.scene_surface);
}

void before_effects() {
    if (!g_state.taken) return;
    g_state.solid_taken = SUCCEEDED(
            g_D3DD->StretchRect(g_state.scene_surface, nullptr, g_state.solid_surface, nullptr, D3DTEXF_NONE));
    if (g_state.solid_taken) mark_shadows();
    g_state.relief_taken = g_state.solid_taken && g_state.relief_surface &&
                           SUCCEEDED(g_D3DD->StretchRect(g_state.solid_surface, nullptr, g_state.relief_surface,
                                                         nullptr, D3DTEXF_NONE));
}

bool solid_taken() { return g_state.taken && g_state.solid_taken; }

// (Colour only: SolidTex's alpha keeps the shadows.)
bool solid_target() {
    if (!solid_taken() || FAILED(g_D3DD->SetRenderTarget(0, g_state.solid_surface))) return false;
    g_D3DD->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN |
                                                          D3DCOLORWRITEENABLE_BLUE);
    return true;
}

void scene_target() {
    if (!g_state.taken) return;
    g_D3DD->SetRenderTarget(0, g_state.scene_surface);
    g_D3DD->SetRenderState(D3DRS_COLORWRITEENABLE, g_state.effect_coverage_drawn ? 7 : 0xf);
}

namespace {
// The pack's passes [first, last): `scene` their SceneTex and the first one's PrevTex. The game's states kept and
// given back; the screen the target after them.
void draw_passes(std::size_t first, std::size_t last, IDirect3DTexture9 *scene, bool fresh) {
    g_state.saved->Capture();
    // The engine's 3D states off: the quad is drawn as it is, every pixel once.
    g_D3DD->SetDepthStencilSurface(nullptr);
    for (const auto &[state, value] : std::initializer_list<std::pair<D3DRENDERSTATETYPE, DWORD>>{
             {D3DRS_ZENABLE, D3DZB_FALSE}, {D3DRS_ZWRITEENABLE, FALSE}, {D3DRS_ALPHABLENDENABLE, FALSE},
             {D3DRS_ALPHATESTENABLE, FALSE}, {D3DRS_CULLMODE, D3DCULL_NONE}, {D3DRS_FOGENABLE, FALSE},
             {D3DRS_STENCILENABLE, FALSE}, {D3DRS_SCISSORTESTENABLE, FALSE}, {D3DRS_SRGBWRITEENABLE, FALSE},
             {D3DRS_COLORWRITEENABLE, 0xf}, {D3DRS_FILLMODE, D3DFILL_SOLID}, {D3DRS_CLIPPING, TRUE},
             {D3DRS_MULTISAMPLEANTIALIAS, FALSE}})
        g_D3DD->SetRenderState(state, value);
    g_D3DD->SetVertexShader(g_state.vertex);
    g_D3DD->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
    const auto &camera = g_MatrixMap->m_Camera;
    const bool stationary = fresh && g_state.mirror_history_ready && g_state.has_previous &&
                            camera.GetViewMatrix() * camera.GetProjMatrix() == g_state.previous_view_proj;
    if (fresh) constants(*g_MatrixMap);
    else again_constants();
    const D3DXVECTOR4 coverage{fresh && g_state.effect_coverage_drawn ? 1.0f : 0.0f, 0, 0, 0};
    g_D3DD->SetPixelShaderConstantF(144, &coverage.x, 1);
    sampler(0, scene, true, false);
    sampler(1, g_state.depth ? static_cast<IDirect3DBaseTexture9 *>(g_state.depth) : g_state.white, true, true);
    // Without before_effects (a frame of no effects' drawing): the picture as it is.
    sampler(solid_sampler, g_state.solid_taken ? g_state.solid : g_state.scene, true, false);
    IDirect3DTexture9 *previous = scene;
    bool history_available = false;
    int bound = 0;  // the pack's pictures the pass before left in the samplers
    for (std::size_t i = first; i < last; ++i) {
        const auto &pass = g_state.passes[i];
        const bool material_pass = pass.output >= 0 && g_state.pack.targets[pass.output].name == "SRefl";
        const bool keep_history = fresh && material_pass && g_state.mirror_history_surface;
        if (keep_history) {
            std::swap(g_state.mirror_history, g_state.targets[pass.output]);
            std::swap(g_state.mirror_history_surface, g_state.target_surfaces[pass.output]);
            history_available = stationary;
            g_state.mirror_history_ready = false;
        }
        IDirect3DSurface9 *output = pass.output < 0 ? g_state.screen : g_state.target_surfaces[pass.output];
        g_D3DD->SetRenderTarget(0, output);
        D3DSURFACE_DESC desc{};
        output->GetDesc(&desc);
        const D3DXVECTOR4 size{float(desc.Width), float(desc.Height), 1.0f / float(desc.Width), 1.0f / float(desc.Height)};
        g_D3DD->SetPixelShaderConstantF(0, &size.x, 1);
        const D3DXVECTOR4 half{size.z, size.w, 0, 0};
        g_D3DD->SetVertexShaderConstantF(0, &half.x, 1);
        // A texture is not read while it is drawn into.
        sampler(2, previous == (pass.output < 0 ? nullptr : g_state.targets[pass.output]) ? nullptr : previous, true, false);
        // The pictures its code reads; what the pass before had further on is taken out (a target still in a
        // sampler could be the one drawn into now).
        int slot = picture_sampler;
        for (int index : pass.inputs.targets)
            sampler(slot++, index == pass.output ? nullptr : g_state.targets[index], true, false);
        for (int index : pass.inputs.textures)
            sampler(slot++, g_state.textures[index], g_state.pack.textures[index].clamp,
                    g_state.pack.textures[index].point);
        // (no map this frame: all far, and ShadowInfo.w says so)
        if (pass.inputs.shadow)
            sampler(slot++, g_state.shadow_drawn ? static_cast<IDirect3DBaseTexture9 *>(g_state.shadow) : g_state.white,
                    true, true);
        if (pass.inputs.voxels) sampler(slot++, g_voxels.texture, true, true);  // (none: VoxelScale.w says so)
        if (pass.inputs.relief) {
            IDirect3DBaseTexture9 *bare = g_state.relief_taken ? g_state.relief
                                          : g_state.solid_taken ? g_state.solid
                                                                : g_state.scene;
            sampler(slot++, pass.inputs.sky && g_state.sky_atlas && g_state.lab_sky ? g_state.sky_atlas : bare, true, false);
        }
        if (pass.inputs.water)  // (not drawn this frame: all water, as before)
            sampler(slot++,
                    g_state.water_mask_drawn ? static_cast<IDirect3DBaseTexture9 *>(g_state.water_mask) : g_state.white,
                    true, false);
        const int mirror_slot = slot;
        const auto bind_mirror = [&](const State::MirrorView &mirror, float weight) {
            int index = mirror_slot;
            if (pass.inputs.water_lightning) {
                const bool planar = mirror.drawn;
                const bool bolts = !g_state.mirrored_reflections && g_state.water_lightning_drawn;
                sampler(index++, planar ? mirror.color : bolts ? g_state.water_lightning : g_state.black, true, !planar);
                const D3DXVECTOR4 reflection{float(bolts), float(planar), mirror.level, weight};
                g_D3DD->SetPixelShaderConstantF(145, &reflection.x, 1);
                g_D3DD->SetPixelShaderConstantF(146, &g_state.bolt_bounds.x, 1);
            }
            if (pass.inputs.mirror_scene) {
                sampler(index++, mirror.drawn ? static_cast<IDirect3DBaseTexture9 *>(mirror.depth) : g_state.white,
                        true, true);
                sampler(index++, mirror.drawn && mirror.emission_ready ? mirror.emission : g_state.black, true, false);
                if (mirror.drawn) {
                    g_D3DD->SetPixelShaderConstantF(147, &mirror.view_proj._11, 4);
                    g_D3DD->SetPixelShaderConstantF(151, &mirror.inverse._11, 4);
                }
            }
            return index;
        };
        std::array<const State::MaterialMirror *, 2> planes{};
        unsigned plane_count = 0;
        if (material_pass && g_state.mirror_materials)
            for (const auto &plane : g_state.material_mirrors)
                if (plane.sample) planes[plane_count++] = &plane;

        const auto draw_quad = [] {
            return SUCCEEDED(g_D3DD->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad.data(), sizeof(Vertex)));
        };
        const auto set_mirror_pass = [](const D3DXVECTOR4 &control) {
            g_D3DD->SetPixelShaderConstantF(155, &control.x, 1);
        };
        slot = plane_count ? bind_mirror(*planes[0]->sample, planes[0]->weight)
                           : bind_mirror(g_state.water_mirror, material_pass ? 0.0f : 1.0f);
        if (pass.inputs.mirror_history) {
            sampler(slot++, history_available ? g_state.mirror_history : nullptr, true, false);
            const D3DXVECTOR4 control{float(history_available), 0, 0, 0};
            g_D3DD->SetPixelShaderConstantF(156, &control.x, 1);
        }
        if (pass.inputs.sky) {
            if (!pass.inputs.relief) sampler(slot++, g_state.sky_atlas ? g_state.sky_atlas : g_state.black, true, false);
            const float angle = g_MatrixMap ? g_MatrixMap->m_SkyAngle : 0.0f;
            const D3DXVECTOR4 rotation{std::cos(angle), std::sin(angle), float(g_state.sky_atlas != nullptr),
                                       0.5f / sky_side};
            g_D3DD->SetPixelShaderConstantF(157, &rotation.x, 1);
        }
        const int now = slot - picture_sampler;
        for (; slot < picture_sampler + bound; ++slot) g_D3DD->SetTexture(slot, nullptr);
        bound = now;
        g_D3DD->SetPixelShader(pass.shader);
        float side = 0, midpoint = 0;
        if (plane_count == 2) {
            side = planes[0]->sample->level < planes[1]->sample->level ? -1.0f : 1.0f;
            midpoint = (planes[0]->sample->level + planes[1]->sample->level) * 0.5f;
        }
        if (pass.inputs.mirror_scene)
            set_mirror_pass({0, side, midpoint, plane_count == 2 ? planes[1]->weight : 0.0f});
        bool drawn = draw_quad();
        if (plane_count == 2) {
            // Sum the premultiplied reflections. Complementary height weights keep coverage at or below one.
            g_D3DD->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            g_D3DD->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
            g_D3DD->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
            g_D3DD->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
            g_D3DD->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
            bind_mirror(*planes[1]->sample, planes[1]->weight);
            set_mirror_pass({0, -side, midpoint, planes[0]->weight});
            drawn = draw_quad() && drawn;
            g_D3DD->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        }
        if (keep_history) g_state.mirror_history_ready = drawn;
        if (fresh && material_pass && pass.inputs.mirror_scene && g_state.mirror_survey) {
            if (g_state.mirror_survey_cooldown) {
                --g_state.mirror_survey_cooldown;
            } else if (!g_state.mirror_survey_pending && SUCCEEDED(g_D3DD->SetRenderTarget(0, g_state.mirror_survey))) {
                const D3DXVECTOR4 survey_half{1.0f / mirror_survey_width, 1.0f / mirror_survey_height, 0, 0};
                g_D3DD->SetVertexShaderConstantF(0, &survey_half.x, 1);
                set_mirror_pass({1, 0, 0, 0});
                g_state.mirror_survey_pending = draw_quad() &&
                        SUCCEEDED(g_state.mirror_survey_ready->Issue(D3DISSUE_END));
                g_state.mirror_survey_cooldown = 3;
                g_D3DD->SetRenderTarget(0, output);
            }
        }
        if (pass.output >= 0) previous = g_state.targets[pass.output];
    }
    g_D3DD->SetRenderTarget(0, g_state.screen);
    g_D3DD->SetDepthStencilSurface(g_state.screen_depth);
    g_state.saved->Apply();
    g_D3DD->SetVertexShader(nullptr);
    g_D3DD->SetPixelShader(nullptr);
}

// The passes after Interface=: the screen as it is now their SceneTex (a copy: the screen is drawn into).
void draw_late() {
    if (!g_state.overlay_surface ||
        FAILED(g_D3DD->StretchRect(g_state.screen, nullptr, g_state.overlay_surface, nullptr, D3DTEXF_NONE)))
        return;
    draw_passes(g_state.split, g_state.passes.size(), g_state.overlay, false);
}

void end_frame() {
    g_state.frame += 1;
    g_state.history += 1;
    release_frame_surfaces();
}
}  // namespace

void finish_scene() {
    if (!g_state.taken || g_state.waiting) return;
    if (g_state.effect_coverage_drawn) g_D3DD->SetRenderState(D3DRS_COLORWRITEENABLE, 0xf);
    time_begin(Part::Passes);
    draw_passes(0, g_state.split, g_state.scene, true);
    g_D3DD->Clear(0, nullptr, D3DCLEAR_ZBUFFER | (FLAG(g_Flags, GFLAG_STENCILAVAILABLE) ? D3DCLEAR_STENCIL : 0), 0,
                  1.0f, 0);
    if (g_state.split < g_state.passes.size() && g_state.over_interface) {
        time_end(Part::Passes);
        g_state.waiting = true;  // (finish_interface: after the interface)
        return;
    }
    if (g_state.split < g_state.passes.size()) draw_late();
    time_end(Part::Passes);
    end_frame();
}

void finish_interface() {
    if (!g_state.taken || !g_state.waiting) return;
    g_state.waiting = false;
    draw_late();
    end_frame();
}

void release() {
    timing_drop();
    release_default();
    ShaderLights::clear();
}

void shutdown() {
    timing_drop();
    release_code();
    release_default();
    g_voxels.wanted = 0;
    voxels_drop();
    g_state.version = 0;
    decide_game_settings(false);
}

void map_changed() {
    if (++g_map_generation == 0) g_map_generation = 1;
    reset_material_mirrors();
    if (g_voxels.map) voxels_drop();  // (its queue holds the cleared map's things)
}

bool game_fog() { return g_game_fog; }

const std::wstring &problem() { return g_state.problem; }

}  // namespace ShaderRender
