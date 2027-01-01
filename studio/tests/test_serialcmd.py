import time
import unittest

import serial

from pixelboard import serialcmd
from pixelboard.board import BoardError


class FakeSerial:
    """Records how the port was opened; readline() hands out the queued chunks, then times out."""

    def __init__(self, chunks=(), open_error=None, write_error=None):
        self.port = None
        self.dtr = None
        self.rts = None
        self.timeout = None
        self.write_timeout = None
        self.opened_with = None
        self.written = b""
        self.closed = False
        self._chunks = list(chunks)
        self._open_error = open_error
        self._write_error = write_error

    def open(self):
        if self._open_error:
            raise self._open_error
        self.opened_with = {"port": self.port, "dtr": self.dtr, "rts": self.rts}

    def reset_input_buffer(self):
        pass

    def write(self, data):
        if self._write_error:
            raise self._write_error
        self.written += data
        return len(data)

    def readline(self):
        if self._chunks:
            return self._chunks.pop(0)
        time.sleep(0.005)
        return b""

    def close(self):
        self.closed = True


def opener(fake):
    return lambda: fake


class IdentifyHeightsTest(unittest.TestCase):
    def test_identify_sends_heights_when_a_panel_is_64(self):
        fake = FakeSerial([b"PXB OK IDENTIFY 2\r\n"])
        serialcmd.identify("COM11", 2, open_serial=opener(fake), timeout=0.5, heights=[32, 64])
        self.assertEqual(fake.written, b"PXB IDENTIFY 2 32 64\n")

    def test_identify_all_32_keeps_old_command(self):
        fake = FakeSerial([b"PXB OK IDENTIFY 2\r\n"])
        serialcmd.identify("COM11", 2, open_serial=opener(fake), timeout=0.5, heights=[32, 32])
        self.assertEqual(fake.written, b"PXB IDENTIFY 2\n")  # firmware 1.2.0 only knows this form

    def test_identify_old_firmware_rejects_heights(self):
        fake = FakeSerial([b"PXB ERR too many arguments\r\n"])
        with self.assertRaises(serialcmd.NeedsFirmwareError):
            serialcmd.identify("COM11", 1, open_serial=opener(fake), timeout=0.5, heights=[64])

    def test_identify_bad_heights(self):
        for heights in ([32], [32, 48], [32, "64"], [32, True], "3264"):
            with self.subTest(heights=heights):
                with self.assertRaises(ValueError):
                    serialcmd.identify("COM11", 2, open_serial=opener(FakeSerial()), timeout=0.05, heights=heights)


class IdentifyTest(unittest.TestCase):
    def test_identify_ok(self):
        fake = FakeSerial([b"I (1234) main: gif ok\r\n", b"PXB OK IDEN", b"TIFY 2\r\n"])
        msg = serialcmd.identify("COM11", 2, open_serial=opener(fake), timeout=0.5)
        self.assertIn("2", msg)
        self.assertEqual(fake.written, b"PXB IDENTIFY 2\n")
        self.assertTrue(fake.closed)

    def test_identify_no_reply(self):
        fake = FakeSerial([b"I (1) boot: something\r\n"])
        with self.assertRaises(BoardError) as ctx:
            serialcmd.identify("COM11", 2, open_serial=opener(fake), timeout=0.05)
        self.assertIn("安裝/更新韌體", ctx.exception.user_message)
        self.assertTrue(fake.closed)

    def test_identify_no_reply_needs_firmware(self):
        with self.assertRaises(serialcmd.NeedsFirmwareError):
            serialcmd.identify("COM11", 2, open_serial=opener(FakeSerial()), timeout=0.05)

    def test_identify_write_timeout_needs_firmware(self):
        # Old firmware never reads the USB port, so the host's write blocks until write_timeout.
        fake = FakeSerial(write_error=serial.SerialTimeoutException("Write timeout"))
        with self.assertRaises(serialcmd.NeedsFirmwareError) as ctx, \
                self.assertLogs("pixelboard.serialcmd", "WARNING"):
            serialcmd.identify("COM11", 2, open_serial=opener(fake), timeout=0.05)
        self.assertIn("安裝/更新韌體", ctx.exception.user_message)
        self.assertTrue(fake.closed)

    def test_identify_err(self):
        fake = FakeSerial([b"PXB ERR panel count must be 1..8\r\n"])
        with self.assertRaises(BoardError) as ctx:
            serialcmd.identify("COM11", 2, open_serial=opener(fake), timeout=0.5)
        self.assertIn("板子回報錯誤", ctx.exception.user_message)
        self.assertIn("panel count must be 1..8", ctx.exception.user_message)

    def test_identify_opens_with_dtr(self):
        fake = FakeSerial([b"PXB OK IDENTIFY 3\r\n"])
        serialcmd.identify("COM7", 3, open_serial=opener(fake), timeout=0.5)
        self.assertEqual(fake.opened_with, {"port": "COM7", "dtr": True, "rts": False})
        self.assertIsNotNone(fake.timeout)
        self.assertIsNotNone(fake.write_timeout)

    def test_identify_ignores_other_counts(self):
        fake = FakeSerial([b"PXB OK IDENTIFY 4\r\n"])  # stale reply to an earlier command
        with self.assertRaises(BoardError):
            serialcmd.identify("COM11", 2, open_serial=opener(fake), timeout=0.05)

    def test_identify_port_busy(self):
        fake = FakeSerial(open_error=serial.SerialException(
            "could not open port 'COM11': PermissionError(13, 'Access is denied.', None, 5)"))
        with self.assertRaises(BoardError) as ctx, self.assertLogs("pixelboard.serialcmd", "ERROR"):
            serialcmd.identify("COM11", 2, open_serial=opener(fake), timeout=0.05)
        self.assertIn("被其他程式占用", ctx.exception.user_message)

    def test_identify_bad_count(self):
        for n in (0, 9, True, 2.0, "2"):
            with self.assertRaises(ValueError, msg=repr(n)):
                serialcmd.identify("COM11", n, open_serial=opener(FakeSerial()), timeout=0.05)


if __name__ == "__main__":
    unittest.main()
