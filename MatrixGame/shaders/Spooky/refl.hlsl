// Water reflections at half size. RGB is reflected light, alpha is the weight of the opaque reflection.
// srefl.hlsl, at full size,
// is this code for what a smooth surface of a resource pack's _s reflects with LabPBR materials (SURFREFL): a 1 where
// its ray met something on the screen, 0 where it went off it (final.hlsl puts the sky there).
#include "common.hlsl"
#include "surface.hlsl"

#define ScreenSpace 0
#define Mirrored 1

#if REFLSYSTEM == ScreenSpace
// How far the reflected ray at t is behind what the screen shows there (over 0: behind it); -1e9 off the screen.
// `z`: how far from the eye the ray is there.
float Behind(float3 p, float3 r, float t, out float2 at, out float z) {
    float3 s = ScreenPos(p + r * t);
    at = s.xy;
    z = ViewDepth(s.z);
    // (no early return: the June 2010 compiler got the march's loop wrong with one, every ray "off the screen")
    bool off = s.z <= 0 || s.z >= 1 || any(s.xy != saturate(s.xy));
    float b = z - ViewDepth(SceneDepth(saturate(s.xy)));
    return off ? -1e9 : b;
}
float Behind(float3 p, float3 r, float t, out float2 at) {
    float z;
    return Behind(p, r, t, at, z);
}

float3 ReflectedColor(float2 at) {
    float4 uv = float4(at, 0, 0);
    return tex2Dlod(REFL_SOURCE, uv).rgb + tex2Dlod(WorldG, uv).rgb * PACKGLOW;
}

// March the projected ray in pixel steps to avoid jumping over thin bolts. Interpolate reciprocal view depth,
// which is linear on the screen. The opaque hit limits the trace and the source buffer is depth-tested.
float3 ScreenLightning(float3 p, float3 r, float start, float limit) {
    if (ReflectionInfo.x < 0.5 || limit <= start) return 0;
    float4 a = mul(float4(p + r * start, 1), ViewProj);
    float4 b = mul(float4(p + r * limit, 1), ViewProj);
    if (a.w < DepthParams.z && b.w < DepthParams.z) return 0;
    if (a.w < DepthParams.z) a = lerp(a, b, (DepthParams.z - a.w) / (b.w - a.w));
    if (b.w < DepthParams.z) b = lerp(b, a, (DepthParams.z - b.w) / (a.w - b.w));
    float2 from = a.xy / a.w * float2(0.5, -0.5) + 0.5;
    float2 delta = b.xy / b.w * float2(0.5, -0.5) + 0.5 - from;
    float2 inv = (step(0.0, delta) * 2.0 - 1.0) / max(abs(delta), 1e-6);
    float2 near = (ReflectionBounds.xy - from) * inv, far = (ReflectionBounds.zw - from) * inv;
    float2 lo = min(near, far), hi = max(near, far);
    float enter = max(0.0, max(lo.x, lo.y)), leave = min(1.0, min(hi.x, hi.y));
    if (leave <= enter) return 0;
    int count = int(clamp(ceil(length(delta * SceneSize.xy) * (leave - enter)), 1.0, 96.0));
    float stride = (leave - enter) / float(count);
    float inverseStart = rcp(a.w), inverseDelta = rcp(b.w) - inverseStart;
    float3 result = 0;
    bool found = false;
    // Keep the first hit. A varying break inside this loop miscompiles on the June 2010 compiler.
    [loop] for (int i = 0; i < 96; ++i) {
        if (i < count && !found) {
            float screenT = enter + (i + 0.5) * stride;
            float2 at = from + delta * screenT;
            float4 bolt = tex2Dlod(WaterLightning, float4(at, 0, 0));
            if (bolt.a > 0) {
                float depth = rcp(inverseStart + inverseDelta * screenT);
                float lightDepth = 128.0 * (rcp(bolt.a) - 1.0);
                float tolerance = 0.75 + depth * 0.004 + abs(inverseDelta) * stride * depth * depth * 0.6;
                if (abs(depth - lightDepth) <= tolerance) {
                    float2 edge = min(at, 1 - at);
                    result = bolt.rgb * saturate(min(edge.x, edge.y) * 12.0);
                    found = true;
                }
            }
        }
    }
    return result;
}
#endif

