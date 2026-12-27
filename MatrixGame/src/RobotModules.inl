// MatrixGame - licensed under GPLv2 or any later version.
// Included by MapDraw.inl. Never change the animation, model, or matrices used by simulation.
struct ModuleState {
    const CVectorObject *model{};
    unsigned level{};
    SBigIBSource *indices{};
    ShaderRender::InstanceMaterial material{};
    bool seen{};
};
std::unordered_map<CVectorObjectAnim *,ModuleState> module_states;

void prepare_modules(const std::vector<PCMatrixMapStatic> &objects, int detail, bool instances) {
    for (auto &[graph,state]:module_states) state.seen=false;
    const auto &view=g_MatrixMap->m_Camera.GetViewMatrix();
    const auto &proj=g_MatrixMap->m_Camera.GetProjMatrix();
    const float focal=std::max(std::abs(proj._11)*g_ScreenX,std::abs(proj._22)*g_ScreenY)*.5f;
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::microseconds(400);
    for (auto *o:objects) {
        if (!o->IsRobot()) continue;
        auto *robot=o->AsRobot();
        if (robot->m_CurrState==ROBOT_DIP || robot->IsMustDie()) continue;
        for (int i=0;i<robot->m_UnitCnt;++i) {
            const auto &unit=robot->m_Unit[i];
            auto *graph=unit.m_Graph;
            if (!graph || !graph->VO()) continue;
            auto *model=graph->VO();
            const auto &g=model->RenderGeometry();
            if (g.m_SurfacesCnt!=1 || (!instances && !detail)) continue;
            ShaderRender::InstanceMaterial material;
            if (!RobotModuleSkin(g.m_Surfaces[0].skin ? g.m_Surfaces[0].skin : graph->GetSkin(),material)) continue;
            auto &state=module_states[graph];
            if (state.model!=model) state={};
            state.seen=true;
            state.material=material;
            state.model=model;
            state.indices=nullptr;
            // Frame-zero indices may only replace a single-frame mesh.
            if (!detail || proj._34!=1 || proj._44!=0 || g.m_FramesCnt!=1 ||
                !g.m_Vertices.size || g.m_Vertices.size>16384*sizeof(SVOVertex) ||
                g.m_TrianglesCnt<24 || g.m_TrianglesCnt>8192) { state.level=0; continue; }
            const auto &frame=g.m_Frames[0];
            D3DXVECTOR3 at;
            D3DXVec3TransformCoord(&at,&frame.m_GeoCenter,&unit.m_Matrix);
            D3DXVec3TransformCoord(&at,&at,&view);
            const float r=frame.m_Radius;
            if (!(at.z>r && r>0)) { state.level=0; continue; }
            const float pixels=focal/(at.z-r);
            if (2*r*pixels>225*AutoLod::quality[detail]) { state.level=0; continue; }
            state.indices=select_mesh_lod(model,detail,2*r*pixels,pixels,state.level,deadline);
        }
    }
    std::erase_if(module_states,[](const auto &entry){return !entry.second.seen;});
}

struct ModuleCopy { D3DXMATRIX world; unsigned tint; };
using ModuleKey=std::tuple<const CVectorObject *,const SSkin *,int,SBigIBSource *,std::uintptr_t,bool>;
struct ModuleGroup {
    CVectorObjectAnim *graph;
    std::uintptr_t texture;
    ShaderRender::InstanceMaterial material;
    std::vector<ModuleCopy> copies;
};
std::map<ModuleKey,ModuleGroup> module_groups;
std::vector<decltype(module_groups)::value_type *> module_order;
bool module_pass=false, module_batch=false;

