// MatrixGame - licensed under GPLv2 or any later version.
// Included inside MapDraw's private namespace.
struct LocalMesh {
    std::vector<Interior::Point> points;
    std::vector<Interior::Face> faces;
    Interior::Kernel kernel;
    Interior::Bounds bounds;
    std::vector<WORD> canonical;
    uint64_t key=0;

    void init(const SVOGeometry &g) {
        size_t n=g.m_Vertices.size/sizeof(SVOVertex);
        if (!n || n>65535 || g.m_TrianglesCnt>Interior::Cache::maxFaces) return;
        for (size_t i=0;i<n;++i) {
            auto v=g.m_Vertices.verts[i].v;
            if (!std::isfinite(v.x+v.y+v.z)) return;
            points.push_back({v.x,v.y,v.z});
        }
        if (!mesh_ranges(g,[&](const SVOUnion &u,const WORD *idx) {
            if (faces.size()+u.m_TriCnt>Interior::Cache::maxFaces) return false;
            for (int i=0;i<u.m_TriCnt;++i,idx+=3) {
                Interior::Face f;
                for (int k=0;k<3;++k) {
                    size_t v=u.m_Base+idx[k];
                    if (v>=n) return false;
                    f[k]=WORD(v);
                }
                faces.push_back(f);
            }
            return true;
        })) { faces.clear(); return; }
        key=Interior::hash(&n,sizeof(n));
        key=Interior::hash(points.data(),n*sizeof(points[0]),key);
        key=Interior::hash(faces.data(),faces.size()*sizeof(faces[0]),key);
        kernel.build(points,faces);
        std::map<Interior::Point,WORD> unique;
        for (auto v:points) {
            bounds.add(v);
            canonical.push_back(unique.try_emplace(v,WORD(canonical.size())).first->second);
        }
    }
};
// Burnable scenery is eligible only in its original state (see classify).
// Do not promote alpha-tested foliage into a solid for the turret probes.
std::unordered_map<IDirect3DTexture9 *,bool> opaque_textures;
bool opaque_texture(const SSkin *skin) {
    auto *material=static_cast<const SMatrixSkin *>(skin);
    if (!material || !material->m_Tex) return false;
    if (!(material->m_Tex->Flags() & TF_ALPHATEST)) return true;
    auto *tex=material->m_Tex->Tex();
    if (!tex) return false;
    auto [it,added]=opaque_textures.try_emplace(tex,false);
    if (!added) return it->second;
    for (UINT level=0;level<tex->GetLevelCount();++level) {
        D3DSURFACE_DESC d{};
        D3DLOCKED_RECT lock{};
        if (FAILED(tex->GetLevelDesc(level,&d)) || d.Format!=D3DFMT_DXT1 ||
            FAILED(tex->LockRect(level,&lock,nullptr,D3DLOCK_READONLY))) return false;
        bool opaque=true;
        for (UINT y=0;opaque && y<(d.Height+3)/4;++y) {
            auto *row=static_cast<const unsigned char *>(lock.pBits)+y*lock.Pitch;
            for (UINT x=0;x<(d.Width+3)/4;++x)
                if (!Interior::opaque_block(row+x*8)) { opaque=false; break; }
        }
        tex->UnlockRect(level);
        if (!opaque) return false;
    }
    return it->second=true;
}

struct Placement {
    const LocalMesh *mesh=nullptr;
    bool usable=false;
    const Interior::Bounds *bounds=nullptr;
    D3DXMATRIX inverse;
    uint64_t key=0;
};
Interior::Tree spatial;
Interior::Cache interior_cache;
std::unordered_map<const CVectorObject *,LocalMesh> local_meshes;
std::unordered_map<CMatrixMapObject *,Interior::Mask> masks, pair_masks;

Interior::Bounds sphere_box(CMatrixMapStatic *o,float r) {
    auto c=o->GetGeoCenter();
    return {{c.x-r,c.y-r,c.z-r},{c.x+r,c.y+r,c.z+r}};
}

