# Experimental ADS-B receiver (Paper Mono)

Swipe up to open the app drawer and tap **ADS-B**. It starts listening as the
app opens and pauses Meshtastic; leave the app using **EXIT** or another view
to restore the previous mesh radio preference automatically. A long press of
physical **BtnB** also exits ADS-B, including when a menu covers the view.
The radio is receive-only in this view. The LoRa radio is always offline for Meshtastic
while the receiver is active. No internet connection is used.

The app shows recent aircraft, ICAO ID and (when received) callsign, barometric
altitude, speed over ground, track and position. Each field can become stale
independently. Not every valid frame contains a callsign or position. The
internal antenna is specified for the LoRa band rather than 1090 MHz; this
is an experiment, not an aviation or navigation instrument.

With a mounted microSD, each session saves accepted raw frames and associated
decoder information to `/monomesh/adsb/<session>.csv`. The companion `.log`
records drop counts, radio state, and timings from the main loop. It can
remain active even if that loop stalls. Phase values are 0 idle, 1 loop start,
2 touch poll, 3 controls, 4 UI events and 5 display. Per-session maximums and
input/stop request counts help distinguish input lag from a display wait.
A shutdown/standby request first stops the capture and drains the bounded
log queue before saving settings and unmounting the card. Packets may be lost at the RF front
end, during retrigger/rearm, in decoder backlogs, or while the card is absent
or failing; the counters only describe observed software losses. No card is
required for the aircraft display. Logs are local and do not contain raw
waveforms. The project keeps Mesh settings and logs separate.

Ported from [antirez/sx1262-adsb](https://github.com/antirez/sx1262-adsb/tree/3c1c6f36d9482191e26dd9fd949fda4327ce9b5a).
The port retains one aircraft packet decoder and the startup synthetic
hardware check; it skips the separate DF2 bench packet path in live mode.


## Raw RSSI diagnostic

Open ADS-B and tap **RSSI 5 MIN** to record. It starts off in every
ADS-B session, needs mounted microSD, and stops automatically within five
minutes. Use **STOP RAW** to stop recording without leaving ADS-B.
**EXIT**, holding physical **B**, or a power action stops and drains it.
Wait for **WRITING** to disappear before removing the card.

The firmware writes a separate `<session>-<capture>.rssi` TSV file; the
ordinary packet CSV stays `<session>.csv`. Each raw row contains the
block ID, armed/captured milliseconds since boot, floor and trigger threshold
in RSSI codes, live decoder admission (`queued`, `filtered` or
`queue_full`), and the unchanged 256 RSSI bytes as 512 hex digits.
RSSI codes use the SX1262 convention of −0.5 dBm per unit. The raw file
contains recorded bursts, **not** continuous radio samples, I/Q or audio.
Some arrivals may never trigger the chip or may arrive during rearm; they
are not in the file.

The header names the boot-relative ADS-B session start and (if known) its
UTC epoch. `start_epoch + (capture_ms - session_ms) / 1000` estimates a row's
UTC time. Compare raw rows and live decoded entries using the same session
and block ID. The footer and companion `.log` record raw rows enqueued,
written, dropped before enqueue, lost to card errors, queue peak and timing
maxima. A forced reset or card removal can leave an incomplete final line
or omit the footer. If capture is busy, the raw logs can grow by tens of
megabytes. A full diagnostic queue drops raw rows, not live packets.

## Receiver startup and memory

On Paper Mono, the decoder allocates its history and working buffers in PSRAM
for the duration of a session. The three FreeRTOS task stacks use internal
memory. The receiver requests the largest stack first to reduce fragmentation.

Error `0x2003` means startup could not allocate a resource. The USB log names
the failed stage and reports free internal RAM, its largest contiguous block
and free PSRAM. After leaving ADS-B, check for the decoder stack margin and
the message confirming that Meshtastic regained the radio. A listening
receiver may show zero frames if no transmissions are in range.

The native test in `tools/adsb/test_decoder_memory.c` exercises failed
allocations, cleanup and receiver restarts. Its header contains the GCC command.
