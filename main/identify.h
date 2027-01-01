// Panel identification screen: each chained panel shows its number, an arrow toward its "up"
// edge (panel-local ly = 0) and a blue border. Pure C++, host-testable.
#pragma once

#include <cstdint>
#include <functional>

namespace identify {

using SetPixel = std::function<void(int x, int y, uint8_t r, uint8_t g, uint8_t b)>;

// Paints every panel of the chain (panel i at x = 64i..64i+63, y = 0..heights[i]-1), background
// included. heights: one entry per panel, each 32 or 64; nullptr means all 64x32. n outside
// 1..kMaxPanels or any other height draws nothing.
void draw(int n, const uint8_t *heights, const SetPixel &set_pixel);

}  // namespace identify
