// MatrixGame - licensed under GPLv2 or any later version.
// Test embedded models and scenery behind panels, on a private depth surface. Unrelated units, UI and
// selection masks must never contribute to a zero result. No CPU/GPU wait.
namespace {
struct Pose {
    CVectorObject *mesh;
    D3DXMATRIX matrix;
    int frame;
    bool operator==(const Pose &) const = default;
};
struct Probe {
    CMatrixCannon *object = nullptr;
    std::vector<Pose> pose;
    IDirect3DQuery9 *query = nullptr;
    bool hidden = false;
    bool tested = false;
    void reset() {
        if (query) query->Release();
        query = nullptr;
        hidden = tested = false;
    }
};
struct ProbeView {
    D3DXMATRIX view, projection;
    int width, height;
    std::vector<Pose> walls;
    bool operator==(const ProbeView &) const = default;
};
std::array<Probe, 32> probes;
ProbeView last_view{};
bool have_view = false;

void reset_cannons() {
    have_view = false;
    for (auto &p : probes) p.reset();
}

bool draw_probe_geometry(const Pose &pose) {
    auto &g = pose.mesh->RenderGeometry();
    if (FAILED(g_D3DD->SetTransform(D3DTS_WORLD, &pose.matrix))) return false;
    const auto &frame = g.m_Frames[pose.frame];
    for (int i = 0; i < frame.m_UnionCnt; ++i) {
        const auto &u = g.m_Unions[g.m_UnionsIdx[frame.m_UnionStart+i]];
        const int64_t first = u.m_IBase < 0 ? -int64_t(u.m_IBase) : int64_t(u.m_TriStart)*3;
        const int low = std::max(u.m_IBase, 0);
        if (u.m_Base < 0 || first < 0 || u.m_TriCnt <= 0 ||
            first + int64_t(u.m_TriCnt)*3 > int64_t(g.m_Idxs.size/sizeof(WORD)) ||
            int64_t(u.m_Base)+low+u.m_VerCnt > int64_t(g.m_Vertices.size/sizeof(SVOVertex))) return false;
        if (FAILED(g_D3DD->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, low, u.m_VerCnt, u.m_TriCnt,
                g.m_Idxs.inds+first, D3DFMT_INDEX16, g.m_Vertices.verts+u.m_Base, sizeof(SVOVertex)))) return false;
        ++RenderStats::frame.draws;
        RenderStats::frame.triangles += u.m_TriCnt;
    }
    return frame.m_UnionCnt > 0;
}

void issue_probes(const ProbeView &view, int count, Probe *batch=probes.data()) {
    IDirect3DSurface9 *original = nullptr, *depth = nullptr;
    IDirect3DStateBlock9 *saved = nullptr;
    D3DSURFACE_DESC d{};
    if (FAILED(g_D3DD->GetDepthStencilSurface(&original))) return;
    if (SUCCEEDED(original->GetDesc(&d)) && SUCCEEDED(g_D3DD->CreateStateBlock(D3DSBT_ALL, &saved)) &&
        SUCCEEDED(g_D3DD->CreateDepthStencilSurface(d.Width, d.Height, D3DFMT_D24S8, d.MultiSampleType,
                  d.MultiSampleQuality, TRUE, &depth, nullptr)) && SUCCEEDED(g_D3DD->SetDepthStencilSurface(depth))) {
        bool ok = SUCCEEDED(g_D3DD->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1, 0)) &&
                  SUCCEEDED(g_D3DD->SetVertexShader(nullptr)) && SUCCEEDED(g_D3DD->SetPixelShader(nullptr)) &&
                  SUCCEEDED(g_D3DD->SetFVF(VO_FVF)) &&
                  SUCCEEDED(g_D3DD->SetTransform(D3DTS_VIEW, &view.view)) &&
                  SUCCEEDED(g_D3DD->SetTransform(D3DTS_PROJECTION, &view.projection));
        auto state = [&](D3DRENDERSTATETYPE key, DWORD value) {
            if (FAILED(g_D3DD->SetRenderState(key, value))) ok = false;
        };
        state(D3DRS_ZENABLE, TRUE);
        state(D3DRS_ZWRITEENABLE, TRUE);
        state(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
        state(D3DRS_COLORWRITEENABLE, 0);
        state(D3DRS_LIGHTING, FALSE);
        state(D3DRS_ALPHATESTENABLE, FALSE);
        state(D3DRS_STENCILENABLE, FALSE);
        state(D3DRS_CLIPPLANEENABLE, 0);
        state(D3DRS_SCISSORTESTENABLE, FALSE);
        state(D3DRS_CULLMODE, D3DCULL_CCW);
        g_D3DD->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_DISABLE);
        for (const auto &wall : view.walls) if (ok) ok = draw_probe_geometry(wall);
        state(D3DRS_CULLMODE, D3DCULL_NONE);
        state(D3DRS_ZWRITEENABLE, FALSE);
        // Favour visibility on coincident surfaces.
        state(D3DRS_DEPTHBIAS, std::bit_cast<DWORD>(-0.000001f));
        for (int i = 0; ok && i < count; ++i) {
            auto &p = batch[i];
            if (p.query || p.tested || p.pose.empty()) continue;
            if (FAILED(g_D3DD->CreateQuery(D3DQUERYTYPE_OCCLUSION, &p.query))) continue;
            bool valid = SUCCEEDED(p.query->Issue(D3DISSUE_BEGIN));
            for (const auto &part : p.pose) if (valid) valid = draw_probe_geometry(part);
            p.tested = true;
            if (FAILED(p.query->Issue(D3DISSUE_END)) || !valid) {
                p.query->Release();
                p.query = nullptr;
            }
        }
        g_D3DD->SetDepthStencilSurface(original);
        saved->Apply();
    }
    if (saved) saved->Release();
    if (depth) depth->Release();
    original->Release();
}

