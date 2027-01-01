#include "rowmap.h"

namespace rowmap {

int drive_rows(int panel_h, int drive_h, int ly, int out[2]) {
    const bool heights_ok = (panel_h == 32 || panel_h == 64) && (drive_h == 32 || drive_h == 64);
    if (!heights_ok || panel_h > drive_h || ly < 0 || ly >= panel_h) return 0;
    if (panel_h == drive_h) {
        out[0] = ly;
        return 1;
    }
    // 64x32 panel on a 64-row chain: rows 0..15 -> {p, p+16}, rows 16..31 -> {p+16, p+32}.
    const int first = ly < 16 ? ly : ly + 16;
    out[0] = first;
    out[1] = first + 16;
    return 2;
}

}  // namespace rowmap
