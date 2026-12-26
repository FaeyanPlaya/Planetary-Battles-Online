// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include <string>

struct IDirect3DTexture9;
struct _D3DMATRIX;
struct D3DXVECTOR3;
class CMatrixMap;
class CMatrixMapStatic;
class CBillboardLine;
class CTextureManaged;

// The chosen shader pack (ShaderPacks) over the battle's picture: the frame's 3D is drawn into a texture of its own
// with a depth the passes can read, then the pack's passes draw it onto the screen, and the interface comes on top.
// Drawing only: nothing here is read by a battle.
namespace ShaderRender {

// Before the frame is cleared: with a pack on and ready, the 3D goes into the pack's scene texture (and the effects
// add their lights, ShaderLights).
void begin_frame();
// A pack's shadow map (its Shadow= line): before the picture's 3D, true when this frame has one. Its depth is then
// the target and the device's view and projection are the map light's over what the camera sees: the caller draws
// what casts shadows (the objects, the land) and calls shadow_end, then sets the camera's view and projection.
bool shadow_begin();
void shadow_end();
// Whether a thing (its ball: the centre, the radius) reaches what this frame's shadow map covers.
bool shadow_keeps(float x, float y, float z, float radius);
// A pack's world pass (its World= line): before the picture's 3D, true when this frame has one. Its targets are then
// the device's and its shader draws what the caller draws next (the objects, the land: g_WorldDrawHook sets each
// draw up); world_material before a thing says what it is (ShaderPacks::Material) and which (its address: where
// its parts were a frame ago is kept by it; null: the land, which does not move). Then world_end.
bool world_begin();
void world_material(int material, const void *who);
// For the next mask/back draw, retain the skin's base material while reading the overlay's emission.
void world_overlay_material(IDirect3DTexture9 *picture, IDirect3DTexture9 *mask);
void bind_gloss_reflection();
void clear_gloss_reflection();
// The texture for the place of a model's gloss (_gloss: the sky's reflection over its picture, added by the game):
// the gloss itself, or black (nothing added) while this frame's world pass reads a resource pack's _s and the
// picture has one: the pack lights that surface's shine by its smoothness and metal itself (docs/SHADERS.md).
IDirect3DTexture9 *gloss(IDirect3DTexture9 *gloss, IDirect3DTexture9 *picture);
// The resource packs changed (applied in the menu): the packs' maps and which pictures have an _s are looked for again.
void forget_pack_maps();
// Whether a thing of the map's own (not one that fights) is big enough on the screen for the world pass to draw it.
bool world_keeps(float x, float y, float z, float radius);
void world_end();
// A pack's water (its Water= line): instead of the game's water passes, true when the pack draws it this frame. The
// caller sets the water's vertices and draws its parts, water_part before each (the map's mask of where the water is
// there, null: all of it, outside the map; the part's world matrix), then water_end.
bool water_begin(IDirect3DTexture9 *texture, IDirect3DTexture9 *reflection);
void water_part(IDirect3DTexture9 *mask, const _D3DMATRIX &world);
void water_end();
// Where the game's water shows, for a pack's pass that reads it (WaterSeen): true when it is wanted this frame. The
// caller draws the water's parts again after the game's drawing, each with its group's mask in texture 0 (its first
// texture coordinates), water_mask_open before the parts outside the map (all water), then water_mask_end.
bool water_mask_begin();
void water_mask_open();
void water_mask_end();
// A pack's effects (its Effects= line): between these the effects' draws go through its shader (g_WorldDrawHook
// sets each up from the game's texture stages; one the code cannot do stays the game's).
void effects_begin();
void effects_end();
void reflect_lightning(const CBillboardLine *lines, int count, CTextureManaged *texture);
bool reflection_keeps(const D3DXVECTOR3 &p, float radius);
bool begin_reflection_materials();
void draw_water_reflections(CMatrixMap &map);
// The 3D without the effects is drawn (CMatrixMap::Draw, before DrawEffects): kept for the passes' SolidTex, its
// alpha 0 where the game's volumetric shadows fell (from the stencil they were drawn with).
void before_effects();
// Whether SolidTex was taken this frame: then the interface's marks on the ground (selection rings, paths, the
// resources' figures) are drawn after the effects into the picture and, between solid_target and scene_target, into
// SolidTex too, so the pack does not take them for glow.
bool solid_taken();
bool solid_target();
void scene_target();
// After the battle's 3D (CMatrixMap::Draw, before the interface): the passes onto the screen, which becomes the
// target again. Nothing when begin_frame did not take the frame.
void finish_scene();
// After the interface, before the cursor: a pack's passes after its Interface= line while its setting has them over
// the interface (finish_scene left them). Nothing otherwise.
void finish_interface();
// A thing of the map is being deleted: a pack's voxel copy (its Voxels= line) lets go of it.
void voxels_forget(const CMatrixMapStatic *object);
// Measuring (PBO_SHADER_TIMING=1 in the environment: the lab's runs): the video card's time for each part of a
// battle frame, even without a pack, and the time spent submitting its commands. Averages go into test.log.
enum class Part { Preparation, Objects, SelectedObjects, Terrain, GameShadows, Shadow, World, Water, Effects, Passes, Frame, Count };
void timing_frame_begin();
void timing_frame_end();
void time_begin(Part part);
void time_end(Part part);
// Lost device: the default pool's textures go (made again on the next frame).
void release();
// The battle is over: everything goes.
void shutdown();
// The map was cleared: what was kept of it (the land's normals, the voxel copy, the horizon's colour) is made again
// for the next one, even one at the same address.
void map_changed();
// Whether the game draws its own distance fog: not while a pack that turns it off draws (Game.Fog=Off). The pack's
// other game settings (shadows) go into g_Config as each frame begins, the person's back once it stops.
bool game_fog();
// Why the chosen pack does not draw (its code's errors, a texture, the video card), or empty.
const std::wstring &problem();

}  // namespace ShaderRender
