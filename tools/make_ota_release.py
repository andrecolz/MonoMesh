#!/usr/bin/env python3
"""Package a signed MonoMesh OTA release and its USB migration bundle."""

import argparse
import hashlib
from pathlib import Path
import re
import subprocess
import sys
from zipfile import ZIP_DEFLATED, ZipFile

from make_factory_bin import load_ota_build


ROOT = Path(__file__).resolve().parent.parent
TARGET = "monomesh-paper-mono-ota-v1"
FIRMWARE = "monomesh-paper-mono.bin"
MANIFEST = "monomesh-ota.txt"
MIGRATION = "MonoMesh-USB-migration.zip"


def package(tag, build_dir, output, key):
    header = (ROOT / "src/firmware_version.h").read_text()
    version = re.search(r'MONOMESH_VERSION\s*=\s*"([^"\n]+)"', header).group(1)
    if (not re.fullmatch(r"(?:0|[1-9][0-9]{0,4})(?:\.(?:0|[1-9][0-9]{0,4})){2}", version)
            or any(int(part) > 65535 for part in version.split(".")) or tag != f"v{version}"):
        raise ValueError(f"release tag must match the firmware version v{version}")

    bootloader, partitions, firmware = load_ota_build(build_dir)
    public_key = subprocess.check_output(["openssl", "pkey", "-in", str(key), "-pubout"])
    if public_key != (ROOT / "tools/ota_public_key.pem").read_bytes():
        raise ValueError("private signing key does not match the public key embedded in the firmware")
    if public_key not in firmware or version.encode("ascii") + b"\0" not in firmware:
        raise ValueError("rebuild the firmware with the configured OTA key and version")
    digest = hashlib.sha256(firmware).hexdigest()
    payload = f"{TARGET}\n{version}\n{len(firmware)}\n{digest}\n".encode("ascii")
    signature = subprocess.check_output(["openssl", "dgst", "-sha256", "-sign", str(key)], input=payload)

    output.mkdir(parents=True, exist_ok=True)
    (output / FIRMWARE).write_bytes(firmware)
    (output / MANIFEST).write_bytes(payload + signature.hex().encode("ascii") + b"\n")
    with ZipFile(output / MIGRATION, "w", ZIP_DEFLATED) as archive:
        archive.writestr("bootloader.bin", bootloader)
        archive.writestr("partitions.bin", partitions)
        archive.writestr("firmware.bin", firmware)
        for name in ("migrate_ota.py", "make_factory_bin.py"):
            archive.write(ROOT / "tools" / name, name)
    print(f"Packaged {tag} in {output}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--key", type=Path, required=True)
    parser.add_argument("--build-dir", type=Path, default=ROOT / ".pio/build/m5paper-mono")
    parser.add_argument("--output", type=Path, default=ROOT / "dist/ota")
    args = parser.parse_args()
    try:
        package(args.tag, args.build_dir, args.output, args.key)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"error: {error}\n")


if __name__ == "__main__":
    sys.exit(main())
