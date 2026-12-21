// MatrixGame - licensed under GPLv2 or any later version.
// Included in MapDraw's private namespace. Sources must stay at stable addresses in the shared IB.
struct ModelLod {
    ModelLod() { for (auto &buffer : buffers) buffer.inds = nullptr; }
    AutoLod::Levels levels;
    std::array<SBigIBSource, 4> buffers{};
};
std::map<const CVectorObject *, ModelLod> lod_models;
std::unordered_map<const CMatrixMapObject *, unsigned> previous_lod;

void clear_lods() {
    for (auto &[model, data] : lod_models)
        for (auto &buffer : data.buffers)
            if (buffer.inds) CVectorObject::unregister_lod(buffer);
    lod_models.clear();
    previous_lod.clear();
}

SBigIBSource *select_mesh_lod(const CVectorObject *model, int detail, float diameter, float pixels,
                             unsigned &last, std::chrono::steady_clock::time_point deadline) {
    const auto &g=model->RenderGeometry();
    const size_t n=g.m_Vertices.size/sizeof(SVOVertex);
    auto it = lod_models.find(model);
    if (it == lod_models.end()) {
        if (std::chrono::steady_clock::now() >= deadline) return nullptr;
        it = lod_models.try_emplace(model).first;
        std::vector<unsigned> src;
        if (!mesh_ranges(g, [&](const SVOUnion &u, const WORD *idx) {
            if (u.m_Surface != 0 || src.size()+3*u.m_TriCnt > 3u*g.m_TrianglesCnt) return false;
            for (int j = 0; j < u.m_TriCnt*3; ++j) {
                const size_t v = size_t(u.m_Base) + idx[j];
                if (v >= n) return false;
                src.push_back(v);
            }
            return true;
        }) || src.size() != 3u*g.m_TrianglesCnt) return nullptr;
        it->second.levels = AutoLod::cached(g.m_Vertices.verts, n, src);
    }
    auto &data = it->second;
    last = AutoLod::select(data.levels, detail, diameter, pixels, last);
    if (!last) return nullptr;
    auto &buffer = data.buffers[last-1];
    auto &indices = data.levels[last-1].indices;
    if (!buffer.inds) {
        buffer.inds = indices.data();
        buffer.size = indices.size()*sizeof(WORD);
        CVectorObject::register_lod(buffer);
    }
    return &buffer;
}

void prepare_lods(int detail) {
    const auto &camera = g_MatrixMap->m_Camera;
    const auto &projection = camera.GetProjMatrix();
    if (!detail || projection._34 != 1 || projection._44 != 0) {
        previous_lod.clear();
        return;
    }
    // Amortize first visits, including cache reads. Never stall waiting for the whole map.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(750);
    for (auto &item : visual) {
        auto *p = item.prop;
        if (!p || !item.occluder || !item.skin || !(p->m_Scale > 0)) continue;
        auto *model = p->m_Graph->VO();
        const auto &g = model->RenderGeometry();
        const size_t n = g.m_Vertices.size / sizeof(SVOVertex);
        if (!n || n > 16384 || g.m_TrianglesCnt < 24 || g.m_TrianglesCnt > 8192) continue;
        const auto &at=item.view;
        float r = p->GetRadius();
        if (!(r > 0 && at.z > r)) { previous_lod.erase(p); continue; }
        float pixels = item.pixels;
        float diameter = pixels * 2 * r;
        if (diameter > 225 * AutoLod::quality[detail]) { previous_lod.erase(p); continue; }
        auto &last=previous_lod[p];
        item.lod=select_mesh_lod(model,detail,diameter,pixels*p->m_Scale,last,deadline);
        item.level=last;
    }
}

void draw_model(CMatrixMapStatic *object, SBigIBSource *indices) {
    if (!indices) { object->Draw(); return; }
    CVectorObject::lod_model = static_cast<CMatrixMapObject *>(object)->m_Graph->VO();
    CVectorObject::lod_indices = indices;
    object->Draw();
    CVectorObject::lod_model = nullptr;
    CVectorObject::lod_indices = nullptr;
}
