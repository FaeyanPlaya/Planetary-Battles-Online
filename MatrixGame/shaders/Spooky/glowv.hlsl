// Spooky: the glow blurred down (13 taps by 7 reads).
float4 main(float2 uv : TEXCOORD0) : COLOR {
    float2 step = float2(0, ScreenSize.w);
    float3 c = tex2D(GlowH, uv).rgb * 0.2280051;
    c += (tex2D(GlowH, uv + step * 1.3799416).rgb + tex2D(GlowH, uv - step * 1.3799416).rgb) * 0.3123250;
    c += (tex2D(GlowH, uv + step * 3.2417962).rgb + tex2D(GlowH, uv - step * 3.2417962).rgb) * 0.0691849;
    c += (tex2D(GlowH, uv + step * 5.1423486).rgb + tex2D(GlowH, uv - step * 5.1423486).rgb) * 0.0044875;
    return float4(c, 1);
}