Interior::Mask interior_faces(const LocalMesh &subject,const LocalMesh &solid,
                              const D3DXMATRIX &m,double margin) {
    static std::vector<unsigned char> in;
    static std::vector<Interior::Point> points;
    auto &wall=solid.kernel;
    points.clear();
    in.clear();
    for (auto v:subject.points) {
        auto first=subject.canonical[points.size()];
        if (first<points.size()) {
            points.push_back(points[first]);
            in.push_back(in[first]);
            continue;
        }
        Interior::Point q;
        for (int k=0;k<3;++k) q[k]=v[0]*m(0,k)+v[1]*m(1,k)+v[2]*m(2,k)+m(3,k);
        points.push_back(q);
        auto &b=solid.bounds;
        in.push_back(q[0]>b.lo[0] && q[0]<b.hi[0] && q[1]>b.lo[1] && q[1]<b.hi[1] &&
                     q[2]>b.lo[2] && q[2]<b.hi[2] && wall.inside(q));
    }
    Interior::Mask mask;
    for (size_t i=0;i<subject.faces.size();++i) {
        auto f=subject.faces[i];
        if (!in[f[0]] || !in[f[1]] || !in[f[2]]) continue;
        Interior::Triangle t{points[f[0]],points[f[1]],points[f[2]]};
        if (std::ranges::all_of(wall.surface,[&](auto &s){return t.separated(s,margin);})) mask.push_back(WORD(i));
    }
    return mask;
}

// Require a continuous patch of ordinary dry land over the entire face.
// The ray towards the eye must rise above the highest corner before it can
// leave that patch. Rebuild on every map load, including edited terrain.
struct Buried {
    WORD face;
    double ceiling, rise;
};
struct GroundInfo {
    Interior::Bounds bounds;
    std::vector<Buried> faces;
};
std::unordered_map<uint64_t,GroundInfo> ground_masks;
GroundInfo buried_faces(const LocalMesh &mesh,const D3DXMATRIX &m) {
    GroundInfo result;
    std::vector<Interior::Point> world;
    for (auto v:mesh.points) {
        Interior::Point q;
        for (int k=0;k<3;++k) q[k]=v[0]*m(0,k)+v[1]*m(1,k)+v[2]*m(2,k)+m(3,k);
        world.push_back(q);
        result.bounds.add(q);
    }
    for (size_t i=0;i<mesh.faces.size();++i) {
        Interior::Bounds box;
        for (auto v:mesh.faces[i]) box.add(world[v]);
        if (!(box.lo[0]>GLOBAL_SCALE && box.lo[1]>GLOBAL_SCALE &&
              box.hi[0]<(g_MatrixMap->m_Size.x-1)*GLOBAL_SCALE &&
              box.hi[1]<(g_MatrixMap->m_Size.y-1)*GLOBAL_SCALE)) continue;
        int x0=int(box.lo[0]/GLOBAL_SCALE)-1,y0=int(box.lo[1]/GLOBAL_SCALE)-1;
        int x1=int(box.hi[0]/GLOBAL_SCALE)+1,y1=int(box.hi[1]/GLOBAL_SCALE)+1;
        if (x1-x0>6 || y1-y0>6) continue;
        bool covered=true;
        double high=box.hi[2];
        for (int y=y0;covered && y<=y1;++y) for (int x=x0;x<=x1;++x) {
            auto *unit=g_MatrixMap->UnitGetTest(x,y);
            if (!unit || !unit->IsLand() || unit->IsWater() || unit->IsBridge() || unit->IsInshore()) {
                covered=false;
                break;
            }
            for (int k=0;k<4;++k) {
                double z=g_MatrixMap->PointGet(x+(k&1),y+(k>>1))->z;
                if (!(z>box.hi[2]+.1)) { covered=false; break; }
                high=std::max(high,z);
            }
            if (!covered) break;
        }
        if (covered) result.faces.push_back({WORD(i),high+.1,high+.1-box.lo[2]});
    }
    return result;
}

