// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

// Borrowed for one draw only. The mask remains bound to the fixed pipeline;
// material lookup uses the skin's base picture instead of the mask's name.
template <class Texture> struct WorldOverlayMaterial {
    Texture *picture = nullptr;
    Texture *mask = nullptr;

    Texture *resolve(Texture *bound) const {
        return picture && mask && bound == mask ? picture : bound;
    }
    void clear() { picture = mask = nullptr; }
};
