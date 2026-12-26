// Cubic B-spline reconstruction. Pair adjacent weights so four bilinear
// reads cover the 4x4 neighbourhood with continuous slopes across texels.
float3 BloomAt(sampler2D source, float2 uv, float scale) {
    float2 size = max(floor(SceneSize.xy * scale + 0.5), 1.0);
    float2 p = uv * size - 0.5;
    float2 f = frac(p);
    float2 g = 1.0 - f;
    float2 w0 = g * g * g / 6.0;
    float2 w3 = f * f * f / 6.0;
    float2 right = (1.0 + f * (3.0 + f * (3.0 - 2.0 * f))) / 6.0;
    float2 center = floor(p) + 0.5;
    float2 lo = (center - w0 / (1.0 - right)) / size;
    float2 hi = (center + 1.0 + w3 / right) / size;
    float3 a = lerp(tex2D(source, lo).rgb, tex2D(source, float2(hi.x, lo.y)).rgb, right.x);
    float3 b = lerp(tex2D(source, float2(lo.x, hi.y)).rgb, tex2D(source, hi).rgb, right.x);
    return lerp(a, b, right.y);
}
