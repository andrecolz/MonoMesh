# MonoMesh

**LoRa chat and offline maps on the M5Stack Paper Mono, without pairing a phone.**

MonoMesh is open-source firmware that lets you send messages, browse mesh nodes,
and view offline maps directly on the e-paper touchscreen. It works with
Meshtastic nodes and does not require Bluetooth or Wi-Fi.

[Install MonoMesh](#download-and-install) · [Features](#what-it-can-do) · [Offline maps](#offline-maps) · [Photo gallery](docs/images/README.md) · [Discussions](https://github.com/andrecolz/MonoMesh/discussions)

[![CI](https://github.com/andrecolz/MonoMesh/actions/workflows/ci.yml/badge.svg)](https://github.com/andrecolz/MonoMesh/actions/workflows/ci.yml)

<img src="docs/images/monomesh-chat.jpg" alt="M5Stack Paper Mono displaying the MonoMesh chat and touchscreen keyboard" width="360">

## Download and install

**Current firmware v1.3.2** · **M5Stack Paper Mono** · [Release notes](docs/releases/v1.3.2.md)

### Install with M5Burner

Open the [Paper Mono firmware catalog in M5Burner](https://burner.m5stack.com/device/paper-mono)
and search for **MonoMesh**. Select the MonoMesh entry for Paper Mono and follow
M5Burner's installation prompts. Back up your device before flashing.

For the latest firmware and the migration package, see [GitHub Releases][release].

### Manual factory install

1. Download `MonoMesh.factory.bin` from the [release].
2. Connect your Paper Mono over USB. Install [esptool](https://docs.espressif.com/projects/esptool/en/latest/esp32s3/) and replace `PORT` in the command below with your device's serial port.

> [!WARNING]
> The factory image replaces the existing firmware and overwrites NVS settings.
> For an existing installation, use the [USB migration](#one-time-usb-migration-from-an-existing-installation) or [Wi-Fi update](#firmware-updates) to keep your data.

```bash
python3 -m pip install esptool
esptool --chip esp32s3 --port PORT write-flash 0x0 MonoMesh.factory.bin
```

### Build from source

With PlatformIO installed, run these commands from the repository root:

```bash
pio run -e m5paper-mono
python3 tools/make_factory_bin.py -o dist/MonoMesh.factory.bin
```

The merged image is also available from successful [CI builds on `main`](https://github.com/andrecolz/MonoMesh/actions/workflows/ci.yml?query=branch%3Amain+is%3Asuccess).

## Firmware updates

On a Paper Mono with the OTA layout, connect to Wi-Fi and open **Settings →
Storage & Info → Firmware update → Check GitHub Releases**. Select **Install**
when a newer version is available. The device verifies the signed release
manifest and the firmware checksum, then restarts into the new firmware.

### One-time USB migration from an existing installation

Extract `MonoMesh-USB-migration.zip` from the [release], or build in this
checkout with `pio run -e m5paper-mono`. Connect the Paper Mono over USB, close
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
secret, CI also signs the manifest and publishes the assets. The secret must
match `tools/ota_public_key.pem`.

To keep the signing key local, use `tools/make_ota_release.py` with the matching
tag and PEM key, then attach its three outputs and `MonoMesh.factory.bin` to
the GitHub release. The Paper Mono checks the latest release and downloads the
application from its versioned URL.

[release]: https://github.com/andrecolz/MonoMesh/releases/latest
[download mode]: https://docs.m5stack.com/en/arduino/papermono/program

## What it can do

- **Mesh messaging** — broadcast channels and end-to-end encrypted direct
  messages (X25519 + AES-256-CCM, Meshtastic 2.5+ PKI), ACK/NAK, retries and
  managed-flooding relay, with unread badges and message history on screen.
  In PKI mode, a direct message waits for the recipient's key. Disable **DM PKI**
  in channel settings to send direct messages using the shared channel key.
- **Node list** — name, PKI lock, RSSI/SNR and hop count, with model, MAC and
  coordinates in the detail panel; telemetry (device, environment, air quality),
  traceroute, waypoints received and NeighborInfo transmitted.
- **Offline maps** — a single `.mmap` container per region (recommended) or a
  PNG tile tree on MicroSD; pan, zoom, node pins, waypoints and "go to my
  position".
- **Touch keyboard** — compose messages with uppercase/symbols and a scrolling
  text field; quick menu and physical buttons for page navigation.
- **Calculator** — a basic four-operation calculator in expression mode
  (parentheses and contextual percent) on a phone-style keypad; the expression
  line and the big result refresh with a fast partial update. No scientific
  functions and no history.
- **On-screen settings** — region, modem preset, frequency slot with MHz preview,
  TX power, hop limit, primary and secondary channels, node identity and role, broadcast intervals,
  TX duty-cycle budget, rebroadcast mode, buzzer mode, timezone/RTC, clock
  orientation and storage info.
- **Alarms** — up to 12 alarms with a name, one exact date or weekly days,
  three buzzer ringtones, optional frontlight while ringing and per-alarm
  "wake from off": the RTC alarm can power the board back on. They ring as a
  popup in the UI and on the clock face (with the alarm name) in standby/clock.
  If several alarms are due, dismiss each one to hear the next.
- **Microphone recorder** — saves WAV files to the MicroSD card. On mount,
  the firmware recovers audio from interrupted recordings when samples made
  it to disk.
- **Power modes** — power off, standby with the radio always listening, giant
  clock, clock + RX; battery protection and configurable power-button action.
- **Works without MicroSD** — settings and keys persist in NVS. Internal flash
  stores messages received during standby for recovery after a restart. The card
  adds chat history, the node database, maps and a mirror of the alarm list
  (`/monomesh/alarms.txt`).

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