#if REFLSYSTEM == Mirrored
float3 MirrorWorldPos(float2 uv, float depth) {
    float4 p = mul(float4(uv.x * 2.0 - 1.0, 1.0 - 2.0 * uv.y, depth, 1.0), InvMirrorViewProj);
    return p.xyz / p.w;
}


// Keep depth, material tags and emission aligned with the bilinear color footprint.
struct MirrorFootprint {
    float2 uv00, uv10, uv01, uv11;
    float4 weights;
};

MirrorFootprint MirrorTaps(float2 uv) {
    float2 size = max(floor(SceneSize.xy * 0.5), 1.0);
    float2 pixel = uv * size - 0.5;
    float2 f = frac(pixel);
    float2 center = (floor(pixel) + 0.5) / size;
    float2 stepUV = 1.0 / size;
    MirrorFootprint taps;
    float2 first = stepUV * 0.5;
    float2 last = 1.0 - first;
    taps.uv00 = clamp(center, first, last);
    taps.uv10 = clamp(center + float2(stepUV.x, 0), first, last);
    taps.uv01 = clamp(center + float2(0, stepUV.y), first, last);
    taps.uv11 = clamp(center + stepUV, first, last);
    taps.weights = float4((1 - f.x) * (1 - f.y), f.x * (1 - f.y), (1 - f.x) * f.y, f.x * f.y);
    return taps;
}

float2 MirrorAverageUV(MirrorFootprint taps, float4 weights) {
    return taps.uv00 * weights.x + taps.uv10 * weights.y + taps.uv01 * weights.z + taps.uv11 * weights.w;
}

float3 MirrorHit(MirrorFootprint taps, float3 sky, out float4 covered) {
    float4 depth = float4(tex2Dlod(MirrorDepth, float4(taps.uv00, 0, 0)).r,
                          tex2Dlod(MirrorDepth, float4(taps.uv10, 0, 0)).r,
                          tex2Dlod(MirrorDepth, float4(taps.uv01, 0, 0)).r,
                          tex2Dlod(MirrorDepth, float4(taps.uv11, 0, 0)).r);
    covered = taps.weights * (1.0 - step(1.0, depth));
    float total = dot(covered, 1.0);
    if (total <= 0.0001) return sky;
    float4 w = covered / total;
    return MirrorWorldPos(MirrorAverageUV(taps, w), dot(depth, w));
}

struct MirrorLight {
    float3 emission, bolts;
    float boltDepth;
    float2 boltUV;
    float metal;
};

MirrorLight MirrorLighting(MirrorFootprint taps, float4 covered) {
    float4 e00 = tex2Dlod(MirrorEmission, float4(taps.uv00, 0, 0));
    float4 e10 = tex2Dlod(MirrorEmission, float4(taps.uv10, 0, 0));
    float4 e01 = tex2Dlod(MirrorEmission, float4(taps.uv01, 0, 0));
    float4 e11 = tex2Dlod(MirrorEmission, float4(taps.uv11, 0, 0));
    float4 tags = float4(e00.a, e10.a, e01.a, e11.a);
    float4 isBolt = tags > 0.5 ? 1.0 : 0.0;
    float4 boltWeights = taps.weights * isBolt;
    float4 emissionWeights = taps.weights - boltWeights;
    MirrorLight light;
    light.emission = e00.rgb * emissionWeights.x + e10.rgb * emissionWeights.y +
                     e01.rgb * emissionWeights.z + e11.rgb * emissionWeights.w;
    light.bolts = e00.rgb * boltWeights.x + e10.rgb * boltWeights.y +
                  e01.rgb * boltWeights.z + e11.rgb * boltWeights.w;
    float total = dot(boltWeights, 1.0);
    float4 normalizedBolts = boltWeights / max(total, 1e-4);
    light.boltDepth = dot(tags, normalizedBolts);
    light.boltUV = MirrorAverageUV(taps, normalizedBolts);
    light.metal = dot(saturate(tags * 2.0) * (1.0 - isBolt), covered) / max(dot(covered, 1.0), 1e-4);
    return light;
}

float3 MirrorRadiance(float3 color, float reflectivity) {
    // Keep less diffuse moonlight for surfaces with high F0 as well as encoded LabPBR conductors.
    return Night(color) * (0.65 * (1.0 - 0.75 * reflectivity * saturate(NIGHT * 1.25)));
}

#endif

