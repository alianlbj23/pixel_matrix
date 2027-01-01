// Which HUB75 driver rows a panel row is written to. Pure C++, host-testable.
//
// The whole chain is driven with one row count: 32 (all panels 64x32, 1/16 scan) or 64 (any panel
// 64x64, 1/32 scan, address line E used). A 64x32 panel on a 64-row chain decodes only A..D, so
// address a shows its physical row a % 16 (R1) and 16 + a % 16 (R2). Writing each of its rows to
// two driver rows keeps the picture, and every row is still lit 2/32 = 1/16 of the time.
#pragma once

namespace rowmap {

// Driver rows for row `ly` of a 64 x `panel_h` panel on a chain driven with `drive_h` rows.
// Fills out[0..count-1] and returns count (1 or 2); returns 0 and leaves out untouched when
// panel_h / drive_h is not 32 or 64, panel_h > drive_h, or ly is outside 0..panel_h-1.
int drive_rows(int panel_h, int drive_h, int ly, int out[2]);

}  // namespace rowmap
