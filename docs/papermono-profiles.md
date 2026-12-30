# PaperMono hardware profiles

Use the model printed on the device when choosing a USB image. Both boards
have the same ESP32-S3 and flash size. USB detection alone cannot distinguish
them. A factory install overwrites NVS. For an existing installation use the
[update or recovery procedure](../README.md#firmware-updates) for that model.

| Model | PlatformIO environment | Signed manifest | Application |
| --- | --- | --- | --- |
| PaperMono | `m5paper-mono` | `monomesh-ota.txt` | `monomesh-paper-mono.bin` |
| PaperMono Lite | `m5paper-mono-lite` | `monomesh-lite-ota.txt` | `monomesh-paper-mono-lite.bin` |

Both targets use the same partition layout. The release tool checks the
embedded target before signing. An OTA client rejects a signed manifest for
the other model. The first boot checks the common peripherals on both boards
and requires a working radio on standard when requested.

The standard build keeps the existing NVS and SD settings formats. It starts
the SX1262 when enabled. A failed start leaves the rest of the UI available,
shows **RF !** in the quick menu and allows a retry with that button. Turning
the radio off intentionally leaves chat history and nodes available.

Lite starts in Notes. It stores device preferences under `deviceLite1` in
NVS and leaves standard settings, nodes and chat files on the card alone.
The shortcut file uses stable view IDs. An invalid list or a list containing
unavailable apps falls back to the profile defaults. Lite keeps plain standby
with button polling and the clock with minute-aligned sleep. The map shows
center coordinates and attribution. The crosshair finds local map coverage.

## Checks before release

Build both profiles and run `python3 tools/check_profiles.py` in the
PlatformIO environment. This checks the actual application images and ELF
symbols and runs native tests of the drawer, saved shortcuts and power modes.
Run `python3 -m unittest discover -s tools/tests` for the map and OTA tools.

## On-device checklist

- On both devices, cold boot with and without microSD. Test touch, rotation,
  physical buttons, Wi-Fi, Bluetooth keyboard, notes, calculator, microphone,
  offline map pan/zoom and alarm playback. Check the drawer in both orientations.
- Change brightness, timezone, clock orientation and bottom bar visibility.
  Reboot and confirm persistence. Test standby, clock, button wake, a scheduled
  alarm and SD remount. Check the firmware page from Storage & Info.
- On standard, confirm preserved identity, channels, messages and node data.
  Send and receive, check counters, unread badge and map markers. Toggle LoRa,
  switch to ADS-B and back, then verify reception after clock and Clock+RX.
- On Lite, try a card with standard shortcuts. Verify six working drawer entries,
  five Settings categories and five Storage & Info rows. Check the quick menu
  gear and screen refresh, no RX/TX badge, and only Power Off, Standby and Clock.
  Verify that existing chat, node and configuration files remain unchanged.
- For a signed test release on each model, check that the correct manifest is
  selected and the update is confirmed after restart. Measure free heap,
  PSRAM and standby current on hardware before making battery-life claims.
