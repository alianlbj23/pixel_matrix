import pathlib
import struct
import unittest
import zlib

from pixelboard import layout, pxg
from pixelboard.pxg import PxgError, pack, unpack


def frames(n, chain=1, ms=100):
    size = 64 * chain * 32 * 3
    return [(bytes([i % 256]) * size, ms + i) for i in range(n)]


def row(n):
    return layout.preset("row", n)


def v1_bytes(src, chain, brightness, swap):
    """Builds a v1 file the way the pre-v2 packer did (kept here as the compatibility reference)."""
    durations = b"".join(struct.pack("<H", ms) for _, ms in src)
    durations += bytes(((len(durations) + 3) & ~3) - len(durations))
    payload = durations + b"".join(rgb for rgb, _ in src)
    header = struct.pack("<4sHHHBBB3xHHII4x", b"PXG1", 1, 64, 32, chain, brightness, 1 if swap else 0,
                         len(src), 0, len(payload), zlib.crc32(payload))
    return header + payload


HOST_FIXTURES = pathlib.Path(__file__).resolve().parents[2] / "test" / "host" / "fixtures"


def sized(*panels):
    return layout.Arrangement(tuple(layout.Panel(i, x, y, r, h) for i, (x, y, r, h) in enumerate(panels)))


def sized_frames(heights, n=1, ms=100):
    size = sum(64 * h * 3 for h in heights)
    return [(bytes([i % 256]) * size, ms + i) for i in range(n)]


def v3_sample():
    """The frames and arrangement behind test/host/fixtures/sample_v3.pxg (also read by test/host/test_pxg.cpp)."""
    arr = sized((0, 0, 0, 32), (64, 0, 0, 64), (0, 32, 0, 32))
    size = 64 * 3 * (32 + 64 + 32)
    first = bytearray(size)
    first[0:3] = b"\x01\x02\x03"
    return [(bytes(first), 100), (bytes(size), 200)], arr


class PxgTest(unittest.TestCase):
    def test_v3_roundtrip_with_panels(self):
        arr = layout.Arrangement((layout.Panel(0, 10, 5, 0), layout.Panel(1, 74, 5, 0),
                                  layout.Panel(2, 74, 37, 180)))
        src = frames(3, chain=3)
        data = pack(src, arr, brightness=90, split=True)
        anim = unpack(data)
        self.assertEqual((anim.chain, anim.brightness, anim.swap, anim.split), (3, 90, False, True))
        self.assertEqual(anim.panels, [(0, 0, 0, 32), (64, 0, 0, 32), (64, 32, 180, 32)])  # normalized
        self.assertEqual(anim.frames, src)
        self.assertEqual(data[:4], b"PXG1")
        self.assertEqual(struct.unpack_from("<H", data, 4)[0], 3)
        self.assertEqual(data[12], 0x02)
        payload_len, crc = struct.unpack_from("<II", data, 20)
        self.assertEqual(payload_len, len(data) - 32)
        self.assertEqual(crc, zlib.crc32(data[32:]))
        # durations (3 x u16 padded to 8) then the table: <hhHH per panel
        self.assertEqual(struct.unpack_from("<hhHH", data, 32 + 8 + 16), (64, 32, 180, 32))

    def test_v1_still_unpacks(self):
        src = frames(2, chain=2)
        anim = unpack(v1_bytes(src, 2, 70, True))
        self.assertEqual((anim.chain, anim.brightness, anim.swap, anim.split, anim.panels), (2, 70, True, False, []))
        self.assertEqual((anim.heights, anim.panel_major), ([32, 32], False))
        self.assertEqual(anim.frames, src)

    def test_chain_8_ok_9_rejected(self):
        anim = unpack(pack(frames(1, chain=8), row(8), 90, False))
        self.assertEqual(anim.chain, 8)
        self.assertEqual(len(anim.panels), 8)
        nine = layout.Arrangement(tuple(layout.Panel(i, 64 * i, 0, 0) for i in range(9)))
        with self.assertRaises(PxgError):
            pack(frames(1, chain=9), nine, 90, False)

    def test_max_frames(self):
        self.assertEqual(pxg.max_frames([32]), 64)
        self.assertEqual(pxg.max_frames([32] * 7), 64)
        self.assertEqual(pxg.max_frames([32] * 8), 63)
        self.assertLessEqual(pxg.max_frames([32] * 8) * 8 * 6144, pxg.MAX_BYTES - 4096)

    def test_too_many_frames_for_chain(self):
        pack(frames(63, chain=8, ms=100), row(8), 90, False)
        with self.assertRaises(PxgError):
            pack(frames(64, chain=8), row(8), 90, False)

    def test_frame_count_must_match_arrangement(self):
        with self.assertRaises(PxgError):
            pack(frames(1, chain=1), row(2), 90, False)

    def test_durations_aligned_to_4_bytes(self):
        data = pack(frames(3), row(1), brightness=90, split=False)
        # 3 x u16 = 6 bytes, padded to 8, then 1 table entry (8), then frame data.
        self.assertEqual(len(data), 32 + 8 + 8 + 3 * 64 * 32 * 3)

    def test_bad_magic(self):
        data = bytearray(pack(frames(1), row(1), 90, False))
        data[0:4] = b"XXXX"
        with self.assertRaises(PxgError):
            unpack(bytes(data))

    def test_crc_mismatch(self):
        data = bytearray(pack(frames(1), row(1), 90, False))
        data[-1] ^= 0xFF
        with self.assertRaises(PxgError):
            unpack(bytes(data))

    def test_truncated(self):
        data = pack(frames(2), row(1), 90, False)
        with self.assertRaises(PxgError):
            unpack(data[:-1])
        with self.assertRaises(PxgError):
            unpack(data[:20])

    def test_too_big(self):
        with self.assertRaises(PxgError):
            pack(frames(65), row(1), 90, False)
        with self.assertRaises(PxgError):
            pack([], row(1), 90, False)

    def test_rejects_unknown_version(self):
        data = bytearray(pack(frames(1), row(1), 90, False))
        data[4] = 4
        with self.assertRaises(PxgError):
            unpack(bytes(data))

    def test_brightness_range(self):
        for bad in (9, 129):
            with self.assertRaises(PxgError):
                pack(frames(1), row(1), bad, False)
        pack(frames(1), row(1), 10, False)
        pack(frames(1), row(1), 128, False)

    def test_frame_size_must_match_chain(self):
        with self.assertRaises(PxgError):
            pack(frames(1, chain=1), row(2), brightness=90, split=False)

    def test_fits_partition(self):
        self.assertEqual(pxg.MAX_BYTES, 3 * 1024 * 1024)
        self.assertLessEqual(len(pack(frames(64, chain=2), row(2), 90, False)), pxg.MAX_BYTES)


