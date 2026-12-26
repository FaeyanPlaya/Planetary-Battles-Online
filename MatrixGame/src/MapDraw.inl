// MatrixGame - licensed under GPLv2 or any later version.
// Included by MatrixMapStatic.cpp. All lists here are visual only and refer to the current sorted view.
#include "MapVisibility.hpp"
#include "RenderStats.hpp"
#include "StandaloneRuntime.hpp"
#include "Interior.hpp"
#include "AutoLod.hpp"
#include <chrono>
#include <bit>
#include <map>
#include <tuple>
#include <atomic>
#include <exception>
#include <float.h>

namespace {
struct DrawItem {
    CMatrixMapObject *prop = nullptr;
    const SSkin *skin = nullptr;
    bool occluder = false;
    bool hidden = false;
    SBigIBSource *lod = nullptr;
    D3DXVECTOR3 view{0,0,0};
    float pixels=0,diameter=0;
    unsigned level=0;
    const SSkin *frame_skin=nullptr;
    int frame=0;
};
std::vector<DrawItem> visual;

DrawItem classify(CMatrixMapStatic *object) {
    if (object->GetObjectType() != OBJECT_TYPE_MAPOBJECT) return {};
    auto *p = static_cast<CMatrixMapObject *>(object);
    if (!p->m_Graph || p->m_Graph->HasLights() ||
        (p->m_BehFlag != BEHF_STATIC && (p->m_BehFlag != BEHF_BURN || p->m_BurnSkinVis != 0))) return {};
    const auto &geo = p->m_Graph->VO()->RenderGeometry();
    if (geo.m_FramesCnt != 1 || geo.m_SurfacesCnt != 1) return {};
    auto *skin = geo.m_Surfaces[0].skin;
    if (!skin) skin = p->m_Graph->GetSkin();
    const auto *material = static_cast<const SMatrixSkin *>(skin);
    const bool solid = material && material->m_Tex && !(material->m_Tex->Flags() & (TF_ALPHATEST | TF_ALPHABLEND));
    return {p, PlainMapSkin(skin, true) ? skin : nullptr, solid && p->m_BehFlag == BEHF_STATIC};
}

// Match the two index layouts used by CVectorObject::Draw, including models from map packs.
template<typename F>
bool mesh_ranges(const SVOGeometry &g, F visit) {
    auto &frame = g.m_Frames[0];
    for (int i = 0; i < frame.m_UnionCnt; ++i) {
        const auto &u = g.m_Unions[g.m_UnionsIdx[frame.m_UnionStart + i]];
        const int64_t start = u.m_IBase < 0 ? -int64_t(u.m_IBase) : int64_t(u.m_TriStart) * 3;
        const int64_t end = start + int64_t(u.m_TriCnt) * 3;
        if (start < 0 || end <= start || end > int64_t(g.m_Idxs.size / sizeof(WORD))) return false;
        if (!visit(u, g.m_Idxs.inds + start)) return false;
    }
    return frame.m_UnionCnt > 0;
}

#include "MapLod.inl"
#include "RobotModules.inl"

// Synchronous range jobs on the Windows pool. No callbacks survive the frame or DLL unload.
template<class F> void scene_ranges(size_t count,size_t grain,F work) {
    static const DWORD cpus=GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (count<2*grain || cpus<3 || !StandaloneSettings::current().scene_threads) {
        work(0,count);
        return;
    }
    struct Jobs {
        size_t count,grain;
        F &work;
        std::atomic<size_t> next{0};
        unsigned fp=_controlfp(0,0);
        std::atomic<bool> failed{false};
        std::exception_ptr error{};
        void run() {
            for (;;) {
                size_t first=next.fetch_add(grain,std::memory_order_relaxed);
                if (first>=count) return;
                try {
                    work(first,std::min(first+grain,count));
                } catch (...) {
                    // Drain all callbacks before unwinding the captured frame data.
                    if (!failed.exchange(true)) error=std::current_exception();
                    return;
                }
            }
        }
        static void CALLBACK worker(PTP_CALLBACK_INSTANCE,void *context,PTP_WORK) {
            auto &jobs=*static_cast<Jobs *>(context);
            constexpr unsigned mask=_MCW_PC|_MCW_RC;
            unsigned old=_controlfp(0,0);
            _controlfp(jobs.fp,mask);
            jobs.run();
            _controlfp(old,mask);
        }
    } jobs{count,grain,work};
    auto task=CreateThreadpoolWork(Jobs::worker,&jobs,nullptr);
    if (!task) { work(0,count); return; }
    size_t helpers=std::min<size_t>({4,cpus-2,(count-1)/grain});
    for (size_t i=0;i<helpers;++i) SubmitThreadpoolWork(task);
    jobs.run();
    WaitForThreadpoolWorkCallbacks(task,TRUE);
    CloseThreadpoolWork(task);
    if (jobs.error) std::rethrow_exception(jobs.error);
}

struct Cover {
    const SBigIBSource *lod = nullptr;
    const CVectorObject *model = nullptr;
    D3DXMATRIX projection;
    float center = 0, radius = 0;
    std::vector<D3DXVECTOR4> clip;
    std::vector<size_t> edge_table;
    std::array<MapVisibility::Patch, 3> patches;
};
std::array<Cover, 24> cached_covers;

void find_hidden(const std::vector<PCMatrixMapStatic> &objects) {
    using namespace MapVisibility;
    const auto &camera = g_MatrixMap->m_Camera;
    const auto &view = camera.GetViewMatrix(), &proj = camera.GetProjMatrix();
    if (camera.FirstPerson() || proj._34 != 1 || proj._44 != 0) return;
    DWORD cull = 0;
    if (FAILED(g_D3DD->GetRenderState(D3DRS_CULLMODE, &cull)) || cull != D3DCULL_CCW) return;
    struct Candidate { float size; int index; float center; };
    static std::vector<Candidate> large;
    static std::vector<Box> boxes;
    large.clear();
    boxes.assign(objects.size(), {});
    for (int i = 0; i < int(objects.size()); ++i) {
        auto *o = objects[i];
        if (!visual[i].prop) continue;
        const auto &at=visual[i].view;
        const float r = o->GetRadius(), z = at.z;
        if (!(r > 0 && z > r && std::isfinite(z))) continue;
        const float x = at.x * proj._11 / z + proj._31, y = at.y * proj._22 / z + proj._32;
        // Project the whole bounding cube with a rasterization margin on all four sides.
        const float w = (std::abs(proj._11) + std::abs(x-proj._31)) * r / (z-r) + .005f;
        const float h = (std::abs(proj._22) + std::abs(y-proj._32)) * r / (z-r) + .005f;
        boxes[i] = {x-w, y+h, x+w, y-h, z-r};
        if (visual[i].occluder && r / z > .016f && std::abs(x) < 1+w && std::abs(y) < 1+h)
            large.push_back({r / z, i, z});
    }
    const size_t count = std::min<size_t>(large.size(), 24);
    std::partial_sort(large.begin(), large.begin()+count, large.end(),
                      [](auto a, auto b) { return a.size > b.size; });
    std::array<bool,24> ready{};
    scene_ranges(count,1,[&](size_t first,size_t end) {
      for (size_t j = first; j < end; ++j) {
        const auto [size, index, center] = large[j];
        auto *prop = visual[index].prop;
        const auto &g = prop->m_Graph->VO()->RenderGeometry();
        const size_t n = g.m_Vertices.size / sizeof(SVOVertex);
        if (!n || n > 8192 || g.m_TrianglesCnt > 8192) continue;
        const auto matrix = prop->GetMatrix() * view * proj;
        auto &cache = cached_covers[j];
        auto &clip = cache.clip;
        auto &patches = cache.patches;
        auto *lod = visual[index].lod;
        if (cache.lod == lod && cache.model == prop->m_Graph->VO() && cache.projection == matrix &&
            cache.center == center && cache.radius == prop->GetRadius()) {
            ready[j]=true;
            continue;
        }
        cache.model = nullptr;
        clip.resize(n);
        for (size_t v = 0; v < n; ++v) D3DXVec3Transform(&clip[v], &g.m_Vertices.verts[v].v, &matrix);
        for (auto &p : patches) {
            p.edges.clear();
            p.depth = 0;
        }
        // The near half can hide smaller models embedded in a closed object.
        auto project = [&](const SVOUnion &u, const WORD *idx) {
            for (int t = 0; t < u.m_TriCnt; ++t, idx += 3) {
                for (int k = 0; k < 3; ++k) if (size_t(u.m_Base + idx[k]) >= n) return false;
                const auto &a = clip[u.m_Base + idx[0]], &b = clip[u.m_Base + idx[1]], &c = clip[u.m_Base + idx[2]];
                if (!(a.z > 0 && b.z > 0 && c.z > 0 && a.w > a.z && b.w > b.z && c.w > c.z)) continue;
                float z = std::max({a.w,b.w,c.w});
                auto point = [](const auto &v) { return Point{v.x/v.w, v.y/v.w}; };
                patches[0].add(point(a),point(b),point(c),z);
                if (z < center) patches[2].add(point(a),point(b),point(c),z);
                if (z < center - prop->GetRadius() * .3f) patches[1].add(point(a),point(b),point(c),z);
            }
            return true;
        };
        if (lod) {
            SVOUnion reduced{};
            reduced.m_TriCnt = lod->size / (3*sizeof(WORD));
            if (!project(reduced, lod->inds)) continue;
        } else if (!mesh_ranges(g, project)) continue;
        cache.lod = lod;
        cache.model = prop->m_Graph->VO();
        cache.center = center;
        cache.radius = prop->GetRadius();
        cache.projection = matrix;
        for (auto &p : patches) {
            if (p.edges.empty()) continue;
            p.finish(&cache.edge_table);
        }
        ready[j]=true;
      }
    });
    // Any patch containing a box must also span its centre tile. Clamping keeps
    // partially off-screen boxes conservative. Final coverage remains exact.
    constexpr int side=8;
    auto tile=[](float v) { return int((std::clamp(v,-1.f,1.f)+1.f)*3.999f); };
    struct Bin { const Patch *items[72]; size_t used=0; };
    std::array<Bin,side*side> bins;
    for (size_t j=0;j<count;++j) if (ready[j])
        for (const auto &p:cached_covers[j].patches) if (!p.edges.empty())
            for (int y=tile(p.bottom);y<=tile(p.top);++y)
                for (int x=tile(p.left);x<=tile(p.right);++x) {
                    auto &bin=bins[y*side+x];
                    bin.items[bin.used++]=&p;
                }
    std::atomic<unsigned> hidden{0};
    scene_ranges(boxes.size(),512,[&](size_t first,size_t end) {
      unsigned hits=0;
      for (size_t i = first; i < end; ++i) {
        const auto &b = boxes[i];
        if (b.near_z <= 0 || visual[i].occluder) continue;
        float x=(b.left+b.right)*.5f,y=(b.bottom+b.top)*.5f;
        if (!std::isfinite(x) || !std::isfinite(y)) continue;
        const auto &bin=bins[tile(y)*side+tile(x)];
        if (std::any_of(bin.items,bin.items+bin.used,[&](const auto *p){ return p->hides(b); })) {
            visual[i].hidden = true;
            ++hits;
        }
      }
      hidden.fetch_add(hits,std::memory_order_relaxed);
    });
    RenderStats::frame.hidden+=hidden.load();
}

#include "Interior.inl"

// Resolve render-only frames alongside classification. They never become occluders.
void classify_frame(CMatrixMapStatic *object, DrawItem &item) {
    if (object->GetObjectType()!=OBJECT_TYPE_MAPOBJECT) return;
    auto *p=static_cast<CMatrixMapObject *>(object);
    auto *graph=p->m_Graph;
    if (!graph || graph->HasLights() || !(p->m_Scale>0) ||
        (p->m_BehFlag!=BEHF_STATIC && p->m_BehFlag!=BEHF_BREAK)) return;
    auto *model=graph->VO();
    const auto &geo=model->RenderGeometry();
    int frame=graph->GetVOFrame();
    if (geo.m_SurfacesCnt!=1 || frame<0 || frame>=geo.m_FramesCnt) return;
    auto *skin=geo.m_Surfaces[0].skin;
    if (!skin) skin=graph->GetSkin();
    if (!PlainMapSkin(skin,true) && !LayeredMapSkin(skin)) return;
    item.frame_skin=skin;
    item.frame=frame;
}

void prepare_visual(const std::vector<PCMatrixMapStatic> &objects) {
    const auto &settings = StandaloneSettings::current();
    visual.clear();
    if (!settings.model_detail && !settings.instancing) module_states.clear();
    if (!settings.trim_hidden) {
        masks.clear();
        prepared_view.ready=false;
    }
    RenderStats::frame.visible = objects.size();
    if (!settings.static_batch && !settings.instancing && !settings.occlusion && !settings.trim_hidden && !settings.model_detail) return;
    visual.resize(objects.size());
    const auto &view=g_MatrixMap->m_Camera.GetViewMatrix();
    const auto &proj=g_MatrixMap->m_Camera.GetProjMatrix();
    const float focal=std::max(std::abs(proj._11)*g_ScreenX,std::abs(proj._22)*g_ScreenY)*.5f;
    const bool project=settings.model_detail || settings.occlusion || settings.trim_hidden;
    scene_ranges(objects.size(),512,[&](size_t first,size_t end) {
        for (size_t i=first;i<end;++i) {
            auto *o=objects[i];
            auto &item=visual[i];
            item=classify(o);
            if (settings.instancing && !item.skin) classify_frame(o,item);
            if (!item.prop || !project) continue;
            D3DXVec3TransformCoord(&item.view,&o->GetGeoCenter(),&view);
            const float r=o->GetRadius();
            if (settings.model_detail && item.skin && r>0 && item.view.z>r) {
                item.pixels=focal/(item.view.z-r);
                item.diameter=2*r*focal/(item.view.z-r);
            }
        }
    });
    prepare_lods(settings.model_detail);
    prepare_modules(objects,settings.model_detail,settings.instancing);
    if (settings.occlusion) find_hidden(objects);
    if (settings.occlusion || settings.trim_hidden) prepare_interior(settings.trim_hidden,objects);
}

using Group = std::vector<CMatrixMapObject *>;
using BatchKey = std::tuple<const SSkin *, const CVectorObject *, DWORD, DWORD, SBigIBSource *>;
// Retain the allocation and contents until membership, masks or transforms change.
template<class Buffer> struct BatchBuffer {
    Buffer *ptr = nullptr;
    UINT capacity = 0;
    BatchBuffer() = default;
    BatchBuffer(const BatchBuffer &) = delete;
    ~BatchBuffer() { if (ptr) ptr->Release(); }

    bool upload(const void *src, UINT bytes) {
        if (bytes > capacity) {
            if (ptr) ptr->Release();
            ptr = nullptr;
            capacity = 0;
            constexpr DWORD usage = D3DUSAGE_WRITEONLY | D3DUSAGE_DYNAMIC;
            HRESULT hr;
            if constexpr (std::is_same_v<Buffer, IDirect3DVertexBuffer9>)
                hr = g_D3DD->CreateVertexBuffer(bytes, usage, VO_FVF, D3DPOOL_DEFAULT, &ptr, nullptr);
            else
                hr = g_D3DD->CreateIndexBuffer(bytes, usage, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &ptr, nullptr);
            if (FAILED(hr)) return false;
            capacity = bytes;
        }
        void *dst = nullptr;
        if (FAILED(ptr->Lock(0, bytes, &dst, D3DLOCK_DISCARD))) return false;
        std::memcpy(dst, src, bytes);
        return SUCCEEDED(ptr->Unlock());
    }
};

struct GeometryBatch {
    BatchBuffer<IDirect3DVertexBuffer9> vb;
    BatchBuffer<IDirect3DIndexBuffer9> ib;
    bool dirty = true;
    std::vector<D3DXMATRIX> transforms;
    std::vector<SVOVertex> vertices;
    std::vector<WORD> indices;
    std::vector<std::pair<size_t, WORD>> removed;
    bool used = false;

