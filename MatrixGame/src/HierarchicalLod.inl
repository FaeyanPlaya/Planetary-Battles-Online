// MatrixGame - licensed under GPLv2 or any later version.
// Included inside MapDraw.inl. Parent proxies only replace the opaque and cutout color pass.
struct ClusterMember {
    CMatrixMapObject *prop;
    CVectorObject *model;
    SBigIBSource *lod;
    D3DXMATRIX world;
    bool normalize;
    bool operator==(const ClusterMember &) const = default;
};

struct Cluster {
    GeometryBatch mesh;
    std::vector<size_t> children;
    std::vector<ClusterMember> members;
    D3DXVECTOR3 origin{0,0,0};
    float reuse = 0, winding = 0;
    unsigned skipped = 0, simplified = 0;
    bool submitted = false;

    bool prepare(const D3DXVECTOR3 &eye, float sign, bool batching) {
        static std::vector<ClusterMember> next;
        static std::vector<std::pair<size_t, WORD>> skip;
        next.clear();
        skip.clear();
        float distance = std::numeric_limits<float>::max();
        // The visibility list is depth sorted and changes even on small rotations.
        std::sort(children.begin(), children.end(), [](size_t a, size_t b) {
            return std::less<>{}(visual[a].prop, visual[b].prop);
        });
        for (auto i : children) {
            auto &item = visual[i];
            auto *p = item.prop;
            const auto delta = p->GetGeoCenter() - eye;
            distance = std::min(distance, D3DXVec3Length(&delta) - p->GetRadius());
            if (!item.lod) {
                auto it = masks.find(p);
                if (it != masks.end()) for (auto face : it->second) skip.emplace_back(next.size(), face);
            }
            next.push_back({p, p->m_Graph->VO(), item.lod, p->GetMatrix(),
                            p->m_Scale > 1.2f || p->m_Scale < .7f});
        }
        // Match GeometryBatch for pre-existing batches. Other props use
        // fixed-function inverse-transpose normals, normalized only at large scales.
        if (batching) {
            std::map<std::pair<CVectorObject *, SBigIBSource *>, unsigned> counts;
            for (auto &child : next) ++counts[{child.model, child.lod}];
            for (auto &child : next)
                if (counts.at({child.model, child.lod}) >= 3) child.normalize = true;
        }
        if (!(distance > 0)) return false;
        auto movement = eye - origin;
        if (winding == sign && D3DXVec3LengthSq(&movement) <= reuse*reuse &&
            members == next && mesh.removed == skip) return true;

        winding = 0; // A partial rebuild is never reusable.
        reuse = std::max(0.f, distance * .12f);
        origin = eye;
        skipped = simplified = 0;
        mesh.dirty = true;
        mesh.indices.clear();
        mesh.vertices.clear();
        size_t mask = 0;
        for (size_t j = 0; j < next.size(); ++j) {
            auto &child = next[j];
            const auto &geo = child.model->RenderGeometry();
            const auto n = geo.m_Vertices.size / sizeof(SVOVertex);
            if (!n || n > 65535) return false;
            static std::vector<WORD> remap;
            remap.assign(n, 65535);
            unsigned face = 0;
            auto append = [&](size_t base, const WORD *idx, size_t count) {
                if (count % 3 || face + count/3 > size_t(geo.m_TrianglesCnt)) return false;
                for (size_t k = 0; k < count; k += 3, ++face) {
                    if (mask < skip.size() && skip[mask].first == j && skip[mask].second == face) {
                        ++mask;
                        continue;
                    }
                    WORD ids[3];
                    for (int l = 0; l < 3; ++l) {
                        size_t v = base + idx[k+l];
                        if (v >= n) return false;
                        if (remap[v] == 65535) {
                            if (mesh.vertices.size() >= 65535) return false;
                            remap[v] = WORD(mesh.vertices.size());
                            const auto &src = geo.m_Vertices.verts[v];
                            auto &dst = mesh.vertices.emplace_back(src);
                            D3DXVec3TransformCoord(&dst.v, &src.v, &child.world);
                            D3DXVec3TransformNormal(&dst.n, &src.n, &child.world);
                            const float scale = child.prop->m_Scale;
                            if (scale != 1) {
                                if (child.normalize) D3DXVec3Normalize(&dst.n, &dst.n);
                                else dst.n *= 1.f / (scale * scale);
                            }
                        }
                        ids[l] = remap[v];
                    }
                    const auto &a = mesh.vertices[ids[0]].v;
                    auto b = mesh.vertices[ids[1]].v - a, c = mesh.vertices[ids[2]].v - a;
                    auto ray = a - eye;
                    D3DXVECTOR3 normal;
                    D3DXVec3Cross(&normal, &b, &c);
                    if (AutoLod::backface(sign * D3DXVec3Dot(&normal, &ray),
                                          D3DXVec3LengthSq(&normal), reuse + 1.f)) {
                        ++skipped;
                        continue;
                    }
                    mesh.indices.insert(mesh.indices.end(), ids, ids+3);
                }
                return true;
            };
            if (child.lod) {
                if (!append(0, child.lod->inds, child.lod->size / sizeof(WORD))) return false;
                simplified += geo.m_TrianglesCnt - face;
            } else if (!mesh_ranges(geo, [&](const SVOUnion &u, const WORD *idx) {
                return u.m_Surface == 0 && append(u.m_Base, idx, 3*u.m_TriCnt);
            }) || face != unsigned(geo.m_TrianglesCnt)) return false;
        }
        if (mask != skip.size() || mesh.indices.size()/3 > g_D3DDCaps.MaxPrimitiveCount ||
            (!mesh.vertices.empty() && mesh.vertices.size()-1 > g_D3DDCaps.MaxVertexIndex)) return false;
        members.swap(next);
        mesh.removed.swap(skip);
        winding = sign;
        return true;
    }
};

