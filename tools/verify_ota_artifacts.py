#!/usr/bin/env python3
"""Read-only CIQ research OTA artifact checks. Does not flash or approve migration."""
import argparse
import hashlib
import struct
from pathlib import Path

ENTRY = struct.Struct("<HBBII16sI")
# name, type, subtype, offset, size, flags
COMMON = (
    ("nvs", 1, 2, 0x9000, 0x6000, 0),
    ("phy_init", 1, 1, 0xf000, 0x1000, 0),
)
LAYOUTS = {
    "s3": (0x1000000, COMMON + (
        ("ota_0", 0, 0x10, 0x10000, 0x400000, 0),
        ("ota_1", 0, 0x11, 0x410000, 0x400000, 0),
        ("iq_events", 1, 2, 0x810000, 0x100000, 0),
        ("iq_spool", 1, 0x40, 0x910000, 0x600000, 0),
        ("otadata", 1, 0, 0xfd0000, 0x2000, 0),
    )),
    "c6": (0x400000, COMMON + (
        ("ota_0", 0, 0x10, 0x10000, 0x160000, 0),
        ("zigbee", 1, 2, 0x210000, 0x80000, 0),
        ("otadata", 1, 0, 0x290000, 0x2000, 0),
        ("ota_1", 0, 0x11, 0x2a0000, 0x160000, 0),
    )),
}
CHIP_IDS = {"s3": 9, "c6": 13}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def parse_table(data):
    require(32 <= len(data) <= 0x1000 and len(data) % 32 == 0,
            "Invalid partition table length")
    records = []
    for pos in range(0, len(data), 32):
        block = data[pos:pos + 32]
        if block[:2] == b"\xeb\xeb":
            require(block[:16] == b"\xeb\xeb" + b"\xff" * 14,
                    "Invalid partition MD5 marker")
            require(hashlib.md5(data[:pos]).digest() == block[16:],
                    "Partition table MD5 mismatch")
            require(all(b == 255 for b in data[pos + 32:]),
                    "Unexpected data after partition MD5")
            return tuple(records)
        magic, kind, subtype, offset, size, label, flags = ENTRY.unpack(block)
        require(magic == 0x50aa, "Missing partition record or MD5")
        name = label.split(b"\0", 1)[0].decode("ascii")
        records.append((name, kind, subtype, offset, size, flags))
    raise ValueError("Partition table has no MD5 terminator")


def verify_layout(target, data):
    flash_size, expected = LAYOUTS[target]
    actual = parse_table(data)
    require(actual == expected, "Generated partition table differs from pinned research layout")
    end = 0x9000
    for name, kind, _, offset, size, _ in sorted(actual, key=lambda row: row[3]):
        alignment = 0x10000 if kind == 0 else 0x1000
        require(offset % alignment == 0 and size % 0x1000 == 0 and size > 0,
                "Unaligned partition: " + name)
        require(offset >= end and offset + size <= flash_size,
                "Overlap or out-of-flash partition: " + name)
        end = offset + size
    return min(r[4] for r in actual if r[1] == 0)


def verify_image(target, data, max_size, label):
    require(24 <= len(data) <= max_size, label + " is empty, truncated or exceeds slot")
    require(data[0] == 0xe9 and 1 <= data[1] <= 16,
            label + " has invalid ESP image header")
    require(struct.unpack_from("<H", data, 12)[0] == CHIP_IDS[target],
            label + " chip ID does not match target")
    # Full ESP image verification/signatures are NOT established by this check.


def verify_package(target, directory):
    slot = verify_layout(target, (directory / "partitions.bin").read_bytes())
    firmware = (directory / "firmware.bin").read_bytes()
    verify_image(target, firmware, slot, "Application")
    bootloader = (directory / "bootloader.bin").read_bytes()
    # The table starts at 0x8000; S3/C6 bootloaders are linked at flash offset 0.
    verify_image(target, bootloader, 0x8000, "Bootloader")
    initial = directory / "ota_data_initial.bin"
    if initial.exists():
        require(initial.stat().st_size == 0x2000, "Unexpected OTA data initializer length")
    print(f"{target}: partition binary MD5 and pinned layout PASS")
    print(f"{target}: firmware {len(firmware)} / {slot} bytes; headroom {slot - len(firmware)}")
    print(f"{target}: ESP image header/target and bootloader bounds PASS")
    print("READ-ONLY ARTIFACT CHECK ONLY: installed layout, image integrity, configuration,")
    print("rollback provisioning and bench tests still required. NOT approval to flash.")


def self_test():
    for target, (_, records) in LAYOUTS.items():
        entries = b"".join(ENTRY.pack(0x50aa, t, s, o, n, name.encode(), f)
                           for name, t, s, o, n, f in records)
        data = entries + b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(entries).digest()
        data += b"\xff" * (0xc00 - len(data))
        slot = verify_layout(target, data)
        image = bytearray(24)
        image[:2] = b"\xe9\x01"
        struct.pack_into("<H", image, 12, CHIP_IDS[target])
        verify_image(target, image, slot, "test")
        modified = bytearray(entries)
        modified[4] ^= 1
        changed = bytes(modified)
        changed += b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(changed).digest()
        wrong_chip = bytearray(image)
        struct.pack_into("<H", wrong_chip, 12, 0)
        bad_digest = bytearray(data)
        bad_digest[len(entries) + 16] ^= 1
        for fn in (
            lambda: verify_layout(target, changed),
            lambda: verify_layout(target, bad_digest),
            lambda: verify_layout(target, data[:32]),
            lambda: verify_layout(target, data[:-1] + b"\x00"),
            lambda: verify_image(target, wrong_chip, slot, "wrong chip"),
            lambda: verify_image(target, image, 23, "oversized"),
            lambda: verify_image(target, b"\xff" * 24, slot, "bad header"),
        ):
            try:
                fn()
            except ValueError:
                continue
            raise AssertionError("Malformed test vector unexpectedly accepted")
    print("OTA artifact verifier synthetic positive/negative tests PASS")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--target", choices=LAYOUTS)
    parser.add_argument("--directory", type=Path)
    args = parser.parse_args()
    if args.self_test:
        self_test()
    elif args.target and args.directory:
        verify_package(args.target, args.directory)
    else:
        parser.error("Specify --self-test or --target and --directory")


if __name__ == "__main__":
    main()
