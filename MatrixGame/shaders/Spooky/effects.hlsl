// Spooky's effects: the engine draws fire, smoke, flashes and shots by this shader in the game's place. Where an
// effect meets the ground or a wall it fades over SOFTFX of the world's units instead of being cut by a hard line.
float4 main(Effect e) {
    if (e.placed < 0.5) return e.color;  // (one drawn in the screen's coordinates: no depth to go by)
    if (e.facing < 0.5) return e.color;  // (one laid on the land, as the capture spots: it touches it all over)
    float fade = 1.0;
    if (SOFTFX > 0) {
        float behind = ViewDepth(SceneDepth(e.screen)) - ViewDepth(e.depth);
        fade = saturate(behind / max(SOFTFX, 0.001));
    }
    // Integrate the ground fog from the camera to the particle. Sky and water behind it have their own fog.
    float3 p = WorldPos(e.screen, e.depth);
    float dist = length(p - CameraPos.xyz);
    float hc = max(CameraPos.z - MapInfo.x, 0.0), hp = max(p.z - MapInfo.x, 0.0);
    float ec = exp(-hc / FOGHEIGHT), ep = exp(-hp / FOGHEIGHT), dh = hp - hc;
    float column = abs(dh) > 0.01 ? FOGHEIGHT * (ec - ep) / dh : ec;
    float visible = exp(-dist * column * FOG * 0.0025);
    visible = min(visible, 1.0 - smoothstep(FogRange.z * 0.45, FogRange.z * 0.93, dist));
    return Faded(e.color, fade * visible);
}
