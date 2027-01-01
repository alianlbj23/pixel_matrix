#include "colordepth.h"

namespace colordepth {

void build_compensation(const uint8_t *lut8, uint8_t depth, uint8_t out[256]) {
    if (depth < 2 || depth >= 8) {
        for (int v = 0; v < 256; ++v) out[v] = static_cast<uint8_t>(v);
        return;
    }
    const int shift = 8 - depth;
    for (int v = 0; v < 256; ++v) {
        const int target = lut8[v] >> shift;
        int best_x = 0;
        int best_level = lut8[0];
        for (int x = 0; x < 256; ++x) {  // the table is monotonic, but do not rely on it
            if (lut8[x] <= target && lut8[x] > best_level) {
                best_level = lut8[x];
                best_x = x;
            }
        }
        out[v] = static_cast<uint8_t>(best_x);
    }
}

uint8_t select(const uint8_t *depths, size_t count, size_t reserve, const TryDepth &try_depth, const Undo &undo) {
    for (size_t i = 0; i < count; ++i) {
        size_t free_after = 0;
        if (!try_depth(depths[i], &free_after)) continue;
        if (free_after >= reserve) return depths[i];
        undo();
    }
    return 0;
}

}  // namespace colordepth
