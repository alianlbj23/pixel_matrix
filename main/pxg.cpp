#include "pxg.h"

#include <cstring>

#include "crc32.h"

namespace pxg {
namespace {

uint16_t rd16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
size_t pad4(size_t n) { return (n + 3) & ~static_cast<size_t>(3); }

bool fail(const char **err, const char *why) {
    if (err != nullptr) *err = why;
    return false;
}

}  // namespace

bool parse(const uint8_t *data, size_t len, View *out, const char **err) {
    if (data == nullptr || out == nullptr) return fail(err, "null argument");
    if (len < kHeaderSize) return fail(err, "shorter than header");
    if (std::memcmp(data, "PXG1", 4) != 0) return fail(err, "bad magic");
    const uint16_t version = rd16(data + 4);
    if (version < 1 || version > 3) return fail(err, "unsupported version");
    const uint16_t drive_h = rd16(data + 8);
    const bool drive_h_ok = version == 3 ? (drive_h == kPanelH || drive_h == kPanelHTall) : drive_h == kPanelH;
    if (rd16(data + 6) != kPanelW || !drive_h_ok) return fail(err, "unsupported panel size");
    const uint8_t chain = data[10];
    const uint8_t brightness = data[11];
    const uint16_t count = rd16(data + 16);
    if (chain < 1 || chain > (version == 1 ? 2 : kMaxChain)) return fail(err, "bad chain");
    if (brightness < kMinBrightness || brightness > kMaxBrightness) return fail(err, "bad brightness");
    if (count == 0 || count > kMaxFrames) return fail(err, "bad frame count");
    const size_t payload_len = rd32(data + 20);
    const size_t table_at = pad4(2u * count);
    const size_t table_len = version >= 2 ? kPanelEntrySize * chain : 0;  // x/y/rotation are not used on the board
    if (payload_len < table_at + table_len) return fail(err, "inconsistent payload length");
    if (len - kHeaderSize < payload_len) return fail(err, "truncated");
    const uint8_t *payload = data + kHeaderSize;
    if (crc32::update(0, payload, payload_len) != rd32(data + 24)) return fail(err, "crc mismatch");
    uint8_t heights[kMaxChain] = {};
    uint16_t tallest = 0;
    size_t frame_bytes = 0;
    for (int i = 0; i < chain; ++i) {
        const uint16_t h = version == 3 ? rd16(payload + table_at + kPanelEntrySize * i + 6) : kPanelH;
        if (h != kPanelH && h != kPanelHTall) return fail(err, "bad panel height");
        heights[i] = static_cast<uint8_t>(h);
        if (h > tallest) tallest = h;
        frame_bytes += static_cast<size_t>(kPanelW) * h * 3;
    }
    if (tallest != drive_h) return fail(err, "bad panel height");
    if (payload_len != table_at + table_len + count * frame_bytes) return fail(err, "inconsistent payload length");
    out->version = static_cast<uint8_t>(version);
    out->chain = chain;
    out->brightness = brightness;
    out->swap = (data[12] & 0x01u) != 0;
    out->frame_count = count;
    out->durations = reinterpret_cast<const uint16_t *>(payload);
    out->frames = payload + table_at + table_len;
    out->frame_bytes = frame_bytes;
    out->drive_height = static_cast<uint8_t>(drive_h);
    std::memcpy(out->heights, heights, sizeof(heights));
    out->panel_major = version == 3;
    return true;
}

uint16_t duration_ms(const View &view, uint16_t frame) {
    return rd16(reinterpret_cast<const uint8_t *>(view.durations) + 2u * frame);
}

int panel_x(int x, uint8_t chain, bool swap) {
    if (!swap || chain != 2) return x;
    return x < kPanelW ? x + kPanelW : x - kPanelW;
}

}  // namespace pxg