    bool draw(const Group &group, const SSkin *skin, SBigIBSource *lod = nullptr) {
        auto *first = group.front();
        const auto &geo = first->m_Graph->VO()->RenderGeometry();
        const size_t n = geo.m_Vertices.size / sizeof(SVOVertex);
        if (!n || n * group.size() > 65535 || geo.m_TrianglesCnt * group.size() > g_D3DDCaps.MaxPrimitiveCount)
            return false;
        static std::vector<std::pair<size_t, WORD>> skip;
        skip.clear();
        // Interior masks refer to original triangle IDs only.
        if (!lod) for (size_t i=0;i<group.size();++i) {
            auto it=masks.find(group[i]);
            if (it!=masks.end()) for (auto face:it->second) skip.emplace_back(i,face);
        }
        if (removed!=skip || transforms.size() != group.size() ||
            !std::equal(group.begin(), group.end(), transforms.begin(),
                        [](auto *p, const auto &m) { return p->GetMatrix() == m; })) {
            dirty = true;
            removed=skip;
            transforms.clear();
            indices.clear();
            vertices.clear();
            if (lod) indices.assign(lod->inds, lod->inds + lod->size/sizeof(WORD));
            else if (!mesh_ranges(geo, [&](const SVOUnion &u, const WORD *idx) {
                for (int i = 0; i < u.m_TriCnt * 3; ++i) {
                    const size_t v = u.m_Base + idx[i];
                    if (v >= n) return false;
                    indices.push_back(WORD(v));
                }
                return true;
            })) return false;
            const size_t stride = indices.size();
            if (!stride || stride * group.size() / 3 > g_D3DDCaps.MaxPrimitiveCount) return false;
            indices.resize(stride * group.size());
            vertices.resize(n * group.size());
            for (size_t i = 0; i < group.size(); ++i) {
                const auto &m = group[i]->GetMatrix();
                transforms.push_back(m);
                for (size_t v = 0; v < n; ++v) {
                    const auto &src = geo.m_Vertices.verts[v];
                    auto &dst = vertices[n*i+v];
                    dst = src;
                    if (group.size()==1) continue;
                    D3DXVec3TransformCoord(&dst.v, &src.v, &m);
                    D3DXVec3TransformNormal(&dst.n, &src.n, &m);
                    if (group[i]->m_Scale != 1) D3DXVec3Normalize(&dst.n, &dst.n);
                }
                if (i) for (size_t k = 0; k < stride; ++k) indices[stride*i+k] = WORD(indices[k]+n*i);
            }
            if (!removed.empty()) {
                size_t dst=0,src=0;
                for (auto [obj,face]:removed) {
                    if (size_t(face)>=stride/3) { transforms.clear(); return false; }
                    size_t end=obj*stride+3*face;
                    while (src<end) indices[dst++]=indices[src++];
                    src+=3;
                }
                while (src<indices.size()) indices[dst++]=indices[src++];
                indices.resize(dst);
            }
        }
        return submit(first, skin, group.size(), lod ? geo.m_TrianglesCnt*group.size() - indices.size()/3 : 0);
    }

