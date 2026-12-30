#!/usr/bin/env python3
"""Package a signed MonoMesh OTA release and its USB migration bundle."""

import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from zipfile import ZIP_DEFLATED, ZipFile

from make_factory_bin import load_ota_build


ROOT = Path(__file__).resolve().parent.parent
TARGET = "monomesh-paper-mono-ota-v1"
FIRMWARE = "monomesh-paper-mono.bin"
MANIFEST = "monomesh-ota.txt"
MIGRATION = "MonoMesh-USB-migration.zip"

LITE_TARGET = "monomesh-paper-mono-lite-ota-v1"
LITE_FIRMWARE = "monomesh-paper-mono-lite.bin"
LITE_MANIFEST = "monomesh-lite-ota.txt"
LITE_MIGRATION = "MonoMesh-Lite-USB-migration.zip"


def check_profile(firmware, lite):
    target, other = (LITE_TARGET, TARGET) if lite else (TARGET, LITE_TARGET)
    if target.encode() + b"\0" not in firmware or other.encode() + b"\0" in firmware:
        raise ValueError(f"expected firmware for {target}, check --lite and --build-dir")
    return target


def publish_internal(feed, tag, firmware, manifest, lite=False):
    binary = feed / "download" / tag / (LITE_FIRMWARE if lite else FIRMWARE)
    latest = feed / "latest" / "download" / (LITE_MANIFEST if lite else MANIFEST)
    for path, data in ((binary, firmware), (latest, manifest)):
        path.parent.mkdir(parents=True, exist_ok=True)
        temp_path = None
        try:
            with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as staged:
                temp_path = Path(staged.name)
                staged.write(data)
            if path == binary:
                try:
                    os.link(temp_path, binary)
                except FileExistsError:
                    if binary.read_bytes() != firmware:
                        raise ValueError(f"{tag} already has a different binary in this feed. Bump the test version.")
            else:
                os.replace(temp_path, path)
        finally:
            if temp_path is not None:
                temp_path.unlink(missing_ok=True)


def write_usb_bundle(output, bootloader, partitions, firmware, lite):
    check_profile(firmware, lite)
    with ZipFile(output / (LITE_MIGRATION if lite else MIGRATION), "w", ZIP_DEFLATED) as archive:
        archive.writestr("bootloader.bin", bootloader)
        archive.writestr("partitions.bin", partitions)
        archive.writestr("firmware.bin", firmware)
        for name in ("migrate_ota.py", "make_factory_bin.py"):
            archive.write(ROOT / "tools" / name, name)


def package(tag, build_dir, output, key, internal_feed=None, lite=False):
    header = (ROOT / "src/firmware_version.h").read_text()
    version = re.search(r'MONOMESH_VERSION\s*=\s*"([^"\n]+)"', header).group(1)
    if (not re.fullmatch(r"(?:0|[1-9][0-9]{0,4})(?:\.(?:0|[1-9][0-9]{0,4})){2}", version)
            or any(int(part) > 65535 for part in version.split(".")) or tag != f"v{version}"):
        raise ValueError(f"release tag must match the firmware version v{version}")

    bootloader, partitions, firmware = load_ota_build(build_dir)
    target = check_profile(firmware, lite)
    public_key = subprocess.check_output(["openssl", "pkey", "-in", str(key), "-pubout"])
    if public_key != (ROOT / "tools/ota_public_key.pem").read_bytes():
        raise ValueError("private signing key does not match the public key embedded in the firmware")
    if public_key not in firmware or version.encode("ascii") + b"\0" not in firmware:
        raise ValueError("rebuild the firmware with the configured OTA key and version")
    digest = hashlib.sha256(firmware).hexdigest()
    payload = f"{target}\n{version}\n{len(firmware)}\n{digest}\n".encode("ascii")
    signature = subprocess.check_output(["openssl", "dgst", "-sha256", "-sign", str(key)], input=payload)
    manifest = payload + signature.hex().encode("ascii") + b"\n"

    output.mkdir(parents=True, exist_ok=True)
    (output / (LITE_FIRMWARE if lite else FIRMWARE)).write_bytes(firmware)
    (output / (LITE_MANIFEST if lite else MANIFEST)).write_bytes(manifest)
    write_usb_bundle(output, bootloader, partitions, firmware, lite)
    if internal_feed is not None:
        publish_internal(internal_feed, tag, firmware, manifest, lite)
    print(f"Packaged {tag} in {output}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--key", type=Path, required=True)
    parser.add_argument("--lite", action="store_true", help="package the PaperMono Lite build")
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--output", type=Path, default=ROOT / "dist/ota")
    parser.add_argument("--internal-feed", type=Path, help="directory served by the internal OTA host")
    args = parser.parse_args()
    try:
        env = "m5paper-mono-lite" if args.lite else "m5paper-mono"
        build = args.build_dir or ROOT / ".pio/build" / env
        package(args.tag, build, args.output, args.key, args.internal_feed, args.lite)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"error: {error}\n")


if __name__ == "__main__":
    sys.exit(main())