// A tiled roof is not a solid. Use its actual opaque triangles as one
// depth surface so that doors, seams and holes remain visible. Only reuse
// results with identical camera, panel poses and target geometry.
struct PanelTest {
    Pose pose;
    size_t index;
    bool hidden=false;
};
struct PanelView {
    ProbeView view;
    std::vector<PanelTest> targets;
    std::array<Probe,256> batch;
    size_t first=0, count=0;
    int stable=0;
    void reset() {
        for (size_t i=0;i<count;++i) batch[i].reset();
        first=count=stable=0;
        targets.clear();
        view.walls.clear();
    }
};
PanelView panels;

bool project_cover(const Pose &wall,const D3DXMATRIX &vp,float limit,MapVisibility::Patch &patch) {
    using namespace MapVisibility;
    const auto &g=wall.mesh->RenderGeometry();
    auto m=wall.matrix*vp;
    patch.edges.clear();
    patch.depth=0;
    if (!mesh_ranges(g,[&](const SVOUnion &u,const WORD *idx) {
        for (int t=0;t<u.m_TriCnt;++t,idx+=3) {
            Point points[3];
            D3DXVECTOR4 clip[3];
            float z=0;
            for (int k=0;k<3;++k) {
                size_t v=u.m_Base+idx[k];
                if (v>=g.m_Vertices.size/sizeof(SVOVertex)) return false;
                D3DXVECTOR4 q;
                D3DXVec3Transform(&q,&g.m_Vertices.verts[v].v,&m);
                if (!(q.z>0 && q.w>q.z)) { z=-1; break; }
                clip[k]=q;
                points[k]={q.x/q.w,q.y/q.w};
                z=std::max(z,q.w);
            }
            if (z<=0) continue;
            if (z<limit) {
                patch.add(points[0],points[1],points[2],z);
                continue;
            }
            // Clip at the target's nearest depth. Interpolate from the
            // nearer endpoint so shared cut edges cancel exactly.
            Point polygon[4];
            int n=0;
            for (int k=0;k<3;++k) {
                auto a=clip[k],b=clip[(k+1)%3];
                if (a.w<limit) polygon[n++]=points[k];
                if ((a.w<limit)==(b.w<limit)) continue;
                if (a.w>b.w) std::swap(a,b);
                float t=(limit-a.w)/(b.w-a.w);
                polygon[n++]={(a.x+t*(b.x-a.x))/limit,(a.y+t*(b.y-a.y))/limit};
            }
            for (int j=2;j<n;++j) patch.add(polygon[0],polygon[j-1],polygon[j],limit);
        }
        return true;
    }) || patch.edges.empty()) return false;
    patch.finish();
    return true;
}

