// MatrixGame - licensed under GPLv2 or any later version.
#pragma once
#include <cstdint>
#include <vector>

struct SSkin;
struct D3DXMATRIX;
class CMatrixMapStatic;

// Frame preparation and device lifecycle. No ownership of simulation objects.
void CheckEmbeddedVisibility(const std::vector<CMatrixMapStatic *> &objects);
void PrepareMapGroups(const std::vector<CMatrixMapStatic *> &objects);
void ClearMapDrawCache();
bool PlainMapSkin(const SSkin *skin, bool allow_cutout);

bool LayeredMapSkin(const SSkin *skin);

namespace ShaderRender {
enum class InstanceMaterial { Basic, Gloss, Mask, GlossMask, Side, SideGloss };
void instance_overlay();
bool begin_instances(const D3DXMATRIX *matrices, unsigned count, bool depth, bool cutout, bool plain = false,
                     InstanceMaterial material = InstanceMaterial::Basic, float u = 0, float v = 0, bool reuse_constants = false);
void end_instances();
}
class CVectorObjectAnim;
bool RobotModuleSkin(const SSkin *skin, ShaderRender::InstanceMaterial &material);
bool DrawRobotModule(CVectorObjectAnim *graph, const D3DXMATRIX &world, unsigned tint, std::uintptr_t texture, bool invert);
