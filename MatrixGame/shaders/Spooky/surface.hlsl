// The picture's alpha controls the strength of _s without changing its smoothness or metal code.
// The low eight bits of WorldM's red hold coverage; sample a pixel centre so material bits cannot bleed into it.
#ifndef PBO_SURFACE_COVERAGE
#define PBO_SURFACE_COVERAGE
#if LABPBR
float SpecularCoverage(float2 uv) {
    float packed = tex2Dlod(WorldM, float4(ScenePixel(uv), 0, 0)).r;
    return frac(packed / 256.0) * (256.0 / 255.0);
}
#endif
#endif
