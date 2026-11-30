// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include "CBitmap.hpp"

// Material channels are data: preserve constants, including the 255 no-emission sentinel.
// The terrain mask is 255 for the lower layer and 0 for the upper layer.
inline void MergeLandMaterialMap(CBitmap &atlas, int x, int y, int tile, const CBitmap &upper,
                                 const CBitmap &mask) {
    for (int row = 0; row < tile; ++row) {
        auto *dst = atlas.Data() + (y + row) * atlas.Pitch() + x * 4;
        const auto *src = upper.Data() + row * upper.Pitch();
        const auto *weights = mask.Data() + row * mask.Pitch();
        for (int col = 0; col < tile; ++col) {
            const unsigned weight = weights[col * mask.BytePP()];
            for (int channel = 0; channel < 4; ++channel) {
                const int index = col * 4 + channel;
                dst[index] = uint8_t((unsigned(dst[index]) * weight + unsigned(src[index]) * (255 - weight) + 127) / 255);
            }
        }
    }
}
