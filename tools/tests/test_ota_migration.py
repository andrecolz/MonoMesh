import hashlib
from pathlib import Path
import struct
import sys
import tempfile
from types import ModuleType
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from make_factory_bin import (  # noqa: E402
    APP_OFFSET, BOOTLOADER_OFFSET, LEGACY_LAYOUT, OTA_DATA_OFFSET, OTA_LAYOUT,
    PARTITION_OFFSET, SECTOR_SIZE, parse_partitions,
)
from migrate_ota import PROTECTED, migrate, reboot_device, write_images  # noqa: E402


def partition_table(entries):
    data = b"".join(struct.pack("<HBBII16sI", 0x50AA, kind, subtype, offset, size, label.encode(), 0)
                    for label, kind, subtype, offset, size in entries)
    checksum = b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(data).digest()
    return (data + checksum).ljust(SECTOR_SIZE, b"\xff")


class FakeDevice:
    def __init__(self):
        self.flash = bytearray(b"\xff" * (16 * 1024 * 1024))
        self.flash[PARTITION_OFFSET:PARTITION_OFFSET + SECTOR_SIZE] = partition_table(LEGACY_LAYOUT)
        for index, (_, _, _, offset, size) in enumerate(PROTECTED):
            self.flash[offset:offset + size] = bytes([index + 1]) * size
        self.writes = []

    def read_flash(self, offset, size):
        return bytes(self.flash[offset:offset + size])

    def write(self, *pairs):
        for offset, path in zip(pairs[::2], pairs[1::2]):
            self.writes.append(offset)
            data = Path(path).read_bytes()
            length = (len(data) + SECTOR_SIZE - 1) // SECTOR_SIZE * SECTOR_SIZE
            self.flash[offset:offset + length] = data.ljust(length, b"\xff")


class MigrationTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.backup = Path(self.temp.name) / "backup"
        self.device = FakeDevice()
        self.build = b"bootloader", partition_table(OTA_LAYOUT), b"firmware"

    def test_preserves_protected_sectors_and_commits_table_last(self):
        migrate(self.device, self.backup, self.build, self.device.write)
        self.assertEqual(self.device.writes, [BOOTLOADER_OFFSET, APP_OFFSET, OTA_DATA_OFFSET, PARTITION_OFFSET])
        for label, _, _, offset, size in PROTECTED:
            self.assertEqual(self.device.read_flash(offset, size), (self.backup / f"{label}.bin").read_bytes())
        self.assertEqual(parse_partitions(self.device.read_flash(PARTITION_OFFSET, SECTOR_SIZE)), OTA_LAYOUT)
        migrate(self.device, self.backup, self.build, self.device.write)
        self.assertEqual(len(self.device.writes), 4)

    def test_refuses_foreign_layout_without_writing(self):
        foreign = partition_table(LEGACY_LAYOUT[:-1])
        self.device.flash[PARTITION_OFFSET:PARTITION_OFFSET + SECTOR_SIZE] = foreign
        with self.assertRaisesRegex(ValueError, "unrecognized partition layout"):
            migrate(self.device, self.backup, self.build, self.device.write)
        self.assertEqual(self.device.writes, [])

    def test_can_resume_an_interrupted_partition_table_write(self):
        def interrupt(*pairs):
            if pairs[0] == PARTITION_OFFSET:
                self.device.flash[PARTITION_OFFSET] = 0xff
                raise OSError("USB disconnected")
            self.device.write(*pairs)

        with self.assertRaises(OSError):
            migrate(self.device, self.backup, self.build, interrupt)
        with self.assertRaisesRegex(ValueError, "no backup"):
            migrate(self.device, self.backup / "missing", self.build, self.device.write)
        migrate(self.device, self.backup, self.build, self.device.write)
        self.assertEqual(parse_partitions(self.device.read_flash(PARTITION_OFFSET, SECTOR_SIZE)), OTA_LAYOUT)

    def test_write_reuses_the_existing_flasher_without_erasing_all(self):
        image = Path(self.temp.name) / "firmware.bin"
        image.write_bytes(b"firmware")
        calls = []

        def write_flash(device, options):
            self.assertIs(device, self.device)
            self.assertFalse(options.erase_all)
            self.assertFalse(options.no_stub)
            calls.extend((offset, source.read()) for offset, source in options.addr_filename)

        cmds = ModuleType("esptool.cmds")
        cmds.write_flash = write_flash
        with patch.dict(sys.modules, {"esptool.cmds": cmds}):
            write_images(self.device, APP_OFFSET, image)
        self.assertEqual(calls, [(APP_OFFSET, b"firmware")])

    def test_native_usb_reboots_out_of_download_mode(self):
        device = Mock(RTC_CNTL_OPTION1_REG=0x6000812c, RTC_CNTL_FORCE_DOWNLOAD_BOOT_MASK=1)
        device.uses_usb_jtag_serial.return_value = True
        reboot_device(device)
        device.write_reg.assert_called_once_with(device.RTC_CNTL_OPTION1_REG, 0, 1)
        device.watchdog_reset.assert_called_once_with()
        device.hard_reset.assert_not_called()


if __name__ == "__main__":
    unittest.main()