    bool submit(CMatrixMapObject *first, const SSkin *skin, size_t count, unsigned saved) {
        if (indices.empty()) { RenderStats::frame.trimmed+=removed.size(); return true; }
        for (int i = 0; i < 4; ++i)
            g_D3DD->SetSamplerState(i, D3DSAMP_MIPMAPLODBIAS, std::bit_cast<DWORD>(first->m_TexBias));
        // Unbatched props retain their original world transform and normal handling.
        const bool normalize = count==1 && (first->m_Scale>1.2f || first->m_Scale<.7f);
        if (normalize) g_D3DD->SetRenderState(D3DRS_NORMALIZENORMALS, TRUE);
        g_D3DD->SetTransform(D3DTS_WORLD, count==1 ? &first->GetMatrix() : &g_MatrixMap->GetIdentityMatrix());
        g_D3DD->SetRenderState(D3DRS_TEXTUREFACTOR, first->GetTerrainColor());
        bool again = skin->m_SetupStages(skin, 0, 0);
        skin->m_SetupTex(skin, 0, 0);
        if (dirty && vb.upload(vertices.data(), vertices.size()*sizeof(SVOVertex)) &&
            ib.upload(indices.data(), indices.size()*sizeof(WORD))) dirty = false;
        const bool ok = !again && !dirty &&
            SUCCEEDED(g_D3DD->SetStreamSource(0, vb.ptr, 0, sizeof(SVOVertex))) &&
            SUCCEEDED(g_D3DD->SetIndices(ib.ptr)) &&
            SUCCEEDED(g_D3DD->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, vertices.size(), 0, indices.size()/3));
        skin->m_SetupClear(skin, 0);
        if (normalize) g_D3DD->SetRenderState(D3DRS_NORMALIZENORMALS, FALSE);
        CVectorObject::DrawBegin(); // Invalidate shared stream bindings
        if (ok) {
            ++RenderStats::frame.draws;
            RenderStats::frame.triangles += indices.size()/3;
            RenderStats::frame.lod_saved += saved;
            RenderStats::frame.trimmed+=removed.size();
            if (count>1) RenderStats::frame.merged += count;
        }
        return ok;
    }
};
std::map<BatchKey, GeometryBatch> merged;
std::unique_ptr<GeometryBatch> scratch;