bool extend_bounds(const CVectorObject *vo,int frame,const D3DXMATRIX &world,const D3DXMATRIX &vp,MapVisibility::Box &b) {
    if (frame<0 || frame>=vo->GetFramesCnt()) return false;
    auto *f=vo->GetFrame(frame);
    auto m=world*vp;
    for (int k=0;k<8;++k) {
        D3DXVECTOR3 v{k&1 ? f->m_Max.x : f->m_Min.x,k&2 ? f->m_Max.y : f->m_Min.y,k&4 ? f->m_Max.z : f->m_Min.z};
        float w=v.x*m._14+v.y*m._24+v.z*m._34+m._44;
        if (!(w>0)) return false;
        float x=(v.x*m._11+v.y*m._21+v.z*m._31+m._41)/w;
        float y=(v.x*m._12+v.y*m._22+v.z*m._32+m._42)/w;
        b.left=std::min(b.left,x);
        b.right=std::max(b.right,x);
        b.top=std::max(b.top,y);
        b.bottom=std::min(b.bottom,y);
        b.near_z=std::min(b.near_z,w);
    }
    return true;
}

void moving_cannons(const ProbeView &view,const std::vector<PCMatrixMapStatic> &objects,
                    const std::array<size_t,32> &targets,int count) {
    auto vp=view.view*view.projection;
    static MapVisibility::Patch patch;
    unsigned budget=2048;
    for (int i=0;i<count;++i) {
        auto *o=objects[targets[i]]->AsCannon();
        MapVisibility::Box box{1e30f,-1e30f,-1e30f,1e30f,1e30f};
        bool valid=o->m_UnitCnt>0;
        for (int u=0;valid && u<o->m_UnitCnt;++u) {
            const auto &part=o->m_Unit[u];
            auto *g=part.m_Graph;
            valid=g && extend_bounds(g->VO(),g->GetVOFrame(),part.m_Matrix,vp,box);
        }
        if (!valid) continue;
        box.left-=.003f;
        box.right+=.003f;
        box.top+=.003f;
        box.bottom-=.003f;
        // Different sections can be behind different walls. Retire a
        // section only if one complete front-facing patch covers it.
        unsigned remaining=0xffff;
        for (const auto &wall:view.walls) {
            unsigned tris=wall.mesh->RenderGeometry().m_TrianglesCnt;
            if (tris>budget) continue;
            budget-=tris;
            if (!project_cover(wall,vp,box.near_z-.2f,patch)) continue;
            if (patch.hides(box)) { remaining=0; break; }
            if (patch.right<=box.left || patch.left>=box.right || patch.top<=box.bottom || patch.bottom>=box.top) continue;
            for (int j=0;j<16;++j) {
                if (!(remaining&(1u<<j))) continue;
                float dx=(box.right-box.left)*.25f,dy=(box.top-box.bottom)*.25f;
                float x=box.left+dx*(j%4), y=box.bottom+dy*(j/4);
                if (patch.hides({x-.0001f,y+dy+.0001f,x+dx+.0001f,y-.0001f,box.near_z}))
                    remaining&=~(1u<<j);
            }
            if (!remaining) break;
        }
        if (!remaining) {
            visual[targets[i]].hidden=true;
            ++RenderStats::frame.hidden;
            ++RenderStats::frame.hidden_cannons;
        }
    }
}

