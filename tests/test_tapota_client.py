#!/usr/bin/env python3
import hashlib
import hmac
import struct
import sys
import unittest
import zlib
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from tapiq_ota import encode, decode, leaf_mac, STATUS, DATA, BEGIN, MAX_DATA

class TapOtaCodec(unittest.TestCase):
    def test_maximum_frame(self):
        frame = encode(DATA, 7, 42, 0, bytes(range(MAX_DATA)))
        self.assertEqual(len(frame), 61)
        self.assertEqual(frame[:19], bytes.fromhex("0104070000002a000000000000000000000026"))
        self.assertEqual(zlib.crc32(frame[:-4]), struct.unpack_from("<I", frame, 57)[0])
    def test_status_response(self):
        payload = bytes([0, 8]) + bytes(range(16)) + struct.pack("<IIQBB", 1572864, 0, 0, 0, 0) + b"\0\0"
        self.assertEqual(len(payload), 38)
        raw = struct.pack("<BBIQIB", 1, 0x81, 7, 42, 0, 38) + payload
        raw += struct.pack("<I", zlib.crc32(raw))
        self.assertEqual(decode(raw, STATUS, 7, 42), (0, payload))
        with self.assertRaises(ValueError):
            decode(raw, STATUS, 8, 42)
        with self.assertRaises(ValueError):
            decode(raw[:-1] + bytes([raw[-1]^1]), STATUS, 7, 42)
        with self.assertRaises(ValueError):
            decode(raw[:-1], STATUS, 7, 42)
    def test_auth_layout(self):
        key = bytes(range(32))
        nonce = bytes(range(16))
        digest = hashlib.sha256(b"test firmware").digest()
        expected = hmac.new(key, b"TAPOTA01\x03" + nonce + bytes.fromhex("341200000000000065870000") + digest,
                            hashlib.sha256).digest()
        self.assertEqual(leaf_mac(key, BEGIN, nonce, 0x1234, 0x8765, digest), expected)
        self.assertNotEqual(leaf_mac(key, BEGIN+1, nonce, 0x1234, 0x8765, digest), expected)

if __name__ == "__main__":
    unittest.main()
