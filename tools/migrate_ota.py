#!/usr/bin/env python3
"""Migrate an existing Paper Mono to the MonoMesh OTA flash layout over USB."""

import argparse
import binascii
from contextlib import ExitStack
import hashlib
import os
from pathlib import Path
import struct
import sys
import tempfile

from make_factory_bin import (
    APP_OFFSET, BOOTLOADER_OFFSET, LEGACY_LAYOUT, NVS, OTA_DATA_OFFSET, OTA_DATA_SIZE,
    OTA_LAYOUT, PARTITION_OFFSET, PHY, SECTOR_SIZE, SPIFFS, load_ota_build, parse_partitions,
)


PROTECTED = (NVS, PHY, SPIFFS)


def read_region(device, offset, size):
    data = device.read_flash(offset, size)
    if len(data) != size:
        raise ValueError(f"short flash read at {offset:#x}")
    return data


def backup(path, data):
    if path.exists():
        if path.read_bytes() != data:
            raise ValueError(f"{path} differs from this device. Choose a new backup directory.")
    else:
        with os.fdopen(os.open(path, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600), "wb") as output:
            output.write(data)
            output.flush()
            os.fsync(output.fileno())


def write_images(device, *pairs):
    from esptool.cmds import write_flash

    # Keep the existing RAM stub and serial connection for both write stages.
    with ExitStack() as files:
        images = [(offset, files.enter_context(open(path, "rb")))
                  for offset, path in zip(pairs[::2], pairs[1::2])]
        write_flash(device, argparse.Namespace(
            addr_filename=images, compress=True, no_compress=False, no_stub=False,
            force=False, encrypt=False, encrypt_files=None, erase_all=False,
            flash_mode="keep", flash_freq="keep", flash_size="keep",
        ))


def reboot_device(device):
    if device.uses_usb_jtag_serial():
        # Toggling RTS on the Paper Mono can select USB download mode again.
        # Clear the ROM's forced download flag before resetting the chip.
        device.write_reg(device.RTC_CNTL_OPTION1_REG, 0, device.RTC_CNTL_FORCE_DOWNLOAD_BOOT_MASK)
        device.watchdog_reset()
    else:
        device.hard_reset()


def recover_ota(device, build, write_flash):
    table = read_region(device, PARTITION_OFFSET, SECTOR_SIZE)
    if parse_partitions(table) != OTA_LAYOUT:
        raise ValueError("USB OTA recovery requires the MonoMesh OTA partition layout")

    metadata = read_region(device, OTA_DATA_OFFSET, OTA_DATA_SIZE)
    records = []
    for offset in (0, SECTOR_SIZE):
        seq, _, state, crc = struct.unpack_from("<I20sII", metadata, offset)
        if 0 < seq < 0xffffffff and state in (0, 1, 2, 0xffffffff):
            if binascii.crc32(metadata[offset:offset + 4], 0xffffffff) == crc:
                records.append((seq, state, offset))
    if not records:
        raise ValueError("could not find the existing OTA boot selection")
    seq, state, active_record = max(records, key=lambda record: record[0])
    if state in (0, 1) or seq == 0xfffffffe:
        raise ValueError("boot the current firmware successfully before starting USB OTA recovery")

    slots = sorted((entry for entry in OTA_LAYOUT if entry[1] == 0), key=lambda entry: entry[2])
    active = slots[(seq - 1) % len(slots)]
    inactive = slots[seq % len(slots)]
    header = read_region(device, active[3], 24)
    if header[0] != 0xe9 or struct.unpack_from("<H", header, 12)[0] != 9:
        raise ValueError("existing OTA selection does not point to an ESP32-S3 application")

    application = build[2]
    digest = hashlib.md5(application).hexdigest()
    protected = (*PROTECTED, active)
    before = {label: device.flash_md5sum(offset, size) for label, _, _, offset, size in protected}
    with tempfile.TemporaryDirectory(prefix="monomesh-ota-recover-") as temp:
        firmware = Path(temp) / "firmware.bin"
        firmware.write_bytes(application)
        write_flash(inactive[3], str(firmware))
        if device.flash_md5sum(inactive[3], len(application)) != digest:
            raise ValueError("new OTA slot failed readback")
        for label, _, _, offset, size in protected:
            if device.flash_md5sum(offset, size) != before[label]:
                raise ValueError(f"{label} changed during OTA recovery")

        # Set the new image to NEW. The bootloader keeps the other valid record
        # and can return to it if the new firmware fails its startup checks.
        previous = metadata[active_record:active_record + SECTOR_SIZE]
        next_record = SECTOR_SIZE - active_record
        next_seq = struct.pack("<I", seq + 1)
        new_data = next_seq + b"\xff" * 20 + struct.pack("<II", 0, binascii.crc32(next_seq, 0xffffffff))
        selection = Path(temp) / "otadata.bin"
        selection.write_bytes(new_data.ljust(SECTOR_SIZE, b"\xff"))
        write_flash(OTA_DATA_OFFSET + next_record, str(selection))
        if (read_region(device, OTA_DATA_OFFSET + next_record, SECTOR_SIZE) != selection.read_bytes() or
                read_region(device, OTA_DATA_OFFSET + active_record, SECTOR_SIZE) != previous):
            raise ValueError("OTA selection failed readback")
    print(f"OTA recovery verified. The new firmware will boot from {inactive[0]}.")


