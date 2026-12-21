// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

class CMatrixRoadNetwork;

namespace ZoneRouteCache {
// Only the simulation thread that loaded the battle may reuse routes. The
// loaded zone graph is static. Local grid costs and unit reservations are not.
struct Cache {
    static constexpr int capacity = 512, max_length = 64;
    const CMatrixRoadNetwork *network = nullptr;
    struct Entry {
        int start, end, length;
        unsigned mask;
        int path[max_length];
    } entries[capacity];

    void begin(const CMatrixRoadNetwork &roads) {
        network = &roads;
        for (auto &entry : entries) entry.length = -1;
    }
    void invalidate(const CMatrixRoadNetwork &roads) {
        if (network == &roads) network = nullptr;
    }
};
inline thread_local Cache current{};
}  // namespace ZoneRouteCache
