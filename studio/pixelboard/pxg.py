"""PXG: the animation format stored in the board's `gif` flash partition.

Little-endian. 32-byte header (same for v1, v2 and v3):
  0 char[4] "PXG1" | 4 u16 version (1..3) | 6 u16 panel_w=64
  8 u16 panel_h: 32 for v1/v2; v3: rows the chain is driven with (64 if any panel is 64x64, else 32)
  10 u8 chain (v1: 1/2, v2: 1..8) | 11 u8 brightness (10..128)
  12 u8 flags (bit0 swap panels, v1 only; bit1 split, informational) | 13 u8[3] 0
  16 u16 frame_count (1..64) | 18 u16 0 | 20 u32 payload_len | 24 u32 crc32(payload) | 28 u32 0
Payload v1: frame_count x u16 duration_ms, zero-padded to 4 bytes, then frame_count RGB888 frames
of (64*chain) x 32 pixels, row-major.
Payload v2: durations (as v1), then an arrangement table of chain x 8 bytes (`<hhHH`: x, y,
rotation, 0; normalized canvas coordinates in panel index order), then the frames.
Payload v3: as v2, but the 4th table field is the panel height (32 or 64) and each frame is
panel-major: panel i's 64 x height_i RGB888 block (row-major) follows panel i-1's.
New files are always v3; v1 and v2 are still read. Must stay in sync with main/pxg.cpp.
"""
import struct
import zlib
from dataclasses import dataclass

from . import layout

MAGIC = b"PXG1"
VERSION = 3
PANEL_W, PANEL_H = 64, 32  # PANEL_H: the only height in v1/v2 files
MAX_FRAMES = 64
MAX_CHAIN = 8
MIN_BRIGHTNESS, MAX_BRIGHTNESS = 10, 128
FLAG_SWAP = 0x01
FLAG_SPLIT = 0x02
MAX_BYTES = 3 * 1024 * 1024  # size of the `gif` partition
_HEADER = struct.Struct("<4sHHHBBB3xHHII4x")
_PANEL = struct.Struct("<hhHH")
HEADER_SIZE = _HEADER.size  # 32


class PxgError(Exception):
    """Invalid PXG data or parameters."""


@dataclass
class Animation:
    chain: int
    brightness: int
    swap: bool
    split: bool
    panels: list  # [(x, y, rotation, height)] for v2/v3 (v2: height 32), [] for v1
    frames: list  # [(rgb888_bytes, duration_ms)]
    heights: list  # one per panel in chain order (all 32 for v1/v2)
    panel_major: bool  # v3 frame layout; v1/v2 frames are (64*chain) x 32 row-major


def frame_bytes(heights) -> int:
    """Bytes of one frame for panels of these heights (in chain order)."""
    return sum(PANEL_W * h * 3 for h in heights)


def max_frames(heights) -> int:
    """Most frames that fit the partition (with 4 KiB headroom for header, durations and table)."""
    return min(MAX_FRAMES, (MAX_BYTES - 4096) // frame_bytes(heights))


def _pad4(n: int) -> int:
    return (n + 3) & ~3


def pack(frames: list, arr: layout.Arrangement, brightness: int, split: bool) -> bytes:
    try:
        layout.validate(arr)
        norm = layout.normalize(arr)
    except layout.LayoutError as exc:
        raise PxgError(f"invalid arrangement: {exc.user_message}") from exc
    chain = norm.n
    heights = layout.heights(norm)
    if not MIN_BRIGHTNESS <= brightness <= MAX_BRIGHTNESS:
        raise PxgError(f"brightness must be {MIN_BRIGHTNESS}..{MAX_BRIGHTNESS}, got {brightness}")
    limit = max_frames(heights)
    if not 1 <= len(frames) <= limit:
        raise PxgError(f"frame count must be 1..{limit} for panel heights {heights}, got {len(frames)}")
    size = frame_bytes(heights)
    durations = bytearray()
    pixels = bytearray()
    for i, (rgb, ms) in enumerate(frames):
        if len(rgb) != size:
            raise PxgError(f"frame {i} is {len(rgb)} bytes, expected {size} for panel heights {heights}")
        if not 0 < ms <= 0xFFFF:
            raise PxgError(f"frame {i} duration {ms} ms out of range")
        durations += struct.pack("<H", ms)
        pixels += rgb
    durations += bytes(_pad4(len(durations)) - len(durations))
    table = b"".join(_PANEL.pack(p.x, p.y, p.rotation, p.height) for p in norm.panels)
    payload = bytes(durations) + table + bytes(pixels)
    data = _HEADER.pack(MAGIC, VERSION, PANEL_W, layout.drive_height(norm), chain, brightness,
                        FLAG_SPLIT if split else 0, len(frames), 0, len(payload),
                        zlib.crc32(payload)) + payload
    if len(data) > MAX_BYTES:
        raise PxgError(f"animation is {len(data)} bytes, larger than the {MAX_BYTES} byte partition")
    return data


def unpack(data: bytes) -> Animation:
    if len(data) < HEADER_SIZE:
        raise PxgError("data shorter than the header")
    magic, version, pw, ph, chain, brightness, flags, count, _, payload_len, crc = _HEADER.unpack_from(data)
    if magic != MAGIC:
        raise PxgError("bad magic")
    if version not in (1, 2, 3):
        raise PxgError(f"unsupported version {version}")
    max_chain = 2 if version == 1 else MAX_CHAIN
    valid_h = ph in layout.PANEL_HEIGHTS if version == 3 else ph == PANEL_H
    if pw != PANEL_W or not valid_h or not 1 <= chain <= max_chain:
        raise PxgError(f"unsupported geometry {pw}x{ph} chain {chain}")
    if not 1 <= count <= MAX_FRAMES:
        raise PxgError(f"bad frame count {count}")
    table_at = _pad4(2 * count)
    table_len = _PANEL.size * chain if version >= 2 else 0
    if payload_len < table_at + table_len or len(data) < HEADER_SIZE + payload_len:
        raise PxgError("truncated or inconsistent payload")
    payload = data[HEADER_SIZE:HEADER_SIZE + payload_len]
    if zlib.crc32(payload) != crc:
        raise PxgError("crc mismatch")
    entries = [_PANEL.unpack_from(payload, table_at + i * _PANEL.size) for i in range(chain)] \
        if version >= 2 else []
    if version == 3:
        heights = [e[3] for e in entries]
        if any(h not in layout.PANEL_HEIGHTS for h in heights) or max(heights) != ph:
            raise PxgError(f"bad panel heights {heights} for a {ph}-row chain")
    else:
        heights = [PANEL_H] * chain
    panels = [(x, y, rot, h) for (x, y, rot, _), h in zip(entries, heights)]
    size = frame_bytes(heights)
    if payload_len != table_at + table_len + count * size:
        raise PxgError("truncated or inconsistent payload")
    durations = struct.unpack_from(f"<{count}H", payload)
    base = table_at + table_len
    frames = [(bytes(payload[base + i * size: base + (i + 1) * size]), durations[i]) for i in range(count)]
    return Animation(chain, brightness, bool(flags & FLAG_SWAP), bool(flags & FLAG_SPLIT), panels, frames,
                     heights, version == 3)