def migrate(device, directory, build, write_flash):
    bootloader, partitions, application = build
    original_table = read_region(device, PARTITION_OFFSET, SECTOR_SIZE)
    try:
        layout = parse_partitions(original_table)
    except ValueError:
        layout = None
    if layout == OTA_LAYOUT:
        print("This device already has the MonoMesh OTA layout.")
        return
    if layout is not None and layout != LEGACY_LAYOUT:
        raise ValueError("unrecognized partition layout; flash remains unchanged")

    saved_table = directory / "partitions-original.bin"
    protected = {label: read_region(device, offset, size) for label, _, _, offset, size in PROTECTED}
    if layout == LEGACY_LAYOUT:
        directory.mkdir(mode=0o700, parents=True, exist_ok=True)
        for name, data in protected.items():
            backup(directory / f"{name}.bin", data)
        # Write this last so its presence identifies a complete backup for a retry.
        backup(saved_table, original_table)
        print(f"Saved private flash backup in {directory}")
    else:
        # A power loss during the final table write can leave an invalid MD5.
        # Only resume with a matching backup from this exact device and layout.
        if not saved_table.is_file() or parse_partitions(saved_table.read_bytes()) != LEGACY_LAYOUT:
            raise ValueError("invalid partition table and no backup for this device; flash remains unchanged")
        for name, data in protected.items():
            if (directory / f"{name}.bin").read_bytes() != data:
                raise ValueError("flash data differs from the migration backup; flash remains unchanged")
        print(f"Resuming an interrupted migration using {directory}")

    with tempfile.TemporaryDirectory(prefix="monomesh-ota-") as temp:
        folder = Path(temp)

        def image(name, data):
            path = folder / name
            path.write_bytes(data)
            return str(path)

        # Write the verified app and clear the new OTA selection before committing the new table.
        # Each write starts on a sector boundary and fits entirely outside the protected regions.
        write_flash(BOOTLOADER_OFFSET, image("bootloader.bin", bootloader),
                    APP_OFFSET, image("firmware.bin", application),
                    OTA_DATA_OFFSET, image("otadata.bin", b"\xff" * OTA_DATA_SIZE))
        write_flash(PARTITION_OFFSET, image("partitions.bin", partitions))
        if parse_partitions(read_region(device, PARTITION_OFFSET, SECTOR_SIZE)) != OTA_LAYOUT:
            raise ValueError("new partition table failed readback")

    for label, _, _, offset, size in PROTECTED:
        if read_region(device, offset, size) != protected[label]:
            raise ValueError(f"{label} changed during migration. The original data is in {directory}.")
    print("Migration verified. NVS, PHY and SPIFFS match their backups byte for byte.")


def main():
    root = Path(__file__).resolve().parent.parent
    bundled = Path(__file__).resolve().parent / "firmware.bin"
    default_build = bundled.parent if bundled.is_file() else root / ".pio/build/m5paper-mono"
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="USB serial device, for example /dev/ttyACM0 or COM4")
    parser.add_argument("--build-dir", type=Path, default=default_build)
    parser.add_argument("--backup-dir", type=Path, default=Path.cwd(), help="parent folder for the device backup")
    parser.add_argument("--baud", type=int, default=460800)
    parser.add_argument("--recover-ota", action="store_true", help="install into the inactive slot of an existing OTA layout")
    args = parser.parse_args()

    try:
        import esptool
        from esptool.cmds import detect_chip, detect_flash_size
    except ImportError:
        parser.exit(1, "Install the USB tooling with python -m pip install esptool==4.9.0\n")

    device = None
    try:
        build = load_ota_build(args.build_dir)
        device = detect_chip(args.port, connect_mode="no_reset")
        if device.CHIP_NAME != "ESP32-S3" or device.secure_download_mode:
            raise ValueError("expected a Paper Mono with an ESP32-S3 in normal download mode")
        if device.get_secure_boot_enabled() or device.get_flash_encryption_enabled():
            raise ValueError("secure boot or flash encryption is enabled; this migration requires stock flash settings")
        device = device.run_stub()
        if detect_flash_size(device) != "16MB":
            raise ValueError("expected a 16 MB flash chip")
        device.flash_set_parameters(16 * 1024 * 1024)
        mac = bytes(device.read_mac()).hex()
        directory = args.backup_dir / f"monomesh-backup-{mac}"
        device.change_baud(args.baud)

        def write_flash(*pairs):
            write_images(device, *pairs)

        if args.recover_ota:
            recover_ota(device, build, write_flash)
        else:
            migrate(device, directory, build, write_flash)
        reboot_device(device)
    except (OSError, ValueError, esptool.FatalError) as error:
        parser.exit(1, f"error: {error}\n")
    finally:
        if device is not None:
            device._port.close()


if __name__ == "__main__":
    sys.exit(main())