void flush_modules(bool depth) {
    module_pass=false;
    if (module_order.empty()) return;
    for (int i=0;i<4;++i)
        g_D3DD->SetSamplerState(i,D3DSAMP_MIPMAPLODBIAS,std::bit_cast<DWORD>(g_MatrixMap->m_BiasRobots));
    static std::vector<D3DXMATRIX> transforms;
    bool constants_ready=false;
    for (auto *entry:module_order) {
        auto &[model,skin,frame,lod,paint,invert]=entry->first;
        auto &group=entry->second;
        auto &copies=group.copies;
        const auto texture=group.texture;
        if (invert) g_D3DD->SetRenderState(D3DRS_CULLMODE,D3DCULL_CW);
        CVectorObject::lod_model=group.graph->VO();
        CVectorObject::lod_indices=lod;
        transforms.clear();
        if (copies.size()>1 && copies.size()<=2048) {
            for (const auto &copy:copies) {
                auto &m=transforms.emplace_back(copy.world);
                if (depth) continue;
                m._14=GetColorR(copy.tint);
                m._24=GetColorG(copy.tint);
                m._34=GetColorB(copy.tint);
                m._44=1.f;
            }
        }
        if (!transforms.empty() && ShaderRender::begin_instances(transforms.data(),transforms.size(),
                                                                depth,false,!depth,group.material,0,0,constants_ready)) {
            group.graph->DrawFrame(frame,texture);
            ShaderRender::end_instances();
            // The camera, fog and light are constant within this colour pass.
            constants_ready=!depth;
            RenderStats::frame.instances+=copies.size();
            ++RenderStats::frame.batches;
        } else {
            constants_ready=false;
            for (auto &copy:copies) {
                g_D3DD->SetRenderState(D3DRS_TEXTUREFACTOR,copy.tint);
                g_D3DD->SetTransform(D3DTS_WORLD,&copy.world);
                group.graph->DrawFrame(frame,texture);
            }
        }
        CVectorObject::lod_model=nullptr;
        CVectorObject::lod_indices=nullptr;
        if (invert) g_D3DD->SetRenderState(D3DRS_CULLMODE,D3DCULL_CCW);
    }
    module_order.clear();
    std::erase_if(module_groups,[](const auto &entry){return entry.second.copies.empty();});
    for (auto &[key,group]:module_groups) group.copies.clear();
}
} // namespace

bool DrawRobotModule(CVectorObjectAnim *graph, const D3DXMATRIX &world, unsigned tint, std::uintptr_t texture, bool invert) {
    if (!module_pass) return false;
    auto it=module_states.find(graph);
    if (it==module_states.end() || it->second.model!=graph->VO()) return false;
    auto &state=it->second;
    if (!module_batch) {
        if (!state.indices) return false;
        CVectorObject::lod_model=graph->VO();
        CVectorObject::lod_indices=state.indices;
        g_D3DD->SetRenderState(D3DRS_TEXTUREFACTOR,tint);
        g_D3DD->SetTransform(D3DTS_WORLD,&world);
        if (invert) g_D3DD->SetRenderState(D3DRS_CULLMODE,D3DCULL_CW);
        graph->Draw(texture);
        if (invert) g_D3DD->SetRenderState(D3DRS_CULLMODE,D3DCULL_CCW);
        CVectorObject::lod_model=nullptr;
        CVectorObject::lod_indices=nullptr;
        return true;
    }
    // Match DrawFrame's surface override. Only side shaders sample team paint.
    using ShaderRender::InstanceMaterial;
    const bool depth=CVectorObject::m_SetupDepthOnly!=nullptr;
    const bool painted=state.material==InstanceMaterial::Side || state.material==InstanceMaterial::SideGloss;
    const auto *skin=graph->VO()->RenderGeometry().m_Surfaces[0].skin;
    if (!skin) skin=graph->GetSkin();
    auto node=module_groups.try_emplace(ModuleKey{graph->VO(),depth ? nullptr : skin,graph->GetVOFrame(),
                                                  state.indices,!depth && painted ? texture : 0u,invert}).first;
    auto &group=node->second;
    if (group.copies.empty()) {
        module_order.push_back(&*node);
        group.graph=graph;
        group.texture=texture;
        group.material=state.material;
    }
    group.copies.push_back({world,tint});
    return true;
}

namespace {
