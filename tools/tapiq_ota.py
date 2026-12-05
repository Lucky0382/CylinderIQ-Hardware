#!/usr/bin/env python3
"""Research TapIQ Zigbee OTA over the local CylinderIQ S3 relay.

Never automatically activate or confirm. Requires the S3 maintenance key
and the individual TapIQ key (the latter never leaves this client).
"""
import argparse
import getpass
import hashlib
import hmac
import json
import secrets
import struct
import time
import urllib.error
import zlib
from pathlib import Path
from ciq_ota import request

STATUS, MANIFEST, BEGIN, DATA, FINISH, ACTIVATE, CONFIRM, DISCARD = range(1, 9)
ACTIVE, STAGED, TRIAL, READY = 1, 2, 4, 8
MAX_DATA = 38

def encode(op, seq, session, offset=0, data=b""):
    if not 1 <= op <= 8 or not seq or not session or len(data) > MAX_DATA:
        raise ValueError("invalid frame")
    raw = struct.pack("<BBIQIB", 1, op, seq, session, offset, len(data)) + data
    return raw + struct.pack("<I", zlib.crc32(raw))

def decode(raw, op, seq, session):
    if not 23 <= len(raw) <= 61:
        raise ValueError("reply size")
    version, command, received, sid, offset, length = struct.unpack_from("<BBIQIB", raw)
    if (version != 1 or command != op | 0x80 or received != seq or sid != session
            or length != (38 if op == STATUS else 1) or len(raw) != 23 + length
            or zlib.crc32(raw[:-4]) != struct.unpack_from("<I", raw, len(raw)-4)[0]):
        raise ValueError("reply identity or CRC")
    data = raw[19:-4]
    if data[0]:
        raise RuntimeError(f"TapIQ rejected operation {op}: status {data[0]}, offset {offset}")
    return offset, data

def key_prompt(label):
    key = bytes.fromhex(getpass.getpass(label + " maintenance key (hex): "))
    if len(key) != 32:
        raise ValueError("key must be 32 bytes")
    return key

def leaf_mac(key, op, nonce, session, length, digest):
    return hmac.new(key, b"TAPOTA01" + bytes([op]) + nonce
                    + struct.pack("<QI", session, length) + digest, hashlib.sha256).digest()