class PxgV3Test(unittest.TestCase):
    def test_max_frames_by_heights(self):
        self.assertEqual(pxg.max_frames([32] * 8), 63)
        self.assertEqual(pxg.max_frames([64] * 3), 64)
        self.assertEqual(pxg.max_frames([64] * 4), 63)  # same frame size as 8 x 64x32
        self.assertEqual(pxg.max_frames([64] * 8), 31)
        self.assertEqual(pxg.max_frames([64] * 7), 36)
        self.assertEqual(pxg.frame_bytes([32, 64]), 64 * 32 * 3 + 64 * 64 * 3)

    def test_pack_v3_header_and_table(self):
        arr = sized((0, 0, 0, 32), (64, 0, 0, 64))
        data = pack(sized_frames([32, 64]), arr, 90, False)
        self.assertEqual(struct.unpack_from("<HHH", data, 4), (3, 64, 64))  # version, panel_w, panel_h
        self.assertEqual(struct.unpack_from("<hhHH", data, 32 + 4), (0, 0, 0, 32))
        self.assertEqual(struct.unpack_from("<hhHH", data, 32 + 4 + 8), (64, 0, 0, 64))

    def test_pack_all_32_header_h32(self):
        data = pack(frames(1, chain=2), row(2), 90, False)
        self.assertEqual(struct.unpack_from("<HHH", data, 4), (3, 64, 32))

    def test_pack_rejects_frame_sized_for_all_32(self):
        arr = sized((0, 0, 0, 32), (64, 0, 0, 64))
        with self.assertRaises(PxgError):
            pack(frames(1, chain=2), arr, 90, False)

    def test_too_many_frames_for_8_64x64(self):
        eight = layout.preset("row", 8, [64] * 8)
        pack(sized_frames([64] * 8, n=31), eight, 90, False)
        with self.assertRaises(PxgError):
            pack(sized_frames([64] * 8, n=32), eight, 90, False)

    def test_unpack_roundtrip_v3(self):
        src, arr = v3_sample()
        anim = unpack(pack(src, arr, 90, False))
        self.assertEqual(anim.heights, [32, 64, 32])
        self.assertTrue(anim.panel_major)
        self.assertEqual(anim.panels, [(0, 0, 0, 32), (64, 0, 0, 64), (0, 32, 0, 32)])
        self.assertEqual(anim.frames, src)

    def test_unpack_still_reads_v2_fixture(self):
        anim = unpack((HOST_FIXTURES / "sample_v2.pxg").read_bytes())
        self.assertEqual(anim.chain, 3)
        self.assertEqual(anim.heights, [32, 32, 32])
        self.assertFalse(anim.panel_major)
        self.assertEqual(anim.panels, [(0, 0, 0, 32), (64, 0, 0, 32), (64, 32, 180, 32)])
        self.assertEqual(anim.frames[0][0][:3], b"\x01\x02\x03")

    @staticmethod
    def _recrc(data: bytearray) -> bytes:
        struct.pack_into("<I", data, 24, zlib.crc32(bytes(data[32:])))
        return bytes(data)

    def test_unpack_rejects_bad_height(self):
        data = bytearray(pack(frames(1), row(1), 90, False))
        struct.pack_into("<H", data, 32 + 4 + 6, 48)  # 1 duration padded to 4, then x, y, rotation, height
        with self.assertRaises(PxgError):
            unpack(self._recrc(data))

    def test_unpack_rejects_header_height_mismatch(self):
        data = bytearray(pack(sized_frames([64]), sized((0, 0, 0, 64)), 90, False))
        struct.pack_into("<H", data, 8, 32)  # header says 32 rows, table says 64
        with self.assertRaises(PxgError):
            unpack(bytes(data))

    def test_sample_v3_fixture_matches_pack(self):
        src, arr = v3_sample()
        self.assertEqual(pack(src, arr, 90, False), (HOST_FIXTURES / "sample_v3.pxg").read_bytes())


if __name__ == "__main__":
    unittest.main()
