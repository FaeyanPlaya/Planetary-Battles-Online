// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace TerrainSmoothing {
// The compiler sometimes welds corners from adjacent atlas cells. Recover
// the one-texel inset from the triangle, without moving world positions.
inline int inset(int a, int b, int c, int side) {
    const int origin = (a + b + c) / (3 * side) * side;
    const auto corner = [&](int v) {
        return std::abs(v - origin) <= 1 || std::abs(v - origin - side) <= 1;
    };
    if (!corner(a) || !corner(b) || !corner(c) ||
        std::max({a,b,c}) - std::min({a,b,c}) < side - 2) return a;
    return a < origin + side / 2 ? origin + 1 : origin + side - 1;
}

// A 64-unit tile repeats between UV 1 and 63. Match the two bilinear
// footprints, then taper the correction into the tile. Work before atlas
// packing so unrelated neighbours and map-specific masks never mix.
inline void stitch(std::uint8_t *pixels, int size, int pitch, int channels, int scale) {
    if (!pixels || scale < 1 || size != 64 * scale || (channels != 3 && channels != 4)) return;
    auto pass = [&](int step, int stride) {
        const int fade = 3 * scale;
        for (int line = 0; line < size; ++line) {
            auto *row = pixels + line * stride;
            for (int i = 0; i < fade; ++i) {
                auto *lo = row + (scale + i) * step;
                auto *hi = row + (size - scale - 1 - i) * step;
                for (int k = 0; k < channels; ++k) {
                    const int delta = (int(hi[k]) - lo[k]) * (fade - i) / (2 * (fade + scale));
                    lo[k] += delta;
                    hi[k] -= delta;
                    if (i < scale) {
                        row[(scale - 1 - i) * step + k] = hi[k];
                        row[(size - scale + i) * step + k] = lo[k];
                    }
                }
            }
        }
    };
    pass(channels, pitch);
    pass(pitch, channels);
}

// The map grid spans all groups, including the last row and column. Read
// immutable source values so seams and toggle order cannot affect the result.
template<class Map, class Sample>
void neighborhood(Map &map, int x, int y, Sample sample) {
    for (int j = std::max(y - 1, 0); j <= std::min(y + 1, int(map.m_Size.y)); ++j)
        for (int i = std::max(x - 1, 0); i <= std::min(x + 1, int(map.m_Size.x)); ++i)
            sample(*map.PointGet(i, j), (i == x ? 2 : 1) * (j == y ? 2 : 1));
}

template<class Map>
auto normal(Map &map, int x, int y) {
    auto sum = map.PointGet(x, y)->n * 0.f;
    neighborhood(map, x, y, [&](const auto &p, int weight) { sum += p.n * float(weight); });
    const float len = std::sqrt(sum.x * sum.x + sum.y * sum.y + sum.z * sum.z);
    return len > 1e-6f ? sum * (1.f / len) : map.PointGet(x, y)->n;
}

template<class Map>
std::uint32_t color(Map &map, int x, int y, bool normals, bool lighting) {
    const auto &point = *map.PointGet(x, y);
    const std::uint32_t original = point.color;
    if (!normals && !lighting) return original;

    // Fixed-function terrain uses baked diffuse RGB. Apply only the change
    // in incidence, preserving the original lighting on constant slopes.
    float gain = 1.f;
    if (normals) {
        const auto incidence = [&](const auto &n) {
            const auto &l = map.m_LightMain;
            return std::max(0.f, -(n.x * l.x + n.y * l.y + n.z * l.z));
        };
        gain += 0.5f * (incidence(normal(map, x, y)) - incidence(point.n));
    }
    int sums[3]{}, total = 0;
    if (lighting) {
        neighborhood(map, x, y, [&](const auto &p, int weight) {
            for (int k = 0; k < 3; ++k) sums[k] += int((p.color >> (8*k)) & 255) * weight;
            total += weight;
        });
    }
    std::uint32_t result = original & 0xff000000u;
    for (int k = 0; k < 3; ++k) {
        const float c = lighting ? float(sums[k]) / total : float((original >> (8*k)) & 255);
        result |= std::uint32_t(std::clamp(c * gain + 0.5f, 0.f, 255.f)) << (8*k);
    }
    return result;
}
} // namespace TerrainSmoothing