struct StaticPose {
    size_t index;
    CMatrixMapObject *prop;
    const CVectorObject *vo;
    const SSkin *skin;
    D3DXMATRIX transform;
    D3DXVECTOR3 center;
    float radius,scale;
    bool inside;
    const GroundInfo *ground=nullptr;
    uint64_t seen=0;
};
struct PreparedView {
    bool ready=false;
    D3DXMATRIX view,projection;
    // Tree leaves and pending pair jobs use stable slots. Only index follows draw order.
    std::vector<StaticPose> poses;
    std::unordered_map<CMatrixMapObject *,size_t> slots;
    unsigned pairs=0,solids=0;
    uint64_t frame=0;
    size_t count=0;
    bool rebuild=false;
    // Keep only small neighbourhoods. Dense clusters fall back to the tree.
    struct Neighbours {
        Interior::Bounds bounds;
        std::vector<size_t> ids;
        bool dense=false;
    };
    std::vector<Neighbours> neighbours;
    template<class F> void nearby(size_t id,const Interior::Bounds &bounds,F visit) {
        auto &entry=neighbours[id];
        if (entry.bounds.lo!=bounds.lo || entry.bounds.hi!=bounds.hi) {
            entry.bounds=bounds;
            entry.ids.clear();
            entry.dense=false;
            spatial.query(bounds,[&](size_t j) {
                if (entry.ids.size()<64) entry.ids.push_back(j);
                else entry.dense=true;
                visit(j);
            });
        } else if (entry.dense) spatial.query(bounds,visit);
        else for (auto j:entry.ids) visit(j);
    }
    // Register the map once. A leaf may be inactive, so its pointer must
    // never be dereferenced until matched against this frame's visual list.
    size_t add(CMatrixMapObject *o, const SSkin *skin) {
        size_t id=poses.size();
        slots.emplace(o,id);
        poses.push_back({0,o,o->m_Graph->VO(),skin,o->GetMatrix(),o->GetGeoCenter(),
                         o->GetRadius(),o->m_Scale,false});
        spatial.leaves.push_back({sphere_box(o,o->GetRadius()),id});
        rebuild=true;
        return id;
    }
    void build() {
        if (!rebuild) return;
        neighbours.clear();
        neighbours.resize(poses.size());
        spatial.nodes.clear();
        if (!spatial.leaves.empty()) spatial.build(0,spatial.leaves.size());
        rebuild=false;
    }
};
PreparedView prepared_view;

// Only retire files written by this renderer. Never touch other game caches.
void save_interior() {
    namespace fs=std::filesystem;
    if (!interior_cache.dirty) return;
    interior_cache.save();
    std::error_code ec;
    std::vector<std::pair<fs::file_time_type,fs::path>> files;
    auto directory=interior_cache.path.parent_path();
    for (fs::directory_iterator it(directory,ec),end; !ec && it!=end; it.increment(ec)) {
        const auto &path=it->path();
        auto name=path.stem().wstring();
        if (path.extension()!=L".bin" || name.empty() || name.find_first_not_of(L"0123456789")!=std::wstring::npos ||
            it->is_symlink(ec) || !it->is_regular_file(ec)) continue;
        std::ifstream in(path,std::ios::binary);
        unsigned version=0;
        if (!in.read(reinterpret_cast<char*>(&version),sizeof(version)) || (version>>8)!=(Interior::Cache::version>>8)) continue;
        auto when=it->last_write_time(ec);
        if (!ec) files.emplace_back(when,path);
    }
    if (files.size()<=64) return;
    std::sort(files.begin(),files.end());
    for (size_t i=0;i<files.size()-64;++i) fs::remove(files[i].second,ec);
}

struct PairJob {
    size_t i,j;
    uint64_t key;
};
std::vector<PairJob> pending;
std::vector<Placement> placed;

void finish_pairs() {
    using namespace Interior;
    auto &cache=interior_cache;
    auto &stats=RenderStats::frame;
    using Clock=std::chrono::steady_clock;
    const auto deadline=Clock::now()+std::chrono::microseconds(1200);
    while (!pending.empty() && cache.size()<Cache::limit && cache.bytes<8*1024*1024) {
        auto [i,j,key]=pending.back();
        pending.pop_back();
        auto *o=prepared_view.poses[i].prop;
        auto *wall=prepared_view.poses[j].prop;
        auto &b=placed[j];
        auto [it,added]=cache.pairs.try_emplace(key);
        if (added) {
            it->second=interior_faces(*placed[i].mesh,*b.mesh,o->GetMatrix()*b.inverse,.05/wall->m_Scale);
            cache.bytes+=20+2*it->second.size();
            cache.dirty=true;
        }
        auto &m=it->second;
        if (!m.empty() && m.back()<placed[i].mesh->faces.size()) {
            auto &dest=pair_masks[o];
            dest.insert(dest.end(),m.begin(),m.end());
            std::sort(dest.begin(),dest.end());
            dest.erase(std::unique(dest.begin(),dest.end()),dest.end());
        }
        if (Clock::now()>=deadline) break;
    }
    stats.cached=stats.pairs-unsigned(pending.size());
}

