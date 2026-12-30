"""Check the two linked PaperMono images after a PlatformIO build."""
from pathlib import Path
import subprocess
import tempfile

from elftools.elf.elffile import ELFFile
from make_factory_bin import load_ota_build
from make_ota_release import (check_profile, FIRMWARE, MANIFEST, LITE_FIRMWARE,
                              LITE_MANIFEST, ROOT)

COMMON = ("Firmware update", "STORAGE & INFO", "DATE & TIME", "BLUETOOTH", "WI-FI")
RADIO = ("SX1262", "ADS-B", "meshRadio", "Meshtastic", "Apply mesh time?",
         "Mesh time sync", "Radio counters", "Last RX / TX", "TX channel",
         "Clear chat history", "Clear discovered nodes", "CLOCK+RX", "DIRECT MSG",
         "LED notifications", "/monomesh/messages.csv", "/monomesh/nodes.csv")
RADIO_SYMBOLS = ("MeshService", "AdsbService", "ViewAdsb", "ViewNodes", "ViewChat",
                 "SX1262", "RadioLib", "syncRtcFromUnix", "drawRadioActivityIcon",
                 "exitAdsbView", "loadChatMessages", "saveNodes", "sodium_init")


def check(lite):
    env = "m5paper-mono-lite" if lite else "m5paper-mono"
    build = ROOT / ".pio/build" / env
    _, _, firmware = load_ota_build(build)
    check_profile(firmware, lite)
    with (build / "firmware.elf").open("rb") as stream:
        symbols = ELFFile(stream).get_section_by_name(".strtab").data()
    for data, labels, expected in (
        (firmware, COMMON, True),
        (firmware, RADIO + (FIRMWARE, MANIFEST), not lite),
        (firmware, ("deviceLite1", LITE_FIRMWARE, LITE_MANIFEST), lite),
        (symbols, RADIO_SYMBOLS, not lite),
        (symbols, ("ViewNotes", "ViewMap", "ViewCalc", "ViewAlarm", "ViewMic",
                   "ViewSettings", "SettingsService", "ConnectivityService"), True),
    ):
        for label in labels:
            if (label.encode() in data) != expected:
                raise ValueError(f"{env}: {'missing' if expected else 'unexpected'} {label}")

    with tempfile.TemporaryDirectory() as temp:
        exe = Path(temp) / "test_profiles"
        subprocess.run(["c++", "-std=c++11", "-Wall", "-Wextra", "-Werror",
                        f"-DMONOMESH_HAS_LORA={int(not lite)}",
                        f"-DMONOMESH_HAS_NFC={int(not lite)}",
                        ROOT / "tools/tests/test_profiles.cpp", "-o", exe], check=True)
        subprocess.run([exe], check=True)
    print(f"{env}: app catalogue, saved shortcuts, power modes, linked features and OTA target OK")


if __name__ == "__main__":
    check(False)
    check(True)
