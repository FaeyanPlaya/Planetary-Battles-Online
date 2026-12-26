// GlowB is already blurred at quarter resolution. Sample it every three texels
// with Gaussian weights at 1/16 resolution so the outer halo fades gradually.
float3 GlowRow(float2 uv, float2 dx) {
    float3 c = (tex2D(GlowB, uv + dx).rgb + tex2D(GlowB, uv - dx).rgb) * 0.35269226;
    c += (tex2D(GlowB, uv + 3 * dx).rgb + tex2D(GlowB, uv - 3 * dx).rgb) * 0.12974823;
    c += (tex2D(GlowB, uv + 5 * dx).rgb + tex2D(GlowB, uv - 5 * dx).rgb) * 0.01755951;
    return c;
}

float4 main(float2 uv : TEXCOORD0) : COLOR {
    float2 dx = float2(SceneSize.z * 6, 0);
    float2 dy = float2(0, SceneSize.w * 6);
    float3 c = (GlowRow(uv + dy, dx) + GlowRow(uv - dy, dx)) * 0.35269226;
    c += (GlowRow(uv + 3 * dy, dx) + GlowRow(uv - 3 * dy, dx)) * 0.12974823;
    c += (GlowRow(uv + 5 * dy, dx) + GlowRow(uv - 5 * dy, dx)) * 0.01755951;
    return float4(c, 1);
}
