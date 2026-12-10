#!/usr/bin/env python3
"""Compose the single factory image burned at 0x0 in production.

Layout for a fresh installation:

    0x00000  bootloader.bin
    0x08000  partitions.bin
    0x10000  firmware.bin
    0x610000 erased OTA boot metadata

The padding covers NVS and PHY. Use migrate_ota.py for existing installations.

The image header at 0x0 declares the flash mode used by the ROM to boot and it
*MUST* be DIO (byte 2 == 0x02). With QIO the ESP32-S3 ROM cannot read the flash
back: the boot stops right after the first `load:` line with `ets_loader.c 78`
and the chip watchdog-resets forever (TG0WDT_SYS_RST). That is the reason the
manufacturer rejected the v1.0b factory image. `pio run -t upload` never shows
the problem because PlatformIO normalises qio to dio in the images it creates;
only a hand-made merge stamped QIO into the header.

This script fails loudly instead of producing such an image, and checks that
the appended SHA-256 of every image is still valid and that the application
fits in the first OTA slot.

Usage:
    python3 tools/make_factory_bin.py -o dist/MonoMesh.factory.bin

Options:
    --build-dir DIR   PlatformIO build directory (default:
                      .pio/build/m5paper-mono next to this script)
"""

import argparse
import hashlib
import pathlib
import struct
import sys

IMAGE_MAGIC = 0xE9
PARTITION_MAGIC = 0x50AA
HEADER_LEN = 24
HASH_LEN = 32
ERASED = 0xFF
DIO = 0x02
FLASH_MODES = {0x00: "QIO", 0x01: "QOUT", 0x02: "DIO", 0x03: "DOUT"}

BOOTLOADER_OFFSET = 0x0
PARTITION_OFFSET = 0x8000
APP_OFFSET = 0x10000
SECTOR_SIZE = 0x1000
OTA_DATA_OFFSET = 0x610000
OTA_DATA_SIZE = 0x2000
OTA_SLOT_SIZE = 0x600000

NVS = ("nvs", 1, 2, 0x9000, 0x6000)
PHY = ("phy_init", 1, 1, 0xf000, 0x1000)
SPIFFS = ("spiffs", 1, 0x82, 0xe10000, 0x1e0000)
LEGACY_LAYOUT = [NVS, PHY, ("factory", 0, 0, APP_OFFSET, 0xe00000), SPIFFS]
OTA_LAYOUT = [
    NVS, PHY, ("ota_0", 0, 0x10, APP_OFFSET, OTA_SLOT_SIZE),
    ("otadata", 1, 0, OTA_DATA_OFFSET, OTA_DATA_SIZE),
    ("ota_1", 0, 0x11, 0x620000, OTA_SLOT_SIZE), SPIFFS,
]


def die(message):
    sys.exit("error: %s" % message)


def parse_image(name, data):
    """Validate an ESP32 image, return (image length, flash mode, hash ok).

    The file produced by elf2image is the image followed, when `hash_appended`
    is set, by a 32-byte SHA-256 computed over everything before it (segment
    data plus the alignment padding, which is not part of the parsed segments).
    """
    if len(data) < HEADER_LEN or data[0] != IMAGE_MAGIC:
        die("%s: not an ESP32 image (magic 0x%02X)" % (name, data[0] if data else 0))

    mode = data[2]
    segments = data[1]
    pos = HEADER_LEN
    for index in range(segments):
        if pos + 8 > len(data):
            die("%s: truncated segment %d header" % (name, index))
        _addr, size = struct.unpack_from("<II", data, pos)
        pos += 8 + size
        if pos > len(data):
            die("%s: segment %d overruns the file" % (name, index))

    hash_ok = None
    if data[23] & 0x01:
        if pos > len(data) - HASH_LEN:
            die("%s: segment data overlaps the appended SHA-256" % name)
        hash_ok = hashlib.sha256(data[:-HASH_LEN]).digest() == data[-HASH_LEN:]
    return len(data), mode, hash_ok


def parse_partitions(data):
    """Read an ESP-IDF partition table and validate its MD5 before using addresses."""
    entries = []
    for pos in range(0, len(data) - 31, 32):
        if data[pos:pos + 16] == b"\xeb\xeb" + b"\xff" * 14:
            if hashlib.md5(data[:pos]).digest() == data[pos + 16:pos + 32]:
                return entries
            break
        magic, ptype, subtype, offset, size = struct.unpack_from("<HBBII", data, pos)
        if magic != PARTITION_MAGIC:
            break
        label = data[pos + 12:pos + 28].split(b"\x00")[0].decode("ascii", "replace")
        entries.append((label, ptype, subtype, offset, size))
    raise ValueError("partition table has no valid MD5 record")


def pad_to(data, size, name):
    if len(data) > size:
        die("%s does not fit below 0x%X (%d bytes)" % (name, size, len(data)))
    return data + bytes([ERASED]) * (size - len(data))


def load_ota_build(build_dir):
    bootloader = (build_dir / "bootloader.bin").read_bytes()
    partitions = (build_dir / "partitions.bin").read_bytes()
    application = (build_dir / "firmware.bin").read_bytes()
    for name, image, limit in (("bootloader", bootloader, PARTITION_OFFSET),
                               ("application", application, OTA_SLOT_SIZE)):
        size, mode, hash_ok = parse_image(name, image)
        if mode != DIO:
            raise ValueError(f"{name} flash mode is {FLASH_MODES.get(mode, hex(mode))}, expected DIO")
        if struct.unpack_from("<H", image, 12)[0] != 9:
            raise ValueError(f"{name} is not an ESP32-S3 image")
        if not hash_ok or size > limit:
            raise ValueError(f"{name} has an invalid SHA-256 or exceeds its flash region")
    if len(partitions) > SECTOR_SIZE or parse_partitions(partitions) != OTA_LAYOUT:
        raise ValueError("unexpected OTA partition layout")
    return bootloader, partitions, application

def main():
    root = pathlib.Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description="Build the 0x0 factory image")
    parser.add_argument("--build-dir", type=pathlib.Path, default=root / ".pio/build/m5paper-mono")
    parser.add_argument("-o", "--output", type=pathlib.Path, default=root / "dist/MonoMesh.factory.bin")
    args = parser.parse_args()
    try:
        bootloader, partitions, application = load_ota_build(args.build_dir)
    except (OSError, ValueError) as error:
        die(error)

    # Clear OTA selection even if a factory image is applied after an OTA.
    image = pad_to(
        pad_to(bootloader, PARTITION_OFFSET, "bootloader")
        + pad_to(partitions, APP_OFFSET - PARTITION_OFFSET, "partition table")
        + application,
        OTA_DATA_OFFSET + OTA_DATA_SIZE, "factory image",
    )

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(image)
    digest = hashlib.sha256(image).hexdigest()
    print(f"factory bin {args.output}: {len(image)} B, header mode=DIO, sha256={digest}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