void moving_panels(const ProbeView &view,const std::vector<PCMatrixMapStatic> &objects) {
    using namespace MapVisibility;
    static PanelCoverage cover;
    static std::vector<Patch> projected;
    if (projected.size()<view.walls.size()) projected.resize(view.walls.size());
    cover.clear();
    auto vp=view.view*view.projection;
    scene_ranges(view.walls.size(),64,[&](size_t first,size_t end) {
        for (size_t i=first;i<end;++i)
            if (!project_cover(view.walls[i],vp,1e30f,projected[i])) projected[i].edges.clear();
    });
    // The clipping budget depends on wall order.
    for (size_t i=0;i<view.walls.size();++i) cover.add(projected[i]);
    std::atomic<unsigned> hidden{0};
    scene_ranges(objects.size(),256,[&](size_t first,size_t end) {
      unsigned hits=0;
      for (size_t i=first;i<end;++i) {
        if (visual[i].hidden || objects[i]->GetObjectType()!=OBJECT_TYPE_MAPOBJECT) continue;
        auto *o=static_cast<CMatrixMapObject *>(objects[i]);
        if (o->m_BehFlag!=BEHF_STATIC || !o->m_Graph || o->m_Graph->HasLights()) continue;
        auto *vo=o->m_Graph->VO();
        int frame=o->m_Graph->GetVOFrame();
        if (vo->RenderGeometry().m_TrianglesCnt<=12) continue;
        Box b{1e30f,-1e30f,-1e30f,1e30f,1e30f};
        if (!extend_bounds(vo,frame,o->GetMatrix(),vp,b)) continue;
        if (b.left>1.003f || b.right< -1.003f || b.top< -1.003f || b.bottom>1.003f) {
            visual[i].hidden=true;
        } else if (cover.hides({std::max(-1.f,b.left-.003f),std::min(1.f,b.top+.003f),
                                std::min(1.f,b.right+.003f),std::max(-1.f,b.bottom-.003f),b.near_z})) {
            visual[i].hidden=true;
        }
        if (visual[i].hidden) ++hits;
      }
      hidden.fetch_add(hits,std::memory_order_relaxed);
    });
    RenderStats::frame.hidden+=hidden.load();
}

void check_panels(const std::vector<PCMatrixMapStatic> &objects) {
    auto &s=panels;
    static ProbeView view;
    auto &camera=g_MatrixMap->m_Camera;
    view.view=camera.GetViewMatrix();
    view.projection=camera.GetProjMatrix();
    view.width=g_ScreenX;
    view.height=g_ScreenY;
    view.walls.clear();
    auto panel=[](const DrawItem &item) {
        return item.occluder && !item.hidden && item.skin &&
               item.prop->m_Graph->VO()->RenderGeometry().m_TrianglesCnt==2;
    };
    for (auto &item:visual) if (panel(item))
        view.walls.push_back({item.prop->m_Graph->VO(),item.prop->GetMatrix(),0});
    if (view.walls.size()<32 || view.walls.size()>2048 || g_WorldDrawHook) {
        if (!s.view.walls.empty()) s.reset();
        return;
    }
    D3DVIEWPORT9 vp{};
    if (FAILED(g_D3DD->GetViewport(&vp)) || vp.X || vp.Y || vp.Width!=UINT(view.width) ||
        vp.Height!=UINT(view.height) || vp.MinZ!=0 || vp.MaxZ!=1) {
        s.reset();
        return;
    }
    if (!(s.view==view)) {
        s.reset();
        s.view=view;
    }
    // Avoid issuing queries while panning or zooming.
    if (s.stable<4) { ++s.stable; moving_panels(view,objects); return; }
    size_t n=0;
    for (size_t i=0;i<objects.size() && n<4096;++i) {
        if (visual[i].hidden || panel(visual[i]) || objects[i]->GetObjectType()!=OBJECT_TYPE_MAPOBJECT) continue;
        auto *o=static_cast<CMatrixMapObject *>(objects[i]);
        if (o->m_BehFlag!=BEHF_STATIC || !o->m_Graph || o->m_Graph->HasLights()) continue;
        Pose pose{o->m_Graph->VO(),o->GetMatrix(),o->m_Graph->GetVOFrame()};
        if (pose.frame<0 || pose.frame>=pose.mesh->GetFramesCnt() ||
            unsigned(pose.mesh->RenderGeometry().m_TrianglesCnt)>8192) continue;
        if (n==s.targets.size()) s.targets.push_back({pose,i});
        else if (!(s.targets[n].pose==pose)) {
            s.targets[n]={pose,i};
            // A changed pose cannot inherit the old query's result.
        } else s.targets[n].index=i;
        ++n;
    }
    s.targets.resize(n);
    if (s.count) {
        bool waiting=false;
        for (size_t i=0;i<s.count;++i) {
            auto &p=s.batch[i];
            if (!p.query) continue;
            DWORD samples=1;
            HRESULT hr=p.query->GetData(&samples,sizeof(samples),0);
            if (hr==S_FALSE) { waiting=true; continue; }
            if (hr==S_OK && !samples && s.first+i<n && s.targets[s.first+i].pose==p.pose.front())
                s.targets[s.first+i].hidden=true;
            p.reset();
        }
        if (!waiting) { s.first+=s.count; s.count=0; }
    }
    if (!s.count && s.first<n) {
        // Bound both the number of queries and the geometry submitted each frame.
        unsigned triangles=0;
        while (s.first+s.count<n && s.count<s.batch.size() && triangles<32768) {
            auto &pose=s.targets[s.first+s.count].pose;
            auto &p=s.batch[s.count++];
            p.reset();
            p.pose.assign(1,pose);
            triangles+=pose.mesh->RenderGeometry().m_TrianglesCnt;
        }
        issue_probes(s.view,int(s.count),s.batch.data());
    }
    for (const auto &t:s.targets) if (t.hidden) {
        visual[t.index].hidden=true;
        ++RenderStats::frame.hidden;
    }
    if (s.count) moving_panels(view,objects);
}

