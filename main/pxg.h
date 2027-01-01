// PXG animation format (v1, v2 and v3) stored in the `gif` partition (written by PixelBoard Studio /
// tools/pack_gif.py, see studio/pixelboard/pxg.py for the byte layout). Pure C++, host-testable.
#pragma once

#include <cstddef>
#include <cstdint>

namespace pxg {

constexpr uint16_t kVersion = 3;  // version written by the packer; v1 and v2 are still read
constexpr uint16_t kPanelW = 64;
constexpr uint16_t kPanelH = 32;     // the only panel height in v1/v2 files
constexpr uint16_t kPanelHTall = 64; // v3 also allows 64x64 panels
constexpr uint16_t kMaxFrames = 64;
constexpr uint8_t kMaxChain = 8;      // v2; v1 allows 1..2
constexpr size_t kPanelEntrySize = 8;  // table entry: i16 x, i16 y, u16 rotation, u16 (v2: 0, v3: height)
constexpr uint8_t kMinBrightness = 10;
constexpr uint8_t kMaxBrightness = 128;
constexpr size_t kHeaderSize = 32;

// Points into the parsed buffer; valid as long as that buffer is.
struct View {
    uint8_t version;            // 1..3
    uint8_t chain;              // v1: 1..2 panels, v2/v3: 1..8
    uint8_t brightness;         // 10..128
    bool swap;                  // panels cabled right-to-left
    uint16_t frame_count;       // 1..64
    const uint16_t *durations;  // may be unaligned: read with duration_ms()
    const uint8_t *frames;      // frame_count x frame_bytes, RGB888
    size_t frame_bytes;         // sum over panels of 64 * height * 3
    uint8_t drive_height;       // rows the chain is driven with: 64 if any panel is 64 high, else 32
    uint8_t heights[kMaxChain]; // per panel in chain order (v1/v2: all 32); entries >= chain are 0
    bool panel_major;           // v3: panel i's 64 x heights[i] block follows panel i-1's;
                                // v1/v2: one (64*chain) x 32 row-major image
};

// Validates header, sizes and CRC. On failure returns false and sets *err (if err != nullptr).
bool parse(const uint8_t *data, size_t len, View *out, const char **err);

uint16_t duration_ms(const View &view, uint16_t frame);

// Physical panel column for data column x: with swap on 2 panels the halves are exchanged.
int panel_x(int x, uint8_t chain, bool swap);

}  // namespace pxg