#if REFLSYSTEM == Mirrored
float4 PlanarWater(float3 p, float3 r, float water) {
    // The bent ray looks up a point in the mirrored view. A representative distance keeps the lookup continuous.
    float2 at = ScreenPos(p + float3(r.xy, -r.z) * min(water * 0.5, 120.0)).xy;
    float2 uv = float2(1.0 - at.x, at.y);
    float2 edge = min(at, 1.0 - at);
    float edgeFade = smoothstep(0.0, 0.025, min(edge.x, edge.y));
    if (edgeFade <= 0) return 0;
    float4 base = tex2Dlod(WaterLightning, float4(uv, 0, 0));
    MirrorFootprint taps = MirrorTaps(uv);
    float4 covered;
    float3 hit = MirrorHit(taps, p + r * FogRange.z, covered);
    MirrorLight light = MirrorLighting(taps, covered);
    float fog = GroundFog(p, hit, min(length(hit - p), FogRange.z));
    float foreground = GroundFog(CameraPos.xyz, p, water);
    float boltFog = fog;
    if (light.boltDepth > 0.5) {
        float3 eye = float3(CameraPos.xy, 2.0 * GroundZ - CameraPos.z);
        float3 throughWater = MirrorWorldPos(light.boltUV, 0);
        float w = mul(float4(throughWater, 1), MirrorViewProj).w;
        float3 bolt = eye + (throughWater - eye) * (128.0 * (rcp(light.boltDepth * 2.0 - 1.0) - 1.0) / max(w, 1e-3));
        boltFog = GroundFog(p, bolt, min(length(bolt - p), FogRange.z));
    }
    float3 color = MirrorRadiance(base.rgb, light.metal);
    // Lit already includes fog over open water. Composite reflected fog where the reflection replaces it.
    color = lerp(lerp(color, Haze() * base.a, fog), Haze() * base.a, foreground);
    float3 glow = light.emission * (PACKGLOW * (1.0 - fog)) + light.bolts * (1.0 - boltFog);
    return float4(color + glow * (1.0 - foreground), base.a) * edgeFade;
}
#endif

float4 WaterScene(float3 p, float3 r, float water, float strength) {
    if (REFLECT <= 0) return 0;
    // Along the reflected ray in steps that grow (near: fine, far: the whole island in reach) until it goes behind
    // what the screen shows; then halved 6 times to where it does.
    // From over the waves' crests (2.6 over the water; the depth may hold the water's own surface with its waves, and
    // a ray under them met the water at once and reflected the water itself).
    if (strength <= 0) return 0;
#if REFLSYSTEM == Mirrored
    return ReflectionInfo.y > 0.5 ? PlanarWater(p, r, water) * strength : 0;
#else
    strength *= smoothstep(0.003, 0.025, r.z);
    if (strength <= 0) return 0;
    float start = max(4.0, (GroundZ + 3.0 - p.z) / r.z);
    // (the first sample behind kept, the loop run to its end: with a break there the June 2010 compiler lost the hits)
    // A step that went behind what the screen shows by more than the ray itself went away in it passed behind
    // something nearer (a palm, a robot, a wall: what stands before the water on the screen): not a hit, the march
    // goes on past it (it stopped there, and the water behind such a thing reflected nothing).
    float before = start * 0.5, t = start, step = max(4.0, start * 0.25), lo = 0, hi = -1;
    float2 at = 0;
    float zBefore;
    Behind(p, r, before, at, zBefore);
    bool gone = false;
    [loop] for (int i = 0; i < 40; i++) {
        float z;
        float b = Behind(p, r, t, at, z);
        gone = gone || b < -1e8;  // off the screen
        if (!gone && hi < 0 && b > 0 && b < abs(z - zBefore) + 6.0 + t * 0.04) {
            lo = before;
            hi = t;
        }
        before = t;
        zBefore = z;
        t += step;
        step *= 1.25;
    }
    float4 reflection = 0;
    float limit = FogRange.z;
    if (hi >= 0) {
        [unroll] for (int k = 0; k < 6; k++) {
            float mid = (lo + hi) * 0.5;
            if (Behind(p, r, mid, at) > 0) hi = mid;
            else lo = mid;
        }
        float error = Behind(p, r, hi, at);
        float3 hit = WorldPos(at, SceneDepth(at));
        float thickness = 6.0 + hi * 0.04;
        if (error >= 0 && error < thickness && hit.z > GroundZ + 2.6) {
            float2 edge = min(at, 1 - at);
            float fade = saturate(min(edge.x, edge.y) * 12.0) * saturate(1.5 - hi / 4000.0);
            float confidence = (1.0 - smoothstep(thickness * 0.5, thickness, error)) *
                               smoothstep(GroundZ + 2.6, GroundZ + 4.0, hit.z);
            float weight = fade * strength * confidence;
            reflection = float4(ReflectedColor(at) * weight, weight);
            limit = hi;
        }
    }
    reflection.rgb += ScreenLightning(p, r, start, limit) * strength;
    return reflection;
#endif
}