class Relay:
    def __init__(self, base, ieee, key):
        self.base = base.rstrip("/")
        self.ieee = ieee
        self.key = key
        self.challenge = None
        self.seq = secrets.randbelow(0xFFFFFF00) + 1

    def get_challenge(self):
        status = request(self.base, "status")
        if status.get("target") != "ciq-s3" or not status.get("ready"):
            raise RuntimeError("S3 OTA unavailable")
        self.challenge = bytes.fromhex(status["challenge"])
        if len(self.challenge) != 16:
            raise ValueError("S3 challenge length")

    def exchange(self, op, session, offset=0, data=b"", retry=True):
        self.seq = (self.seq + 1) & 0xFFFFFFFF or 1
        frame = encode(op, self.seq, session, offset, data)
        body = (self.ieee + ":" + frame.hex()).encode("ascii")
        digest = hashlib.sha256(body).digest()
        for attempt in range(3 if retry else 1):
            if self.challenge is None:
                self.get_challenge()
            mac = hmac.new(self.key, b"CIQOTA1" + bytes([21]) + self.challenge
                           + struct.pack("<Q", len(body)) + digest, hashlib.sha256).hexdigest()
            self.challenge = None  # server may consume this even if reply is lost
            try:
                result = request(self.base, "tap/frame", body,
                                 {"X-CIQ-Auth": mac, "Content-Type": "application/octet-stream"})
                next_challenge = bytes.fromhex(result["challenge"])
                if len(next_challenge) != 16:
                    raise ValueError("S3 challenge length")
                response = decode(bytes.fromhex(result["frame"]), op, self.seq, session)
                self.challenge = next_challenge
                return response
            except urllib.error.HTTPError as exc:
                detail = exc.read(4096).decode(errors="replace")
                if exc.code not in (502, 503, 504) or not retry or attempt == 2:
                    raise RuntimeError(f"HTTP {exc.code}: {detail}; inspect status") from exc
            except (urllib.error.URLError, TimeoutError):
                if not retry or attempt == 2:
                    raise RuntimeError("Transport outcome unknown; inspect status before retrying")
            time.sleep(0.15)
        raise RuntimeError("No reply")

    def status(self):
        offset, d = self.exchange(STATUS, secrets.randbits(64) or 1)
        return {"ieee": self.ieee, "flags": d[1], "nonce": d[2:18].hex(),
                "capacity": int.from_bytes(d[18:22], "little"),
                "length": int.from_bytes(d[22:26], "little"),
                "session": int.from_bytes(d[26:34], "little"),
                "running_slot": d[34], "boot_slot": d[35], "next": offset}

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("action", choices=["status", "upload", "activate", "confirm", "discard"])
    p.add_argument("image", nargs="?", type=Path)
    p.add_argument("--ieee", required=True, help="16 hex digits as shown in CIQ device inventory")
    p.add_argument("--base", default="http://192.168.4.1")
    args = p.parse_args()
    ieee = args.ieee.lower().removeprefix("0x")
    if len(ieee) != 16 or len(bytes.fromhex(ieee)) != 8 or int(ieee,16) in (0, 2**64-1):
        p.error("invalid IEEE address")
    if (args.action in ("upload","activate","discard")) != bool(args.image):
        p.error("upload, activate and discard require the exact application firmware.bin; other actions do not")
    relay = Relay(args.base, ieee, key_prompt("CylinderIQ S3"))
    state = relay.status()
    print(json.dumps(state, indent=2))
    if args.action == "status":
        return
    if not state["flags"] & READY:
        raise RuntimeError("TapIQ OTA not ready")
    leaf_key = key_prompt("Selected TapIQ")
    nonce = bytes.fromhex(state["nonce"])
    image = b""
    if args.image:
        if not 256 <= args.image.stat().st_size <= state["capacity"]:
            raise ValueError("image outside OTA capacity")
        image = args.image.read_bytes()
        if not 256 <= len(image) <= state["capacity"]:
            raise ValueError("image outside OTA capacity")
    digest = hashlib.sha256(image).digest() if image else bytes(32)
    if image:
        print(f"Image: {len(image)} bytes, SHA256 {digest.hex()}")
    if args.action == "upload":
        if state["flags"] & (ACTIVE | STAGED | TRIAL):
            raise RuntimeError("Existing update or trial; inspect/discard/confirm first")
        session = secrets.randbits(64) or 1
        relay.exchange(MANIFEST, session, len(image), digest)
        offset, _ = relay.exchange(BEGIN, session, data=leaf_mac(leaf_key, BEGIN, nonce, session, len(image), digest))
        if offset != 0:
            raise RuntimeError("Unexpected initial cursor")
        while offset < len(image):
            chunk = image[offset:offset+MAX_DATA]
            received, _ = relay.exchange(DATA, session, offset, chunk)
            if received != offset + len(chunk):
                raise RuntimeError("Unexpected accepted offset")
            offset = received
            if offset % (MAX_DATA*128) == 0 or offset == len(image):
                print(f"Staged bytes {offset}/{len(image)}", flush=True)
            time.sleep(0.01)
        end, _ = relay.exchange(FINISH, session)
        state = relay.status()
        if end != len(image) or not state["flags"] & STAGED or state["session"] != session or state["length"] != len(image):
            raise RuntimeError("Staging not confirmed")
        print("Image verified by TapIQ; no reboot or activation requested.")
        return
    op = {"activate": ACTIVATE, "confirm": CONFIRM, "discard": DISCARD}[args.action]
    if op == CONFIRM:
        if not state["flags"] & TRIAL:
            raise RuntimeError("No pending trial")
        print("Confirm only after checking sensor acquisition and Zigbee operation.")
        session = secrets.randbits(64) or 1
    else:
        required = STAGED if op == ACTIVATE else ACTIVE | STAGED
        if not state["flags"] & required or not state["session"] or state["length"] != len(image):
            raise RuntimeError("No matching staged or active image")
        session = state["session"]
    phrase = f"{args.action.upper()} {ieee}"
    if input(f"Type {phrase} to proceed: ") != phrase:
        raise SystemExit("Cancelled")
    # Refresh leaf nonce after the user's confirmation and ensure the same
    # target state is still present; never automatically retry activation.
    fresh = relay.status()
    if fresh["flags"] != state["flags"] or fresh["session"] != state["session"] or fresh["length"] != state["length"]:
        raise RuntimeError("TapIQ state changed; inspect status")
    mac = leaf_mac(leaf_key, op, bytes.fromhex(fresh["nonce"]), session, len(image), digest)
    relay.exchange(op, session, data=mac, retry=False)
    print("Operation acknowledged; inspect status to verify resulting state.")

if __name__ == "__main__":
    try:
        main()
    except (ValueError, RuntimeError, OSError) as exc:
        raise SystemExit(str(exc))
