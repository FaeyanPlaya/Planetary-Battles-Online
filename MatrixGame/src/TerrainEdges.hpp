// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace TerrainSmoothing {
// A tile may be reused with many neighbours. Collect equivalent sides
// by their shared grid edge, never by proximity inside the texture atlas.
class Edges {
    using Key = std::uint64_t;
    std::unordered_map<Key, Key> world;
    std::unordered_map<Key, Key> parent;
    struct Border {
        int atlas = -1;
        int count = 0;
        std::vector<int> sums;
    };
    std::unordered_map<Key, Border> borders;

    Key root(Key id) {
        while (parent.at(id) != id) {
            parent.at(id) = parent.at(parent.at(id));
            id = parent.at(id);
        }
        return id;
    }

public:
    // Endpoints are grid points and corrected atlas coordinates in 64-unit tiles.
    void add(int atlas, int dim, int x, int y, int u, int v, int X, int Y, int U, int V) {
        if (std::abs(X-x) + std::abs(Y-y) != 1) return;
        const bool vertical = u == U;
        if ((!vertical && v != V) || std::abs(U-u) + std::abs(V-v) != 62) return;
        const int along = vertical ? std::min(v,V) : std::min(u,U);
        const int across = (vertical ? u : v) % 64;
        if (along % 64 != 1 || (across != 1 && across != 63)) return;
        const Key tile = (Key(atlas)*dim + v/64)*dim + u/64;
        const Key id = tile*4 + (vertical ? 0 : 2) + (across == 63);
        const Key edge = (Key(std::min(x,X)) << 32) | (Key(std::min(y,Y)) << 1) | (x == X);
        // Only handle the standard tile orientation.
        if ((x == X) != vertical || (X < x || Y < y) != (U < u || V < v)) return;
        auto [it, first] = world.emplace(edge, id);
        if (first || it->second == id) return;
        parent.emplace(id, id);
        parent.emplace(it->second, it->second);
        const Key a = root(id), b = root(it->second);
        parent.at(std::max(a,b)) = std::min(a,b);
    }

    void finish() { world.clear(); }

    // Average final RGB after masks and decals. Keep only the shared border
    // for later atlases, so completed textures can be uploaded immediately.
    void apply(int atlas, int dim, int size, std::uint8_t *rgb, int pitch) {
        const int inset = size / 64;
        for (bool collect : {true, false}) {
            for (int i = 0; i < dim*dim*4; ++i) {
                const Key id = Key(atlas)*dim*dim*4 + i;
                if (!parent.contains(id)) continue;
                auto &border = borders[root(id)];
                if (border.atlas < 0) {
                    border.atlas = atlas;
                    border.sums.resize(size*3);
                }
                if (collect && border.atlas != atlas) continue;
                if (collect) ++border.count;
                const int tile = i/4, side = i%4;
                auto *base = rgb + (tile/dim)*size*pitch + (tile%dim)*size*3;
                const int along = side < 2 ? pitch : 3;
                const int across = side < 2 ? 3 : pitch;
                const int step = (side & 1) ? -across : across;
                base += ((side & 1) ? size-inset-1 : inset)*across;
                for (int j = inset+1; j < size-inset-1; ++j) {
                    auto *p = base + j*along;
                    for (int k = 0; k < 3; ++k) {
                        auto &sum = border.sums[3*j+k];
                        const int pair = p[k] + p[k-step];
                        if (collect) {
                            sum += pair;
                            continue;
                        }
                        // Preserve the local gradient and taper the correction
                        // inward without touching the perpendicular edge.
                        const int delta = std::clamp(int(std::lround(0.5f*(float(sum)/border.count - pair))), -48, 48);
                        if (!delta) continue;
                        const int fade = std::min({3*inset, j-inset, size-inset-1-j});
                        for (int d = -1; d < fade; ++d) {
                            auto &value = p[k+d*step];
                            value = std::uint8_t(std::clamp(value + delta*(fade-std::max(0,d))/fade, 0, 255));
                        }
                    }
                }
            }
        }
    }
};
} // namespace TerrainSmoothing
