// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

namespace RenderStats {
struct Counters {
    unsigned tested = 0, visible = 0, hidden = 0, hidden_cannons = 0, draws = 0, triangles = 0, merged = 0, instances = 0, batches = 0;
    unsigned lod_saved = 0, clusters = 0, clustered = 0, cluster_saved = 0;
    unsigned trimmed = 0, pairs = 0, cached = 0, loaded = 0, solids = 0;
    double simulation = 0;
};
inline Counters frame;
inline bool active = false;
inline unsigned copies = 1;
inline double cpu = 0, gpu = 0, simulation = 0;
}