struct InstanceGroup {
    const SSkin *skin;
    const CVectorObject *model;
    DWORD bias;
    std::array<std::vector<size_t>, 5> visible;
};
using InstanceKey = std::tuple<const SSkin *, const CVectorObject *, DWORD>;
std::map<InstanceKey, InstanceGroup> instance_groups;
std::unordered_map<CMatrixMapObject *, InstanceGroup *> membership;

InstanceGroup &group_for(CMatrixMapObject *p, const SSkin *skin) {
    auto *model = p->m_Graph->VO();
    DWORD bias = std::bit_cast<DWORD>(p->m_TexBias);
    auto &entry = membership[p];
    if (!entry || entry->skin != skin || entry->model != model || entry->bias != bias)
        entry = &instance_groups.try_emplace({skin,model,bias}, skin, model, bias).first->second;
    return *entry;
}

using InstanceList = std::vector<size_t>;
std::vector<InstanceList *> instanced;

// These groups are color-only. Never promote animated or layered props to occluders.
using FrameKey = std::tuple<const CVectorObject *, const SSkin *, DWORD, int>;
std::map<FrameKey, InstanceList> frame_groups;

void prepare_instances(const std::vector<PCMatrixMapStatic> &objects) {
    for (auto &[key,list]:frame_groups) list.clear();
    instanced.assign(visual.size(), nullptr);
    for (auto &[key, group] : instance_groups)
        for (auto &list : group.visible) list.clear();
    for (size_t i = 0; i < visual.size(); ++i) {
        auto &item = visual[i];
        auto *p = item.prop;
        if (item.hidden) continue;
        if (!item.skin) {
            if (!item.frame_skin) continue;
            p=static_cast<CMatrixMapObject *>(objects[i]);
            auto &list=frame_groups[{p->m_Graph->VO(),item.frame_skin,std::bit_cast<DWORD>(p->m_TexBias),item.frame}];
            list.push_back(i);
            instanced[i]=&list;
            continue;
        }
        if (!(p->m_Scale > 0) || (!item.lod && masks.contains(p))) continue;
        auto &group = group_for(p, item.skin);
        auto &list = group.visible[item.level];
        list.push_back(i);
        instanced[i] = &list;
    }
    std::erase_if(frame_groups,[](const auto &entry){return entry.second.empty();});
    for (auto &list : instanced)
        if (list && list->size() < 2) list = nullptr;
}

