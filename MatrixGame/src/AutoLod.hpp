// MatrixGame - licensed under GPLv2 or any later version.
#pragma once
#include "Interior.hpp"
#include "../third_party/meshoptimizer/meshoptimizer.h"

namespace AutoLod {
inline constexpr float quality[] = {0, 1, 1.55f, 2.25f};
// Group adjacent props at two spatial scales. Delay splitting on approach.
inline int cluster_level(int detail, float diameter, int previous) {
    if (detail < 1 || detail > 3 || !(diameter > 0)) return 0;
    float size = diameter / quality[detail];
    if (size < (previous == 2 ? 110.f : 90.f)) return 2;
    return size < (previous ? 225.f : 185.f) ? 1 : 0;
}

// Plane distance is 1-Lipschitz in the eye position. Only drop faces that
// remain back-facing throughout the entire reuse sphere.
inline bool backface(float signedDot, float normalSquared, float radius) {
    return signedDot > 0 && normalSquared > 0 &&
           signedDot * signedDot > radius * radius * normalSquared;
}

struct Level {
    std::vector<unsigned short> indices;
    float error = 0;
};
using Levels = std::array<Level, 4>;
#include "SurfaceLod.inl"

// Use the nearest part of the bounding sphere. Keep a dead band when zooming back in.
inline unsigned select(const Levels &levels, int detail, float diameter, float pixelsPerUnit, unsigned previous) {
    if (detail < 1 || detail > 3 || !(diameter > 0 && pixelsPerUnit > 0)) return 0;
    constexpr float limits[] = {200, 110, 56, 28};
    unsigned result = 0;
    for (unsigned i = 0; i < levels.size(); ++i) {
        const auto &level = levels[i];
        const float factor = quality[detail] * (previous > i ? 1.12f : .91f);
        if (!level.indices.empty() && diameter < limits[i] * factor &&
            level.error * pixelsPerUnit < .6f * factor) result = i + 1;
    }
    return result;
}

template<class Vertex>
Levels generate(const Vertex *vertices, size_t count, const std::vector<unsigned> &src) {
    if (!count || count > 65535 || src.empty() || src.size() % 3) return {};
    std::vector<unsigned char> locks(count), orientation(count);
    std::map<std::array<float, 3>, unsigned> positions;
    for (unsigned i = 0; i < count; ++i) {
        const auto &v = vertices[i];
        if (!std::isfinite(v.v.x + v.v.y + v.v.z + v.n.x + v.n.y + v.n.z + v.tu + v.tv)) return {};
        // Lock every copy at a UV split or hard normal, even on a closed mesh.
        auto [it, unique] = positions.try_emplace({v.v.x, v.v.y, v.v.z}, i);
        if (!unique) {
            const auto &a = vertices[it->second];
            float dot = a.n.x*v.n.x + a.n.y*v.n.y + a.n.z*v.n.z;
            if (a.tu != v.tu || a.tv != v.tv || dot < .95f)
                locks[i] = locks[it->second] = meshopt_SimplifyVertex_Lock;
        }
    }
    auto winding = [&](const unsigned *t) {
        const auto &a = vertices[t[0]], &b = vertices[t[1]], &c = vertices[t[2]];
        const float area = (b.tu-a.tu)*(c.tv-a.tv) - (b.tv-a.tv)*(c.tu-a.tu);
        return area > 0 ? 1 : area < 0 ? 2 : 4;
    };
    for (size_t i = 0; i < src.size(); i += 3) {
        for (int k = 0; k < 3; ++k) if (src[i+k] >= count) return {};
        int sign = winding(&src[i]);
        for (int k = 0; k < 3; ++k) orientation[src[i+k]] |= sign;
    }
    for (size_t i = 0; i < count; ++i)
        if (orientation[i] != 1 && orientation[i] != 2) locks[i] = meshopt_SimplifyVertex_Lock;

    // Index-only simplification. No new positions, normals or UVs. Penalize distortion
    // inside islands as well as silhouette changes; never force the target ratio.
    constexpr float weights[] = {.10f, .10f, .10f, 1.f, 1.f};
    constexpr float ratios[] = {.75f, .50f, .25f, .10f};
    constexpr float errors[] = {.003f, .006f, .012f, .024f};
    const float scale = meshopt_simplifyScale(&vertices->v.x, count, sizeof(Vertex));
    if (!(scale > 0 && std::isfinite(scale))) return {};
    Levels result;
    std::vector<unsigned> dst(src.size());
    size_t last = src.size();
    for (unsigned i = 0; i < result.size(); ++i) {
        float error = 0;
        size_t n = meshopt_simplifyWithAttributes(dst.data(), src.data(), src.size(), &vertices->v.x,
            count, sizeof(Vertex), &vertices->n.x, sizeof(Vertex), weights, 5, locks.data(),
            3 * size_t(src.size()/3 * ratios[i]), errors[i], meshopt_SimplifyLockBorder | meshopt_SimplifyPermissive, &error);
        if (n < 12 || n >= last * .93f || !std::isfinite(error)) continue;
        bool valid = true;
        for (size_t j = 0; j < n && valid; j += 3) {
            const int sign = winding(&dst[j]);
            for (int k = 0; k < 3; ++k)
                if (!(orientation[dst[j+k]] & sign)) valid = false;
        }
        // A collapse next to a split must not discard one of the original UV copies.
        std::vector<bool> used(count);
        for (size_t j = 0; j < n; ++j) used[dst[j]] = true;
        for (size_t j = 0; j < count; ++j)
            if (orientation[j] && locks[j] && !used[j]) valid = false;
        if (!valid) continue;
        result[i].indices.assign(dst.begin(), dst.begin()+n);
        result[i].error = error * scale;
        last = n;
    }
    // Each patch replaces complete original faces. Disjoint patches share at
    // most boundary edges, so their errors do not accumulate across levels.
    const auto patches = Surface::reconstruct(vertices,count,src,positions,scale);
    std::vector<bool> taken(src.size()/3);
    std::vector<unsigned short> replacements;
    size_t cursor=0, remaining=src.size();
    float drift=0;
    last=src.size();
    for (unsigned i=0; i<result.size(); ++i) {
        const double tolerance=scale*errors[i];
        while (cursor<patches.size() && patches[cursor].error2<=tolerance*tolerance &&
               remaining>src.size()*ratios[i] && remaining>=18) {
            const auto &p=patches[cursor++];
            if (std::any_of(p.faces.begin(),p.faces.end(),[&](unsigned f){return taken[f];})) continue;
            for (auto f:p.faces) taken[f]=true;
            replacements.insert(replacements.end(),p.indices.begin(),p.indices.end());
            remaining-=6;
            drift=float(std::sqrt(p.error2));
        }
        auto &level=result[i];
        if (remaining<last*.99 && (level.indices.empty() || remaining<level.indices.size())) {
            level.indices=replacements;
            level.indices.reserve(remaining);
            for (size_t j=0; j<taken.size(); ++j)
                if (!taken[j]) level.indices.insert(level.indices.end(),src.begin()+3*j,src.begin()+3*j+3);
            level.error=drift;
        }
        if (level.indices.size()>=last) level={};
        if (!level.indices.empty()) last=level.indices.size();
    }
    return result;
}

// Cache is local to the renderer. The key covers positions, UVs, normals, topology and algorithm version.
template<class Vertex>
Levels cached(const Vertex *vertices, size_t count, const std::vector<unsigned> &src) {
    auto key = Interior::hash(vertices, count*sizeof(Vertex), 0x4c4f4403ull);
    key = Interior::hash(src.data(), src.size()*sizeof(unsigned), key);
    auto path = std::filesystem::path("Cache/Geometry/LOD") / (std::to_string(key)+".bin");
    Levels levels;
    std::ifstream in(path, std::ios::binary);
    auto read = [&] {
        for (auto &level : levels) {
            unsigned n;
            uint64_t sum;
            if (!in.read(reinterpret_cast<char*>(&n), sizeof(n)) || n >= src.size() || n%3 ||
                !in.read(reinterpret_cast<char*>(&level.error), sizeof(float)) ||
                !(level.error >= 0 && std::isfinite(level.error)) ||
                !in.read(reinterpret_cast<char*>(&sum), sizeof(sum))) return false;
            level.indices.resize(n);
            if (n && !in.read(reinterpret_cast<char*>(level.indices.data()), n*2)) return false;
            if (sum != Interior::hash(level.indices.data(), n*2, Interior::hash(&level.error, sizeof(float), key)) ||
                std::any_of(level.indices.begin(), level.indices.end(), [count](unsigned v){ return v >= count; })) return false;
        }
        return true;
    };
    if (in && read()) return levels;
    in.close();
    levels = generate(vertices, count, src);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary);
    for (const auto &level : levels) {
        unsigned n = level.indices.size();
        auto sum = Interior::hash(level.indices.data(), n*2, Interior::hash(&level.error, sizeof(float), key));
        out.write(reinterpret_cast<const char*>(&n), sizeof(n));
        out.write(reinterpret_cast<const char*>(&level.error), sizeof(float));
        out.write(reinterpret_cast<const char*>(&sum), sizeof(sum));
        if (n) out.write(reinterpret_cast<const char*>(level.indices.data()), n*2);
    }
    return levels;
}
}