float4 WaterRefl(float2 uv) {
    if (REFLECT <= 0 && !SKYREFL) return 0;
    uv = ScenePixel(uv);
    float3 dir = normalize(WorldPos(uv, 1) - CameraPos.xyz);
    float d = SceneDepth(uv);
    float water = WaterAt(dir);
    // The water there: the depth holds the bottom under it, or its own surface with the waves (2.6 up and down: the
    // far view and a world pass draw it into the depth); anything higher stands above the water.
    if (water > 1e8) return 0;
    float3 p = CameraPos.xyz + dir * water;
    // Only where the game's water shows (not a road or a base's floor over land under it), as strong as it is there
    // (barely over a shallow flood, where it is nearly clear).
    float wet = WaterSeen(uv);
    if (d < 1) wet *= 1.0 - smoothstep(GroundZ + 2.6, GroundZ + 4.0, WorldPos(uv, d).z);
    if (wet <= 0) return 0;
    // Two wind directions share a periodic slope field. Filter short ripples out first at grazing angles.
    float2 q = p.xy / 1450.0;
    float lod = max(0.0, log2(water * ScreenSize.w * 0.18 / max(-dir.z, 0.01)));
    float2 swell = tex2Dlod(WaveSlope, float4(q + Time.y * float2(0.006, -0.014), 0, lod)).rg - 0.5;
    float2 uv2 = float2(dot(q, float2(2.4, 1.8)), dot(q, float2(-1.8, 2.4)));
    float2 ripple = tex2Dlod(WaveSlope, float4(uv2 - Time.y * float2(0.012, 0.032), 0, lod + 1.58)).rg - 0.5;
    float2 w = swell * 0.088 + float2(dot(ripple, float2(0.8, -0.6)), dot(ripple, float2(0.6, 0.8))) * 0.055;
    float3 r = reflect(dir, normalize(float3(w * WAVESTRENGTH, 1)));
    float fresnel = lerp(0.35, 1.0, pow(1.0 - abs(dir.z), 3.0));
    float strength = fresnel * wet * (1.0 - smoothstep(FogRange.z * 0.45, FogRange.z * 0.93, water));
    float4 scene = WaterScene(p, r, water, strength * REFLECT);
#if SKYREFL
    // Fill only the uncovered part of the reflected view. Preserve additive lightning.
    float covered = saturate(scene.a / max(strength * REFLECT, 0.0001));
    // Distant waves are subpixel. Keep the horizon stable and soften the ripples on clouds.
    float3 skyRay = lerp(float3(dir.xy, -dir.z), r, 0.64 * smoothstep(0.035, 0.25, -dir.z));
    float weight = strength * (1.0 - covered) * smoothstep(0.0, 0.055, -dir.z);
    scene += float4(lerp(Haze(), SkyNight(ReflectionSky(skyRay)), saturate(skyRay.z * 5.0)), 1) * weight;
#endif
    return scene;
}
#if LABPBR
#if REFLSYSTEM == Mirrored
float4 MirrorFloor(float3 p) {
    // Project the receiver onto the plane about which the camera was mirrored.
    p.z = ReflectionInfo.z;
    float4 clip = mul(float4(p, 1), MirrorViewProj);
    float2 at = clip.xy / max(clip.w, 1e-4) * float2(0.5, -0.5) + 0.5;
    float2 edge = min(at, 1 - at);
    float weight = smoothstep(0.0, 0.1, min(edge.x, edge.y));
    if (clip.w < DepthParams.z || weight <= 0) return 0;
    float4 base = tex2Dlod(WaterLightning, float4(at, 0, 0));
    if (base.a <= 0) return 0;
    MirrorFootprint taps = MirrorTaps(at);
    float4 covered;
    float3 hit = MirrorHit(taps, p, covered);
    float reach = length(hit - p);
    MirrorLight light = MirrorLighting(taps, covered);
    float3 color = MirrorRadiance(base.rgb, light.metal) + (light.emission * PACKGLOW + light.bolts) * base.a;
    color = lerp(color, Haze() * base.a, GroundFog(p, hit, reach));
    return float4(color, base.a) * (weight * saturate(1.5 - reach / 2500.0));
}

