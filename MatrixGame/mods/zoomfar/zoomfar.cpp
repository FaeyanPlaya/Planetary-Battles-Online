// MatrixGame - licensed under GPLv2 or any later version.
// Отдаление камеры x2 (Camera zoom x2), a personal mod: zoomfar.dll in mods\\zoomfar.
#include "ModApi.hpp"
#include "ModHooks.hpp"

#include "MatrixConfig.hpp"

namespace ZoomFarMod {
namespace {

// Twice the camera's original farthest distance (DistParam 4), for any camera mode.
float max_zoom(int mode) {
    const SCamParam &cp = g_Config.m_CamParams[mode];
    const float span = cp.m_CamDistMax - cp.m_CamDistMin;
    return span > 0.001f ? 8.0f + cp.m_CamDistMin / span : 8.0f;
}

}  // namespace

void init(ModApi::Context &) { ModHooks::hooks().max_zoom = max_zoom; }

}  // namespace ZoomFarMod

PBO_MOD_ENTRY("zoomfar", ZoomFarMod::init)