void reset_probes() {
    panels.reset();
    reset_cannons();
}

void check_embedded(const std::vector<PCMatrixMapStatic> &objects) {
    const auto &camera = g_MatrixMap->m_Camera;
    if (!StandaloneSettings::current().occlusion || camera.FirstPerson() || visual.size() != objects.size()) {
        if (have_view || !panels.view.walls.empty()) reset_probes();
        return;
    }
    check_panels(objects);
    static ProbeView view;
    view.view = camera.GetViewMatrix();
    view.projection = camera.GetProjMatrix();
    view.width = g_ScreenX;
    view.height = g_ScreenY;
    view.walls.clear();
    std::array<size_t,32> targets;
    int count = 0;
    for (size_t i = 0; i < objects.size() && count < int(targets.size()); ++i) {
        auto *o = objects[i];
        if (!o->IsLiveActiveCannon() || visual[i].hidden) continue;
        bool inside = false;
        spatial.query(sphere_box(o,0), [&](size_t slot) {
            if (prepared_view.poses[slot].seen!=prepared_view.frame) return;
            size_t j=prepared_view.poses[slot].index;
            if (!visual[j].occluder) return;
            auto *p = visual[j].prop;
            const auto v = o->GetGeoCenter()-p->GetGeoCenter();
            if (p->GetRadius() <= o->GetRadius() || D3DXVec3LengthSq(&v) >= p->GetRadius()*p->GetRadius()) return;
            inside = true;
            Pose wall{p->m_Graph->VO(), p->GetMatrix(), 0};
            if (std::ranges::find(view.walls, wall) == view.walls.end()) view.walls.push_back(wall);
        });
        if (inside) targets[count++] = i;
    }
    if (!count) { if (have_view) reset_cannons(); return; }
    if (!have_view || !(last_view == view)) {
        reset_cannons();
        last_view = view;
        have_view = true;
        moving_cannons(view,objects,targets,count);
        return;
    }
    bool issue = false;
    static std::vector<Pose> pose;
    for (int i = 0; i < count; ++i) {
        auto *o = objects[targets[i]]->AsCannon();
        auto &p = probes[i];
        pose.clear();
        for (int u = 0; u < o->m_UnitCnt; ++u) {
            const auto &unit = o->m_Unit[u];
            if (!unit.m_Graph) { pose.clear(); break; }
            pose.push_back({unit.m_Graph->VO(), unit.m_Matrix, unit.m_Graph->GetVOFrame()});
        }
        if (p.object != o || p.pose != pose) {
            p.reset();
            p.object = o;
            p.pose = pose;
            continue;
        }
        if (pose.empty()) continue;
        if (p.query) {
            DWORD samples = 1;
            const HRESULT result = p.query->GetData(&samples, sizeof(samples), 0);
            if (result == S_FALSE) continue;
            p.hidden = result == S_OK && !samples;
            p.query->Release();
            p.query = nullptr;
        }
        if (p.hidden) {
            visual[targets[i]].hidden = true;
            ++RenderStats::frame.hidden;
            ++RenderStats::frame.hidden_cannons;
        }
        issue |= !p.tested;
    }
    // Bound the extra rendering work when a moving turret keeps settling into new poses.
    static DWORD last_issue = 0;
    if (issue && timeGetTime() - last_issue >= 250) {
        last_issue = timeGetTime();
        issue_probes(view, count);
        for (int i = 0; i < count; ++i) if (!probes[i].query) probes[i].tested = true;
    }
}
}