void draw_instances(bool &constants_ready, const InstanceList &list, bool batching, const std::vector<PCMatrixMapStatic> &objects) {
    using ShaderRender::InstanceMaterial;
    auto prop=[&](size_t k){return static_cast<CMatrixMapObject *>(objects[list[k]]);};
    static std::vector<D3DXMATRIX> data;
    auto &item = visual[list.front()];
    auto *first = prop(0);
    auto *skin=first->m_Graph->VO()->RenderGeometry().m_Surfaces[0].skin;
    auto *mat=static_cast<const SMatrixSkin *>(skin ? skin : first->m_Graph->GetSkin());
    auto material=mat->m_TexGloss ? (mat->m_TexMask ? InstanceMaterial::GlossMask : InstanceMaterial::Gloss)
                                   : (mat->m_TexMask ? InstanceMaterial::Mask : InstanceMaterial::Basic);
    if (!item.skin) batching=false;
    for (size_t start = 0; start < list.size(); start += 2048) {
        size_t end = std::min(start+2048, list.size());
        data.clear();
        for (size_t k = start; k < end; ++k) {
            auto *p = prop(k);
            auto &m = data.emplace_back(p->GetMatrix());
            // The one-pass masked stage selects TEMP and bypasses TFACTOR.
            DWORD tint = material==InstanceMaterial::Mask ? 0xffffffffu : p->GetTerrainColor();
            m._14 = GetColorR(tint);
            m._24 = GetColorG(tint);
            m._34 = GetColorB(tint);
            float scale = p->m_Scale;
            m._44 = (scale > 1.2f || scale < .7f || (batching && list.size() >= 3))
                ? 1.f/scale : 1.f/(scale*scale);
        }
        if (!ShaderRender::begin_instances(data.data(), data.size(), false, false, true, material,
                                           mat->m_TexMask ? mat->m_tu : 0, mat->m_TexMask ? mat->m_tv : 0, constants_ready)) {
            constants_ready = false;
            for (size_t k = start; k < end; ++k) draw_model(prop(k), item.lod);
            continue;
        }
        for (int i = 0; i < 4; ++i)
            g_D3DD->SetSamplerState(i, D3DSAMP_MIPMAPLODBIAS, std::bit_cast<DWORD>(first->m_TexBias));
        g_D3DD->SetRenderState(D3DRS_TEXTUREFACTOR, 0xffffffff);
        CVectorObject::lod_model = first->m_Graph->VO();
        CVectorObject::lod_indices = item.lod;
        first->m_Graph->Draw(0);
        CVectorObject::lod_model = nullptr;
        CVectorObject::lod_indices = nullptr;
        ShaderRender::end_instances();
        constants_ready = true;
        RenderStats::frame.instances += data.size();
        ++RenderStats::frame.batches;
    }
}