using ClusterKey = std::tuple<const SSkin *, DWORD, DWORD, int, int, int>;
std::map<ClusterKey, Cluster> clusters;
std::unordered_map<CMatrixMapObject *, int> cluster_levels;
std::vector<Cluster *> parents;

void prepare_clusters(int detail, bool batching) {
    parents.assign(visual.size(), nullptr);
    const auto &camera = g_MatrixMap->m_Camera;
    const auto &view = camera.GetViewMatrix(), &proj = camera.GetProjMatrix();
    DWORD mode = 0;
    if (!detail || camera.FirstPerson() || proj._34 != 1 || proj._44 != 0 ||
        FAILED(g_D3DD->GetRenderState(D3DRS_CULLMODE, &mode)) || mode != D3DCULL_CCW) {
        clusters.clear();
        cluster_levels.clear();
        return;
    }
    const float sign = D3DXMatrixDeterminant(&view)*proj._11*proj._22 < 0 ? -1.f : 1.f;
    for (auto &[key, cluster] : clusters) cluster.children.clear();
    for (size_t i = 0; i < visual.size(); ++i) {
        auto &item = visual[i];
        auto *p = item.prop;
        if (!instanced.empty() && instanced[i]) continue;
        if (!p || item.hidden || !item.skin || !(p->m_Scale > 0)) continue;
        const auto &center = p->GetGeoCenter();
        auto &level = cluster_levels[p];
        level = AutoLod::cluster_level(detail, item.diameter, level);
        // Static batching already draws a whole material/model in one call.
        // Use a common root for compatible cells to avoid splitting those draws.
        if (batching) {
            clusters[{item.skin, std::bit_cast<DWORD>(p->m_TexBias), p->GetTerrainColor(),
                       0, 0, 0}].children.push_back(i);
            continue;
        }
        if (!level || !std::isfinite(center.x) || !std::isfinite(center.y)) continue;
        float width = level == 2 ? 1280.f : 640.f;
        clusters[{item.skin, std::bit_cast<DWORD>(p->m_TexBias), p->GetTerrainColor(),
                   level, int(std::floor(center.x/width)), int(std::floor(center.y/width))}].children.push_back(i);
    }
    std::erase_if(clusters, [](auto &entry) { return entry.second.children.size() < 4; });
    for (auto &[key, cluster] : clusters) {
        if (batching && std::ranges::none_of(cluster.children, [](size_t i) {
            return cluster_levels.at(visual[i].prop) > 0;
        })) continue;
        cluster.submitted = false;
        if (cluster.prepare(camera.GetFrustumCenter(), sign, batching))
            for (auto i : cluster.children) parents[i] = &cluster;
    }
}
