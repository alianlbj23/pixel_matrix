// HUB75 colour depth: picking one that fits, and keeping colours right below 8 bits. Pure C++,
// host-testable.
//
// ESP32-HUB75-MatrixPanel-DMA 3.0.14 is built with the 8-bit CIE table (lumConvTab_8bit, values
// 0..255) but only emits the low `depth` bits at runtime, so below depth 8 the top bits are lost
// and brightness stops being monotonic. build_compensation() remaps every input so the table's
// output already fits in `depth` bits.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

namespace colordepth {

// Builds out[v] = the input whose CIE level is the largest one not above (lut8[v] >> (8 - depth)).
// depth 8, or anything outside 2..7, gives the identity table.
void build_compensation(const uint8_t *lut8, uint8_t depth, uint8_t out[256]);

// Creates the panel at `depth`; on success sets *free_after (internal DMA RAM left) and returns
// true. On failure it cleans up itself and returns false.
using TryDepth = std::function<bool(uint8_t depth, size_t *free_after)>;
// Releases a panel that try_depth created but that left less than `reserve` bytes.
using Undo = std::function<void()>;

// Tries depths[0..count-1] in order and returns the first one whose try succeeds and leaves at
// least `reserve` bytes (reserve 0: any success), or 0 when none does.
uint8_t select(const uint8_t *depths, size_t count, size_t reserve, const TryDepth &try_depth, const Undo &undo);

}  // namespace colordepth
