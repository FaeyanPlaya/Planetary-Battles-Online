// Spooky: what the passes share.
#ifndef SPOOKY_COMMON
#define SPOOKY_COMMON

static const float3 MoonTint = float3(0.62, 0.72, 1.0);   // the night's light
static const float3 FogTint = float3(0.16, 0.165, 0.22);  // the fog and the haze far away
#define GroundZ MapInfo.x                                 // the water's level: the fog lies on it

// An ordered pattern over 4x4 pixels: each of 16 even steps of 0..1 once in any 4x4 block.
float Bayer2(float2 a) {
    a = floor(a);
    return frac(a.x * 0.5 + a.y * a.y * 0.75);
}
float Bayer4(float2 a) { return Bayer2(a * 0.5) * 0.25 + Bayer2(a) + 0.03125; }

float Hash12(float2 p) {
    float3 p3 = frac(p.xyx * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

float Noise2(float2 p) {
    float2 i = floor(p), f = frac(p);
    float2 u = f * f * (3.0 - 2.0 * f);
    float a = Hash12(i), b = Hash12(i + float2(1, 0)), c = Hash12(i + float2(0, 1)), d = Hash12(i + float2(1, 1));
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

// How bright a fire is now: around 1, each its own way (two waves: cheap for every light at every pixel).
float Flicker(float seed, float t) {
    float w = sin(t * 11.0 + seed * 40.0) * 0.6 + sin(t * 23.7 + seed * 91.0) * 0.4;
    return 1.0 + w * FLICKER * 0.2;
}

// The night: the day's picture darker, greyer, colder.
float3 Night(float3 c) {
    float3 grey = lerp(c, Luma(c).xxx, NIGHT * 0.9);
    return grey * lerp(float3(1, 1, 1), MoonTint, saturate(NIGHT * 1.6)) * (1.0 - NIGHT);
}

// The sky further into the night than the land, its sun and bright clouds tamed (0: a little, as at dusk).
float3 SkyNight(float3 c) {
    float k = saturate(NIGHT * 1.5 + 0.2);
    float3 grey = lerp(c, Luma(c).xxx, k * 0.75);
    grey /= 1.0 + Luma(grey) * k * 1.5;
    return grey * lerp(float3(1, 1, 1), MoonTint, k) * (1.0 - k * 0.6);
}

// The fog's and the haze's colour: the map's sky just above the horizon (its skybox's, not its fog colour, which may
// be far from it) in the night's light as the land has it (what the far land goes into: the sky's own, darker, put
// it out on a bright map), so the far land, the water and the sky meet in one colour.
float3 Haze() { return lerp(Night(SkyHorizon.rgb), FogTint, 0.35); }

float GroundFog(float3 from, float3 to, float dist) {
    const float h = FOGHEIGHT;
    float hc = max(from.z - GroundZ, 0.0), hp = max(to.z - GroundZ, 0.0);
    float ec = exp(-hc / h), ep = exp(-hp / h), dh = hp - hc;
    float column = abs(dh) > 0.01 ? h * (ec - ep) / dh : ec;
    float2 at = to.xy * 0.01 + Time.y * float2(0.02, 0.013);
    float drift = Noise2(at) * 0.6 + Noise2(at * 2.7 + 5.1) * 0.4;
    return 1.0 - exp(-dist * column * FOG * 0.0025 * lerp(0.5, 1.5, drift));
}

// Where the view meets the water (the game draws it without depth: the bottom under it is what the depth holds).
// dir: the view's, the camera above the water; far when it never does.
float WaterAt(float3 dir) { return CameraPos.z > GroundZ && dir.z < -1e-4 ? (GroundZ - CameraPos.z) / dir.z : 1e9; }

// LabPBR materials: a resource pack's maps (world.hlsl's WorldS, the shine, the surfaces' reflections).
#define LABPBR (MATERIALS == 2)
#define REFL_SOURCE Lit
// The words of FLARES, as the least LightInfo.z a flare's light has.
#define All 0
#define Blasts 1
#define Mighty 2
#define FLARE_FROM FLARES  // (what refl.hlsl reflects: the night's picture)

// Waving: leaves and grass (the green of the picture) sway a little in the wind, by where they stand. The place on
// the screen to read instead of uv (the picture there moved).
float2 Wave(float2 uv) {
    if (WAVING <= 0) return uv;
    float3 s = tex2Dlod(SolidTex, float4(uv, 0, 0)).rgb;
    float green = saturate((s.g - max(s.r, s.b)) * 8.0);
    float d = SceneDepth(uv);
    if (green <= 0 || d >= 1) return uv;
    float3 p = WorldPos(uv, d);
    float t = Time.y;
    float w = sin(t * 1.9 + p.x * 0.11 + p.y * 0.07) * 0.7 + sin(t * 3.3 + p.y * 0.13 - p.x * 0.05) * 0.3;
    float pixels = 0.5 * WAVING * green * Proj._11 * SceneSize.x * 0.5 / max(ViewDepth(d), 1.0);
    return uv + float2(w * pixels * SceneSize.z, 0);
}

// Softly to its end: a strong light does not burn out.
float3 Soft(float3 x) { return x / (1.0 + x * 0.6); }

// The shine of a light on a surface (GGX, Smith's shadowing, Schlick's Fresnel, as Spooklementary and I Like Vanilla
// light it): how much of the light comes off it towards the eye. n: the surface's normal, v: towards the eye, l:
// towards the light (each of length 1); rough: LabPBR's roughness, (1 - smoothness) squared; f0: how much it
// reflects head on (a metal: its colour). 0 for a light behind the surface.
float3 Shine(float3 n, float3 v, float3 l, float rough, float3 f0) {
    float nl = saturate(dot(n, l));
    float3 h = normalize(v + l);
    float nv = max(dot(n, v), 0.02), nh = saturate(dot(n, h)), vh = saturate(dot(v, h));
    float a2 = rough * rough;
    float q = nh * nh * (a2 - 1.0) + 1.0;
    float spread = a2 / (3.14159265 * q * q);
    float k = rough * 0.5;
    float seen = 1.0 / ((nl * (1.0 - k) + k) * (nv * (1.0 - k) + k));
    float3 fresnel = f0 + (1.0 - f0) * pow(1.0 - vh, 5.0);
    return fresnel * (spread * seen * 0.25 * nl);
}

// A resource pack's surface as world.hlsl keeps it (WorldS): its roughness (from _s's smoothness, never quite a
// mirror), whether it is a metal (_s's green 230 and up), its F0 (a metal's: the picture's own colour, `tint`).
float Rough(float4 s) { return max((1.0 - s.r) * (1.0 - s.r), 0.06); }
float Metal(float4 s) { return s.g > 229.5 / 255.0 ? 1.0 : 0.0; }
float3 Reflectance(float4 s, float3 picture) {
    float3 tint = picture / max(max(picture.r, max(picture.g, picture.b)), 0.05);
    return lerp(s.ggg, tint * 0.9, Metal(s));
}

#endif