#include "HierarchicalLod.inl"

void draw_visual(const std::vector<PCMatrixMapStatic> &objects, bool (*each)(const CMatrixMapStatic &)) {
    const auto &settings = StandaloneSettings::current();
    const bool depth = CVectorObject::m_SetupDepthOnly != nullptr;
    const bool gpu = settings.instancing && each;
    const bool color = !depth && !each && !g_WorldDrawHook && !CVectorObject::m_SetupReflectionStages;
    const bool prepared = visual.size() == objects.size();
    const bool batch = color && (settings.static_batch || !masks.empty());
    const bool hierarchy = color && prepared && settings.model_detail;
    const bool plain = color && prepared && settings.instancing && g_D3DDCaps.VertexShaderVersion >= D3DVS_VERSION(3,0);
    instanced.clear();
    if (plain) prepare_instances(objects);
    if (color) {
        prepare_clusters(hierarchy ? settings.model_detail : 0, settings.static_batch);
    }
    if (!prepared || (!plain && !gpu && !batch && !hierarchy)) {
        for (size_t i = 0; i < objects.size(); ++i) {
            if (prepared && visual[i].hidden && !depth) continue;
            if (!each || each(*objects[i])) draw_model(objects[i], prepared ? visual[i].lod : nullptr);
        }
        if (!each && !batch) merged.clear();
        return;
    }
    // Only uninterrupted plain instance draws share shader registers.
    bool constants_ready = false;
    static std::map<std::pair<BatchKey,int>, Group> groups;
    static std::vector<D3DXMATRIX> matrices;
    static std::vector<Group *> order;
    order.assign(objects.size(), nullptr);
    // The light-space predicate is pure. Reject before constructing batch keys and
    // reuse the result even if the device needs the individual-draw fallback.
    static std::vector<unsigned char> outside_shadow;
    const bool shadow=depth && gpu;
    if (shadow) outside_shadow.resize(objects.size());
    {
        for (size_t i = 0; i < objects.size(); ++i) {
            if (shadow && (outside_shadow[i]=!each(*objects[i]))) continue;
            if ((plain && instanced[i]) || (hierarchy && parents[i]) || (!gpu && !batch)) continue;
            auto &item = visual[i];
            const auto *skin=item.skin ? item.skin : (gpu ? item.frame_skin : nullptr);
            if (!skin || (item.hidden && !depth)) continue;
            auto *p=static_cast<CMatrixMapObject *>(objects[i]);
            if (batch && p->m_Scale<=0) continue;
            auto &group = groups[{{skin, p->m_Graph->VO(), std::bit_cast<DWORD>(p->m_TexBias),
                                   batch ? p->GetTerrainColor() : 0, item.lod}, item.frame}];
            order[i] = &group;
            group.push_back(p);
        }
    }
    for (size_t i = 0; i < objects.size(); ++i) {
        if (shadow && outside_shadow[i]) continue;
        if (visual[i].hidden && !depth) continue;
        if (plain && instanced[i]) {
            if (instanced[i]->front() == i) draw_instances(constants_ready, *instanced[i], settings.static_batch, objects);
            continue;
        }
        constants_ready = false;
        if (hierarchy && parents[i]) {
            auto &parent = *parents[i];
            if (parent.submitted) continue;
            parent.submitted = true;
            if (parent.mesh.submit(visual[i].prop, visual[i].skin, parent.children.size(), parent.simplified)) {
                ++RenderStats::frame.clusters;
                RenderStats::frame.clustered += parent.children.size();
                RenderStats::frame.cluster_saved += parent.skipped;
            } else {
                for (auto child : parent.children) draw_model(objects[child], visual[child].lod);
            }
            continue;
        }
        auto *group = order[i];
        if (!group || group->size()<2 || (batch && !settings.static_batch)) {
            if (group && batch && !visual[i].lod && masks.contains(visual[i].prop)) {
                if (!scratch) scratch = std::make_unique<GeometryBatch>();
                auto &single = *scratch;
                // The scratch batch can serve different models at the same transform.
                single.transforms.clear();
                if (single.draw(Group{visual[i].prop},visual[i].skin)) continue;
            }
            if (shadow || !each || each(*objects[i])) draw_model(objects[i], prepared ? visual[i].lod : nullptr);
            continue;
        }
        if (group->front() != objects[i]) continue;
        if (gpu) {
            matrices.clear();
            for (auto *p : *group) if (shadow || each(*p)) matrices.push_back(p->GetMatrix());
            if (matrices.empty()) continue;
            if (ShaderRender::begin_instances(matrices.data(), matrices.size(), depth,
                    (static_cast<const SMatrixSkin *>(visual[i].skin ? visual[i].skin : visual[i].frame_skin)->m_Tex->Flags() & TF_ALPHATEST) != 0)) {
                draw_model(group->front(), visual[i].lod);
                ShaderRender::end_instances();
                RenderStats::frame.instances += matrices.size();
                ++RenderStats::frame.batches;
                continue;
            }
        } else {
            auto *first = group->front();
            auto &mesh = merged[{visual[i].skin, first->m_Graph->VO(), std::bit_cast<DWORD>(first->m_TexBias),
                                 first->GetTerrainColor(), visual[i].lod}];
            mesh.used = true;
            if (mesh.draw(*group, visual[i].skin, visual[i].lod)) continue;
        }
        for (auto *p : *group) if (shadow || !each || each(*p)) draw_model(p, visual[i].lod);
    }
    std::erase_if(groups, [](auto &pair) { return pair.second.empty(); });
    for (auto &[key, group] : groups) group.clear();
    if (!each) {
        std::erase_if(merged, [](const auto &pair) { return !pair.second.used; });
        for (auto &[key, mesh] : merged) mesh.used = false;
    }
}
} // namespace