#endif

// Scene reflections on smooth LabPBR materials come from the selected reflection system.
float4 SurfaceRefl(float2 uv) {
    if (SURFREFL <= 0) return 0;
    float d = SceneDepth(uv);
    float4 s = tex2Dlod(WorldS, float4(uv, 0, 0));
    if (d >= 1 || SpecularCoverage(uv) <= 0) return 0;
#if REFLSYSTEM == Mirrored
    float smoothReceiver = smoothstep(0.42, 0.48, s.r);
    if (smoothReceiver <= 0) return 0;
#else
    if (s.r < 0.45) return 0;
#endif
    float3 p = WorldPos(uv, d);
    float3 n = normalize(tex2Dlod(WorldN, float4(uv, 0, 0)).rgb * 2.0 - 1.0);
#if REFLSYSTEM == Mirrored
    if (MaterialMirror.x > 0) {
        // A sparse survey of visible LabPBR receivers. RG encodes world Z at 1/16-unit precision.
        float height = floor(p.z * 16.0 + 32768.5);
        float material = floor(tex2Dlod(WorldM, float4(uv, 0, 0)).r / 256.0);
        if (material != MAT_OBJECT && material != MAT_LAND) return 0;
        if (s.r < 0.45 || n.z < 0.90 || p.z >= CameraPos.z - 1.0 || height < 0 || height > 65535) return 0;
        if (SceneNormal(uv).z < 0.99) return 0;
        float high = floor(height / 256.0);
        return float4(high / 255.0, (height - high * 256.0) / 255.0, 0, 1);
    }
    if (ReflectionInfo.y < 0.5 || ReflectionInfo.w <= 0 || CameraPos.z <= ReflectionInfo.z) return 0;
    float weight = (1.0 - smoothstep(1.5, 3.5, abs(p.z - ReflectionInfo.z))) * smoothstep(0.75, 0.90, n.z);
    if (MaterialMirror.y != 0) {
        // Yield the overlap only as the other plane fades in.
        float side = smoothstep(-0.5, 0.5, (p.z - MaterialMirror.z) * MaterialMirror.y);
        weight *= lerp(1.0, side, MaterialMirror.w);
    }
    if (weight <= 0) return 0;
    return MirrorFloor(p) * (weight * smoothReceiver * ReflectionInfo.w);
#else
    float3 dir = normalize(p - CameraPos.xyz);
    float3 r = reflect(dir, n);
    float far = length(p - CameraPos.xyz);
    p += n * (0.5 + far * 0.002);
    float start = 1.5 + far * 0.004;
    float before = start * 0.5, t = start, step = max(1.5, start * 0.5), lo = 0, hi = -1;
    float2 at = 0;
    float zBefore;
    Behind(p, r, before, at, zBefore);
    bool gone = false;
    [loop] for (int i = 0; i < 28; i++) {
        float z;
        float b = Behind(p, r, t, at, z);
        gone = gone || b < -1e8;
        if (!gone && hi < 0 && b > 0 && b < abs(z - zBefore) + 4.0 + t * 0.04) {
            lo = before;
            hi = t;
        }
        before = t;
        zBefore = z;
        t += step;
        step *= 1.3;
    }
    if (hi >= 0) {
        [unroll] for (int k = 0; k < 5; k++) {
            float mid = (lo + hi) * 0.5;
            if (Behind(p, r, mid, at) > 0) hi = mid;
            else lo = mid;
        }
        float error = Behind(p, r, hi, at);
        float thickness = 4.0 + hi * 0.04;
        if (error >= 0 && error < thickness) {
            float2 edge = min(at, 1 - at);
            float weight = saturate(min(edge.x, edge.y) * 10.0) * saturate(1.5 - hi / 2500.0) *
                           (1.0 - smoothstep(thickness * 0.5, thickness, error));
            return float4(ReflectedColor(at) * weight, weight);
        }
    }
    return 0;
#endif
}
#endif

float4 main(float2 uv : TEXCOORD0) : COLOR {
#ifdef SURFACE_PASS
#if LABPBR
    return SurfaceRefl(ScenePixel(uv));
#else
    return 0;
#endif
#else
    return WaterRefl(uv);
#endif
}
