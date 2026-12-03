# MonoMesh

**Standalone Meshtastic client for the M5Stack Paper Mono** — chat, node list and
offline maps directly on the e-paper device, with no phone, no Bluetooth and no
Wi-Fi required.

[![CI](https://github.com/andrecolz/MonoMesh/actions/workflows/ci.yml/badge.svg)](https://github.com/andrecolz/MonoMesh/actions/workflows/ci.yml)

Current firmware version: **v1.2**

## M5Burner

For a factory installation on Paper Mono, use the merged `MonoMesh-factory-bin`
artifact from a successful [CI run](https://github.com/andrecolz/MonoMesh/actions/workflows/ci.yml),
or build the image locally:

```bash
pio run -e m5paper-mono
python3 tools/make_factory_bin.py -o dist/MonoMesh-1.2-PaperMono-M5Burner.bin
```

The factory image is written at `0x0` and overwrites the device's NVS settings.
To preserve settings on an existing MonoMesh installation with the same partition
table, write only the application image at `0x10000`.

## What it can do

- **Mesh messaging** — broadcast channels and end-to-end encrypted direct
  messages (X25519 + AES-256-CCM, Meshtastic 2.5+ PKI), ACK/NAK, retries and
  managed-flooding relay, with unread badges and message history on screen.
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
