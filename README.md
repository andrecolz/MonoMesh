# MonoMesh
[Install MonoMesh](#download-and-install) · [Features](#what-it-can-do) · [Offline maps](#offline-maps) · [Photo gallery](docs/images/README.md) · [Discussions](https://github.com/andrecolz/MonoMesh/discussions)

**An open-source multifunction firmware for M5Stack Paper Mono and Paper Mono Lite.**

LoRa messaging, offline maps, notes, Bluetooth keyboards, aircraft tracking and everyday tools on an e-paper display.

## Devices

| Feature | Paper Mono | Paper Mono Lite |
| :--- | :---: | :---: |
| Meshtastic chat | ✅ | — |
| Meshtastic nodes | ✅ | — |
| ADS-B aircraft tracking (experimental) | ✅ | — |
| Offline maps | ✅ | ✅ |
| Notes | ✅ | ✅ |
| Alarm | ✅ | ✅ |
| Calculator | ✅ | ✅ |
| Microphone | ✅ | ✅ |
| Automatic screen rotation (BMI270 IMU) | ✅ | ✅ |

**Latest release · [v1.4.0](https://github.com/andrecolz/MonoMesh/releases/tag/v1.4.0) · Paper Mono and Paper Mono Lite**

[Installation and update instructions for v1.4.0](https://github.com/andrecolz/MonoMesh/blob/v1.4.0/README.md#download-and-install)

## Download and install

Download the [v1.4.0 release](https://github.com/andrecolz/MonoMesh/releases/tag/v1.4.0) for your model or [build from source](#build-from-source).
The M5Burner instructions below apply to Paper Mono only.

### Install with M5Burner

Open the [Paper Mono firmware catalog in M5Burner](https://burner.m5stack.com/device/paper-mono)
and search for **MonoMesh**. Select the MonoMesh entry for Paper Mono and follow
M5Burner's installation prompts. Back up your device before flashing.

For the latest firmware and the migration package, see [GitHub Releases][release].

### Manual factory install

Check the model printed on the device before flashing. USB detection cannot
tell the models apart. See [hardware profiles and device checks](docs/papermono-profiles.md).

| Device | Factory image |
| --- | --- |
| Paper Mono | `MonoMesh.factory.bin` |
| Paper Mono Lite | `MonoMesh-Lite.factory.bin` |

1. Download the image for your device from the [release] or [build it from source](#build-from-source) if unavailable. Use the matching filename in the command below.
2. Connect your Paper Mono over USB. Install [esptool](https://docs.espressif.com/projects/esptool/en/latest/esp32s3/) and replace `PORT` in the command below with your device's serial port.

> [!WARNING]
> The factory image replaces the existing firmware and overwrites NVS settings.
> For an existing installation, use the [USB migration](#one-time-usb-migration-from-an-existing-installation) or [Wi-Fi update](#firmware-updates) to keep your data.

```bash
python3 -m pip install esptool
esptool --chip esp32s3 --port PORT write-flash 0x0 MonoMesh.factory.bin
```

### Build from source

Use PlatformIO, a host C++ compiler and Python with pyelftools. Run from the repository root:

```bash
pio run -e m5paper-mono -e m5paper-mono-lite
python3 tools/check_profiles.py
python3 tools/make_factory_bin.py -o dist/MonoMesh.factory.bin
python3 tools/make_factory_bin.py --build-dir .pio/build/m5paper-mono-lite -o dist/MonoMesh-Lite.factory.bin
```

The merged image is also available from successful [CI builds on `main`](https://github.com/andrecolz/MonoMesh/actions/workflows/ci.yml?query=branch%3Amain+is%3Asuccess).

## Firmware updates

On a Paper Mono with the OTA layout, connect to Wi-Fi and open **Settings →
Storage & Info → Firmware update**. Select **Check now**. If a newer
version is available, choose **Install update** and confirm on the touchscreen.
The device verifies the signed release manifest and firmware checksum, then
reopens the update screen and confirms installation after its startup checks.

### One-time USB migration from an existing installation

Extract `MonoMesh-USB-migration.zip` for standard or `MonoMesh-Lite-USB-migration.zip` for Lite from the [release], or build in this
checkout with the corresponding [build profile](#build-from-source). Connect the Paper Mono over USB, close
any serial monitor, and hold the side button for about two seconds. Release it
when the LED starts blinking to enter [download mode]. In the extracted
directory, run the commands below. From the checkout, use
`python3 tools/migrate_ota.py` instead. Replace `/dev/ttyACM0` with the device's
port, for example `COM4` on Windows.

```bash
python3 -m pip install esptool==4.9.0
python3 migrate_ota.py --port /dev/ttyACM0
```

The script checks the installed partition table, backs up NVS, PHY and SPIFFS,
and verifies that those regions are byte-for-byte identical after flashing.
It leaves the microSD alone. Keep the private `monomesh-backup-<device-id>`
directory until you have checked your settings and chat history. It contains
keys and saved Wi-Fi credentials. If the partition-table write is interrupted,
rerun with the same device and `--backup-dir` argument. Use the migration script for
the first OTA installation. The standard PlatformIO serial upload writes
Arduino's `boot_app0.bin` into MonoMesh's NVS region.

When using the repository scripts directly with a Lite, include
`--build-dir .pio/build/m5paper-mono-lite` for both migration and recovery.
The extracted bundles use their own files by default.

### USB recovery for a device that already has the OTA layout

If v1.3.0 or v1.3.1 reports **GitHub connection failed**, extract the migration
bundle from v1.3.2 or newer. With the device in USB download mode, run the
command below. The script writes the inactive slot and leaves the existing
firmware available for rollback.

```bash
python3 migrate_ota.py --port /dev/ttyACM0 --recover-ota
```

### Publishing a release

Set the version in `src/firmware_version.h`, write the notes in
`docs/releases/vMAJOR.MINOR.PATCH.md`, and push the matching tag. CI tests and
builds the release. When the repository has the `OTA_SIGNING_KEY` Actions
secret, CI also signs both manifests and publishes the assets. The secret must
match `tools/ota_public_key.pem`.

To keep the signing key local, use `tools/make_ota_release.py` with the matching
tag and PEM key. Run it once for standard and again with `--lite`. Attach
the six outputs and both factory images to the same GitHub release.
Each device checks its own signed manifest and downloads the corresponding
application from its versioned URL.

### Testing signed OTA builds on the local network

The `m5paper-mono-internal` build checks a local feed. Choose the address of the
computer serving the feed and keep the Paper Mono on the same trusted network.
Use the IP address or hostname reachable from the Paper Mono and keep the final
slash in the URL.

```bash
export MONOMESH_OTA_INTERNAL_URL=http://192.168.1.10:8080/
pio run -e m5paper-mono-internal
```

Install the first internal build over USB with the OTA recovery script and
`--build-dir .pio/build/m5paper-mono-internal`. For subsequent tests, increment
the version in `src/firmware_version.h` on your local test branch and rebuild.
Use the matching version for `--tag`, which labels the package without creating
a Git tag.

```bash
VERSION=$(awk -F'"' '/MONOMESH_VERSION =/ {print $2}' src/firmware_version.h)
python3 tools/make_ota_release.py --tag "v$VERSION" \
  --key ~/.config/monomesh/ota-signing-key.pem \
  --build-dir .pio/build/m5paper-mono-internal \
  --output dist/ota-internal --internal-feed dist/ota-feed
python3 -m http.server 8080 --bind 192.168.1.10 --directory dist/ota-feed
```

Check for updates on the device while the server is running. The local HTTP
transport is unencrypted. The device still requires a valid manifest signature
and verifies the firmware checksum before installing. The served directory
contains only OTA assets. The standard build uses GitHub Releases over HTTPS.

[release]: https://github.com/andrecolz/MonoMesh/releases/latest
[download mode]: https://docs.m5stack.com/en/arduino/papermono/program

## What it can do

### Both models

- **Notes** — open **NOTE** and tap **+** to create a note. Titles and text
  are saved automatically as UTF-8 files in `/monomesh/notes/` on microSD.
  Select text, copy and paste, or adjust the font size.
- **Keyboard and navigation** — use the touch keyboard or pair a BLE HID
  keyboard under **Settings → Bluetooth → SCAN**. Press Super to open the
  app menu, Ctrl+S to save a note and Esc to leave the editor.
  See the [Italian guide to Notes and keyboard shortcuts](docs/notes.md).
- **Screen rotation** — turn the device to use apps and menus in landscape.
  Disable **Settings → System → Auto-rotate** to lock portrait orientation.
- **Offline maps** — pan and zoom through a `.mmap` file or PNG tiles on microSD.
- **Calculator** — a basic four-operation calculator in expression mode
  (parentheses and contextual percent) on a phone-style keypad; the expression
  line and the big result refresh with a fast partial update. No scientific
  functions and no history.
- **Alarms** — up to 12 alarms with a name, one exact date or weekly days,
  three buzzer ringtones, optional frontlight while ringing and per-alarm
  "wake from off": the RTC alarm can power the board back on. They ring as a
  popup in the UI and on the clock face (with the alarm name) in standby/clock.
  If several alarms are due, dismiss each one to hear the next.
- **Microphone recorder** — saves WAV files to the MicroSD card. On mount,
  the firmware recovers audio from interrupted recordings when samples made
  it to disk.
- **Power and settings** — power off, standby, clock mode, adjustable
  frontlight and configurable shortcuts. Device preferences persist without
  a microSD card.

### Paper Mono only

- **Mesh messaging** — broadcast channels and end-to-end encrypted direct
  messages (X25519 + AES-256-CCM, Meshtastic 2.5+ PKI), ACK/NAK, retries and
  managed-flooding relay, with unread badges and message history on screen.
  In PKI mode, a direct message waits for the recipient's key. Disable **DM PKI**
  in channel settings to send direct messages using the shared channel key.
- **Node list** — name, PKI lock, RSSI/SNR and hop count, with model, MAC and
  coordinates in the detail panel; telemetry (device, environment, air quality),
  traceroute, waypoints received and NeighborInfo transmitted.
- **Mesh on the map** — show nodes and waypoints or jump to your position.
- **Experimental ADS-B receiver** — view nearby aircraft without internet
  access and optionally log frames to microSD. **Mesh messaging pauses while
  ADS-B uses the radio.** Exit the app to restore the previous radio setting.
  See [receiver limitations and diagnostics](docs/experimental-adsb.md).

  Based on [sx1262-adsb](https://github.com/antirez/sx1262-adsb) by
  [Salvatore Sanfilippo (@antirez)](https://github.com/antirez).
  Special thanks to antirez for pioneering ADS-B reception with the SX1262.
- **Radio settings** — configure the region, modem preset, frequency slot,
  transmit power, hop limit, channels, device identity and relay behavior.
- **Background reception** — keep the radio listening in standby or clock
  mode. Internal flash stores messages received during standby. A microSD
  card adds chat history and the node database.

## Offline maps

The tools generate tiles from a local `.osm.pbf` file (for example from
[Geofabrik](https://download.geofabrik.de/)), completely offline and without API
keys:

```bash
# one-time
python3 -m pip install -r requirements.txt

# one .mmap container for the area around a point (recommended)
python3 tools/mmap_converter.py --tui
```

Copy the resulting `.mmap` file into `/maps` on the MicroSD.

## License and attribution

GNU General Public License v3.0 — see [LICENSE](LICENSE).

MonoMesh is an independent implementation interoperable with the
[Meshtastic](https://meshtastic.org/) wire protocol; "Meshtastic" is a trademark
of Meshtastic LLC and this project is neither affiliated with nor endorsed by
Meshtastic LLC. Map data derives from **© OpenStreetMap contributors** (ODbL) and
the tiles must be attributed accordingly. Third-party components (map style,
clock font) are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
