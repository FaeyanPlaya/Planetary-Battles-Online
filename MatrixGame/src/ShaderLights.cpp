// MatrixGame - licensed under GPLv2 or any later version.
#include "ShaderLights.hpp"

#include <algorithm>
#include <cmath>
#include <bit>

namespace ShaderLights {
namespace {

bool g_collecting = false;
std::vector<Light> g_lights;
std::size_t g_refused = 0;

}  // namespace

bool collecting() { return g_collecting; }

void set_collecting(bool on) {
    g_collecting = on;
    if (!on) clear();
}

void add(const Light &light) {
    if (!g_collecting) return;
    if (g_lights.size() >= max_collected) {
        ++g_refused;
        return;
    }
    g_lights.push_back(light);
}

const std::vector<Light> &collected() { return g_lights; }

std::size_t refused() { return g_refused; }

void clear() {
    g_lights.clear();
    g_refused = 0;
}

float seed(const void *who) {
    std::uint32_t h = std::uint32_t(reinterpret_cast<std::uintptr_t>(who));
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return float(h & 0xffff) / 65536.0f;
}

std::vector<Light> pick(const std::vector<Light> &lights, float eye_x, float eye_y, float eye_z, int count,
                        const std::function<bool(const Light &)> &visible) {
    struct Scored {
        float score;
        const Light *light;
    };
    if (count<=0 || lights.empty()) return {};
    std::vector<Scored> scored,units;
    scored.reserve(lights.size());
    // One flat allocation instead of a heap node per emitter. Keep the first visible occurrence.
    std::vector<const void *> givers(std::bit_ceil(2*lights.size()),nullptr);
    const auto mask=givers.size()-1;
    for (const auto &light : lights) {
        if (light.radius <= 0 || !visible(light)) continue;
        if (light.who) {
            auto h=reinterpret_cast<std::uintptr_t>(light.who)>>2;
            auto slot=((h*0x9e3779b1u)^(h>>8))&mask;
            while (givers[slot] && givers[slot]!=light.who) slot=(slot+1)&mask;
            if (givers[slot]) continue;
            givers[slot]=light.who;
        }
        const float dx = light.x - eye_x, dy = light.y - eye_y, dz = light.z - eye_z;
        const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float strength = std::max({light.r, light.g, light.b}) * light.radius;
        scored.push_back({strength / (1.0f + distance / 300.0f), &light});
        if (light.unit) units.push_back(scored.back());
    }
    // Only the strongest count entries can survive. All pointers refer to the
    // same input array, so address order breaks ties exactly like stable_sort.
    auto strongest=[](auto &list,size_t limit) {
        size_t keep=std::min(list.size(),limit);
        std::partial_sort(list.begin(),list.begin()+keep,list.end(),[](const Scored &a,const Scored &b) {
            return a.score==b.score ? a.light<b.light : a.score>b.score;
        });
        list.resize(keep);
    };
    strongest(units,count/2);
    strongest(scored,count);
    std::vector<Light> result;
    result.reserve(scored.size());
    auto take=[&](const Scored &entry) {
        result.push_back(*entry.light);
        result.back().seed=seed(entry.light->who);
    };
    for (auto &entry:units) take(entry);
    // The first unit entries in the global ranking are precisely the reserved ones.
    size_t reserved=units.size();
    for (auto &entry:scored) {
        if (result.size()==scored.size()) break;
        if (entry.light->unit && reserved) { --reserved; continue; }
        take(entry);
    }
    return result;
}

}  // namespace ShaderLights