// Pair masks are independent of the eye. Always re-evaluate the terrain ray on movement.
void apply_ground_masks() {
    const auto &camera=g_MatrixMap->m_Camera;
    const auto &proj=camera.GetProjMatrix();
    for (const auto &pose:prepared_view.poses) {
        if (pose.seen!=prepared_view.frame || !pose.inside || !pose.ground || pose.ground->faces.empty()) continue;
        auto *o=pose.prop;
        const auto &at=visual[pose.index].view;
        auto delta=camera.GetFrustumCenter()-o->GetGeoCenter();
        double dz=delta.z-o->GetRadius();
        double reach=std::hypot(delta.x,delta.y)+o->GetRadius();
        if (dz>0 && at.z-o->GetRadius()>-proj._43/proj._33+2*GLOBAL_SCALE)
            for (auto f:pose.ground->faces)
                if (camera.GetFrustumCenter().z>f.ceiling && f.rise*reach<dz*(GLOBAL_SCALE-.1) && f.rise<GLOBAL_SCALE)
                    masks[o].push_back(f.face);
    }
    for (auto &[o,m]:masks) {
        std::sort(m.begin(),m.end());
        m.erase(std::unique(m.begin(),m.end()),m.end());
    }
}

void prepare_interior(bool trim,const std::vector<PCMatrixMapStatic> &objects) {
    using namespace Interior;
    auto &stats=RenderStats::frame;
    auto &saved=prepared_view;
    const auto &camera=g_MatrixMap->m_Camera;
    const auto &proj=camera.GetProjMatrix();
    const bool valid=trim && !camera.FirstPerson() && proj._34==1 && proj._33>1;
    if (!trim && std::ranges::none_of(objects, [](auto *o){return o->IsLiveActiveCannon();})) return;
    auto inside=[&](const DrawItem &item) {
        const float z=item.view.z, r=item.prop->GetRadius();
        return valid && z-r>-proj._43/proj._33 && z+r<-proj._43/(proj._33-1);
    };
    ++saved.frame;
    bool reuse=valid && saved.ready;
    size_t count=0;
    for (size_t i=0;i<visual.size();++i) {
        auto &item=visual[i];
        if (!item.occluder && !(trim && item.skin)) continue;
        auto *o=item.prop;
        if (!(o->GetRadius()>0)) continue;
        auto it=saved.slots.find(o);
        size_t id=it==saved.slots.end() ? saved.add(o,item.skin) : it->second;
        auto &p=saved.poses[id];
        bool active=inside(item) && item.skin && o->m_Scale>0;
        if (p.seen+1!=saved.frame || p.inside!=active) reuse=false;
        if (p.vo!=o->m_Graph->VO() || p.skin!=item.skin || p.transform!=o->GetMatrix() ||
            p.center!=o->GetGeoCenter() || p.radius!=o->GetRadius() || p.scale!=o->m_Scale) {
            if (p.center!=o->GetGeoCenter() || p.radius!=o->GetRadius()) {
                for (auto &leaf:spatial.leaves)
                    if (leaf.index==id) { leaf.box=sphere_box(o,o->GetRadius()); break; }
                saved.rebuild=true;
            }
            p={i,o,o->m_Graph->VO(),item.skin,o->GetMatrix(),o->GetGeoCenter(),o->GetRadius(),o->m_Scale,active};
            if (id<placed.size()) placed[id]={};
            reuse=false;
        }
        p.index=i;
        p.seen=saved.frame;
        p.inside=active;
        ++count;
    }
    saved.build();
    if (reuse && count==saved.count) {
        stats.pairs=saved.pairs;
        stats.solids=saved.solids;
        stats.loaded=interior_cache.loaded;
        if (pending.empty() && saved.view==camera.GetViewMatrix() && saved.projection==proj) {
            stats.cached=stats.pairs;
            return;
        }
        finish_pairs();
        masks=pair_masks;
        apply_ground_masks();
        saved.view=camera.GetViewMatrix();
        saved.projection=proj;
        return;
    }
    saved.ready=false;
    saved.count=count;
    pending.clear();
    pair_masks.clear();
    masks.clear();
    if (!count || !valid) return;
    auto &cache=interior_cache;
    if (cache.path.empty()) {
        const auto &name=g_MatrixMap->MapName();
        cache.open(std::filesystem::path("Cache/Geometry")/
                   (std::to_string(Interior::hash(name.data(),name.size()*sizeof(wchar_t)))+".bin"));
    }
    using Clock=std::chrono::steady_clock;
    bool complete=true,started=false;
    auto deadline=Clock::now()+std::chrono::microseconds(1200);
    placed.resize(saved.poses.size());
    for (const auto &leaf:spatial.leaves) {
        auto &pose=saved.poses[leaf.index];
        if (pose.seen!=saved.frame || !pose.inside) continue;
        auto &item=visual[pose.index];
        auto *o=pose.prop;
        auto &slot=placed[leaf.index];
        if (pose.ground) {
            if (slot.usable) ++stats.solids;
            continue;
        }
        auto *vo=o->m_Graph->VO();
        auto it=local_meshes.find(vo);
        if (it==local_meshes.end()) {
            if (started && Clock::now()>=deadline) { complete=false; continue; }
            started=true;
            it=local_meshes.try_emplace(vo).first;
            it->second.init(vo->RenderGeometry());
        }
        auto &mesh=it->second;
        if (mesh.faces.empty()) continue;
        slot.mesh=&mesh;
        slot.key=Interior::hash(&o->GetMatrix(),sizeof(D3DXMATRIX),mesh.key);
        auto ground=ground_masks.find(slot.key);
        if (ground==ground_masks.end() && ground_masks.size()<Cache::limit && (!started || Clock::now()<deadline)) {
            started=true;
            ground=ground_masks.emplace(slot.key,buried_faces(mesh,o->GetMatrix())).first;
        }
        if (ground==ground_masks.end() && ground_masks.size()<Cache::limit) complete=false;
        if (ground!=ground_masks.end()) slot.bounds=&ground->second.bounds;
        if (ground!=ground_masks.end()) pose.ground=&ground->second;
        if (!mesh.kernel.valid() || !opaque_texture(item.skin) || !D3DXMatrixInverse(&slot.inverse,nullptr,&o->GetMatrix())) continue;
        slot.usable=true;
        ++stats.solids;
    }
    // Each leaf owns one neighbour list. Collect hits in independent chunks,
    // then merge in tree order before scheduling any missing geometry work.
    struct Hits {
        unsigned pairs=0;
        std::vector<PairJob> missing;
        std::vector<std::pair<CMatrixMapObject *,const Mask *>> masks;
    };
    // Bound the number of scratch queues even on densely populated custom maps.
    static std::array<Hits,16> chunks;
    const size_t total=spatial.leaves.size();
    const size_t grain=std::max<size_t>(128,(total+chunks.size()-1)/chunks.size());
    const size_t used=(total+grain-1)/grain;
    const auto &known=cache.pairs;
    auto collect=[&](size_t n,Hits &hits) {
        const auto &leaf=spatial.leaves[n];
        size_t i=leaf.index;
        const auto &a=placed[i];
        if (!a.mesh || saved.poses[i].seen!=saved.frame || !saved.poses[i].inside) return;
        auto *o=prepared_view.poses[i].prop;
        saved.nearby(i,a.bounds ? *a.bounds : leaf.box,[&](size_t j) {
            if (saved.poses[j].seen!=saved.frame || !saved.poses[j].inside) return;
            const auto &b=placed[j];
            if (i==j || !b.usable || (a.bounds && b.bounds && !a.bounds->overlaps(*b.bounds))) return;
            auto *wall=prepared_view.poses[j].prop;
            auto d=o->GetGeoCenter()-wall->GetGeoCenter();
            float r=o->GetRadius()+wall->GetRadius();
            if (D3DXVec3LengthSq(&d)>=r*r) return;
            ++hits.pairs;
            auto key=Interior::hash(&b.key,sizeof(b.key),a.key);
            auto it=known.find(key);
            if (it==known.end()) {
                if (cache.knownEmpty(key)) return;
                if (hits.missing.size()<Cache::limit) hits.missing.push_back({i,j,key});
                return;
            }
            const auto &m=it->second;
            if (!m.empty() && m.back()<a.mesh->faces.size()) hits.masks.emplace_back(o,&m);
        });
    };
    scene_ranges(used,1,[&](size_t first,size_t end) {
        for (size_t k=first;k<end;++k) {
            auto &hits=chunks[k];
            hits.pairs=0;
            hits.missing.clear();
            hits.masks.clear();
            const auto stop=std::min((k+1)*grain,total);
            for (size_t n=k*grain;n<stop;++n) collect(n,hits);
        }
    });
    for (size_t k=0;k<used;++k) {
        const auto &hits=chunks[k];
        stats.pairs+=hits.pairs;
        const size_t take=std::min(hits.missing.size(),Cache::limit-pending.size());
        pending.insert(pending.end(),hits.missing.begin(),hits.missing.begin()+take);
        for (auto [o,m]:hits.masks) {
            auto &dest=pair_masks[o];
            dest.insert(dest.end(),m->begin(),m->end());
        }
    }
    finish_pairs();
    masks=pair_masks;
    apply_ground_masks();
    stats.loaded=cache.loaded;
    if (complete) {
        saved.view=camera.GetViewMatrix();
        saved.projection=proj;
        saved.pairs=stats.pairs;
        saved.solids=stats.solids;
        saved.ready=true;
    }
}
