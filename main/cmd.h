// Parser for the line-based USB command protocol ("PXB ..." lines from PixelBoard Studio).
// Pure C++, host-testable.
#pragma once

#include <cstddef>
#include <cstdint>

#include "board_config.h"

namespace cmd {

// Longest accepted command line, without the line ending.
constexpr size_t kMaxLineLength = 64;

enum class Kind {
    None,      // not a PXB line: ignore silently
    Identify,  // "PXB IDENTIFY <n> [h1 .. hn]", n = 1..kMaxPanels, each h 32 or 64 (default all 32)
    Error,     // a PXB line that is malformed or unknown: reply "PXB ERR <reason>"
};

struct Result {
    Kind kind;
    int n;               // panel count, valid for Identify
    const char *reason;  // static one-line text, valid for Error
    uint8_t heights[kMaxPanels];  // panel heights for Identify (first n entries; rest 0)
};

// Leading/trailing spaces, tabs, '\r' and '\n' are ignored. line may be nullptr.
Result parse(const char *line);

}  // namespace cmd
