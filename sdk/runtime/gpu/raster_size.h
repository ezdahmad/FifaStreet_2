#pragma once
#include <cmath>
#include <cstdint>

namespace gpu {
struct RasterSize {
    uint32_t w, h;
};

// Only the display-sized surfaces represent the anamorphic Xbox picture.
// Atlas UVs, guest memory pitches and non-display targets stay in their own coordinate space.
inline RasterSize RasterDimensions(uint32_t gw, uint32_t gh, float scale, bool wideFrame) {
    const auto pixels = [](double v) { return v < 1 ? 1u : uint32_t(std::lround(v)); };
    const double height = gh * double(scale);
    return {pixels(wideFrame ? height * 16.0 / 9.0 : gw * double(scale)), pixels(height)};
}
}  // namespace gpu
