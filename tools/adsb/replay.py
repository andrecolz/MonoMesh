#!/usr/bin/env python3
"""Replay MonoMesh RSSI diagnostics locally, using the firmware's decoder."""
import argparse
from collections import Counter, defaultdict
import csv
from dataclasses import dataclass
import json
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
UPSTREAM = ROOT / "src/adsb/upstream"
MAGIC = "# monomesh_adsb_rssi_v1"
COLUMNS = ("block", "armed_ms", "capture_ms", "floor_code", "threshold_code",
           "disposition", "raw_hex")
LIVE_COLUMNS = {"capture_ms", "block", "icao", "df", "tc", "method", "raw_hex"}
DISPOSITIONS = ("queued", "filtered", "queue_full")
UINT32 = (1 << 32) - 1
MAX_MS = (1 << 63) - 41
HEX = re.compile(r"[0-9a-fA-F]+")
META_KEY = re.compile(r"([a-zA-Z0-9_]+)=([^ \t]+)")
LOG_KEYS = ("ms", "start_epoch", "dial", "state", "err", "captures", "accepted",
            "filtered", "input_drops", "retry_drops", "sd_drops", "rearm_max_us",
            "poll_max_us", "raw_enqueued", "raw_written", "raw_queue_drops",
            "raw_sd_drops", "raw_active", "raw_fidelity_drops")


@dataclass(frozen=True)
class Capture:
    block: int
    armed_ms: int
    capture_ms: int
    floor_code: int
    threshold_code: int
    disposition: str
    raw_hex: str

    def native_line(self):
        return (f"{self.block} {self.armed_ms} {self.capture_ms} "
                f"{self.floor_code} {self.threshold_code} {self.raw_hex}\n")


def bounded(value, lo, hi):
    if not value.isascii() or not value.isdecimal():
        raise ValueError(f"intero non valido: {value[:40]!r}")
    n = int(value)
    if not lo <= n <= hi:
        raise ValueError("intero fuori intervallo")
    return n


def metadata(line):
    return dict(META_KEY.findall(line))


def capture_from_line(line):
    block, armed, done, floor, threshold, status, raw = line.split("\t")
    armed = bounded(armed, 0, MAX_MS)
    if status not in DISPOSITIONS:
        raise ValueError("disposizione sconosciuta")
    if len(raw) != 512 or not HEX.fullmatch(raw):
        raise ValueError("servono 256 campioni RSSI espressi in esadecimale")
    return Capture(bounded(block, 1, UINT32), armed, bounded(done, armed, MAX_MS),
                   bounded(floor, 0, 255), bounded(threshold, 0, 255), status, raw.upper())


def read_rssi(path):
    groups = {}
    conflicts = set()
    counts = Counter()
    end = None
    cols = False
    header = None
    with path.open("rb") as stream:
        for record_number, raw in enumerate(stream, 1):
            if not raw.endswith(b"\n"):
                counts["no_final_newline"] += 1
            try:
                line = raw.decode("ascii").rstrip("\r\n")
            except UnicodeDecodeError:
                if not header:
                    raise ValueError("intestazione RSSI non ASCII") from None
                counts["bad_rows"] += 1
                continue
            if not line:
                continue
            if not header:
                if line.split()[:2] != MAGIC.split():
                    raise ValueError(f"intestazione mancante: {MAGIC}")
                header = metadata(line)
                if not HEX.fullmatch(header.get("session", "")) or len(header["session"]) != 8:
                    raise ValueError("sessione RSSI non valida")
                header["session"] = header["session"].lower()
                header["dial_hz"] = bounded(header.get("dial_hz", ""), 1, UINT32)
                for key in ("start_epoch", "duration_ms", "session_ms", "raw_start_ms"):
                    if key in header:
                        header[key] = bounded(header[key], 0, MAX_MS)
                counts["header_line"] = record_number
                continue
            if line.startswith("# end"):
                if end is not None:
                    counts["duplicate_footers"] += 1
                fields = metadata(line)
                end = {k: int(v) for k, v in fields.items() if v.isdecimal()}
                if any(k not in end for k in ("ms", "raw_enqueued", "raw_written",
                                               "raw_queue_drops", "raw_sd_drops")):
                    counts["partial_footer"] += 1
                continue
            if line.startswith("#"):
                continue
            if tuple(line.split("\t")) == COLUMNS:
                if cols:
                    counts["duplicate_columns"] += 1
                cols = True
                continue
            if end is not None:
                counts["rows_after_footer"] += 1
            try:
                row = capture_from_line(line)
            except ValueError:
                counts["bad_rows"] += 1
                continue
            counts["valid_rows"] += 1
            if row.block in conflicts:
                counts["conflicting_rows"] += 1
            elif row.block in groups:
                if row == groups[row.block]:
                    counts["duplicate_rows"] += 1
                else:
                    counts["conflicting_rows"] += 1
                    groups.pop(row.block)
                    conflicts.add(row.block)
            else:
                groups[row.block] = row
    if header is None:
        raise ValueError("file RSSI vuoto")
    if not cols:
        counts["no_columns"] = 1
    counts["conflicting_blocks"] = len(conflicts)
    rows = sorted(groups.values(), key=lambda c: c.block)
    counts["missing_blocks_between_first_and_last"] = (
        rows[-1].block - rows[0].block + 1 - len(rows) if rows else 0)
    counts["capture_time_reversals"] = sum(b.capture_ms < a.capture_ms
                                           for a, b in zip(rows, rows[1:]))
    return header, rows, end, dict(counts)


def frame_info(word):
    if len(word) not in (14, 28) or not HEX.fullmatch(word):
        raise ValueError("dimensione o esadecimale frame non valido")
    frame = bytes.fromhex(word)
    df = frame[0] >> 3
    if not ((len(frame) == 7 and df == 11) or (len(frame) == 14 and df == 17)):
        raise ValueError("tipo frame non supportato")
    v = int.from_bytes(frame, "big")
    for pos in range(len(frame)*8 - 1, 23, -1):
        if (v >> pos) & 1:
            v ^= 0x1FFF409 << (pos - 24)
    if v:
        raise ValueError("CRC frame non nullo")
    return df, (frame[4] >> 3 if df == 17 else 0), frame[1:4].hex().upper()


def read_live(path):
    if not path.exists():
        return {}, {"file_exists": False}
    frames = {}
    counts = Counter()
    with path.open(encoding="utf-8-sig", errors="replace", newline="") as stream:
        reader = csv.reader(stream)
        header = next(reader, [])
        if not LIVE_COLUMNS.issubset(header):
            return frames, {"file_exists": True, "bad_header": True}
        for values in reader:
            if not values:
                continue
            if values == header:
                counts["duplicate_headers"] += 1
                continue
            if len(values) != len(header):
                counts["bad_rows"] += 1
                continue
            row = dict(zip(header, values))
            try:
                block = bounded(row["block"], 1, UINT32)
                stamp = bounded(row["capture_ms"], 0, MAX_MS)
                word = row["raw_hex"].strip().upper()
                df, tc, icao = frame_info(word)
                if str(df) != row["df"] or str(tc) != row["tc"] or icao != row["icao"].upper():
                    raise ValueError("metadati del frame discordanti")
            except ValueError:
                counts["bad_rows"] += 1
                continue
            key = block, word
            if key in frames:
                counts["duplicates"] += 1
                continue
            frames[key] = {"df": df, "tc": tc, "icao": icao, "method": row["method"],
                           "capture_ms": stamp}
    return frames, {"file_exists": True, **counts}


def read_log(path, header):
    if not path.exists():
        return {}
    latest = {}
    with path.open(encoding="ascii", errors="replace") as stream:
        for line in stream:
            fields = metadata(line)
            if not {"ms", "captures", "accepted"}.issubset(fields):
                continue
            try:
                entry = {key: int(fields[key], 16 if key == "err" else 10)
                         for key in LOG_KEYS if key in fields}
            except ValueError:
                continue
            if entry.get("dial", header["dial_hz"]) != header["dial_hz"]:
                continue
            if header.get("start_epoch") and entry.get("start_epoch") != header["start_epoch"]:
                continue
            if entry["ms"] >= latest.get("ms", -1):
                latest = entry
    return latest


def build_native(path, compiler):
    cmd = [*shlex.split(compiler), "-std=c11", "-O2", "-Wall", "-Wextra",
           "-I", str(UPSTREAM), str(Path(__file__).with_name("replay.c")),
           str(UPSTREAM / "decoder.c"), str(UPSTREAM / "models.S"), "-lm", "-o", str(path)]
    if not shlex.split(compiler):
        raise ValueError("compilatore C vuoto")
    subprocess.run(cmd, check=True, cwd=ROOT)


def host_pass(exe, header, captures):
    if not captures:
        return {}
    source = "".join(c.native_line() for c in captures)
    result = subprocess.run([exe, str(header["dial_hz"])], input=source, text=True,
                            stdout=subprocess.PIPE, check=True)
    by_id = {c.block: c for c in captures}
    output = {}
    for line in result.stdout.splitlines():
        block, word, method = line.split("\t", 2)
        capture = by_id[int(block)]
        df, tc, icao = frame_info(word)
        output[capture.block, word] = {"df": df, "tc": tc, "icao": icao, "method": method,
                                       "capture_ms": capture.capture_ms}
    return output


def rows_for(keys, frames, capture_by_id):
    return [{"block": block, "raw_hex": word, **frames[block, word],
             "esp_disposition": capture_by_id[block].disposition if block in capture_by_id else None}
            for block, word in sorted(keys)]


def compare(host, live, capture_by_id, replay_ids):
    common = host.keys() & live.keys()
    live_scoped = {key for key in live if key[0] in replay_ids}
    only_host = host.keys() - live.keys()
    only_live = live_scoped - host.keys()
    disagreement = set(block for block, _ in only_host) & set(block for block, _ in only_live)
    absent_rssi = {key for key in live if key[0] not in capture_by_id}
    excluded = {key for key in live if key[0] in capture_by_id and key[0] not in replay_ids}
    valid_timestamps_mismatch = sum(
        key in live and meta["capture_ms"] != live[key]["capture_ms"]
        for key, meta in host.items())
    rollover = {}
    for status in DISPOSITIONS:
        rollover[status] = {
            "host_frames": sum(capture_by_id[k].disposition == status for k, _ in host),
            "unmatched_host_frames": sum(capture_by_id[k].disposition == status
                                         for k, _ in only_host),
        }
    return {
        "replayed_captures": len(replay_ids),
        "host_frames": len(host),
        "live_frames_for_replayed_blocks": len(live_scoped),
        "shared_exact": len(common),
        "only_pc_vs_live_csv": len(only_host),
        "only_live_in_replay_scope": len(only_live),
        "live_without_rssi_window": len(absent_rssi),
        "live_outside_this_pass": len(excluded),
        "disagreement_blocks": sorted(disagreement),
        "shared_timestamp_mismatches": valid_timestamps_mismatch,
        "by_disposition": rollover,
        "details": {
            "shared": rows_for(common, host, capture_by_id),
            "only_pc_vs_live_csv": rows_for(only_host, host, capture_by_id),
            "only_live_in_replay_scope": rows_for(only_live, live, capture_by_id),
            "live_without_rssi_window": rows_for(absent_rssi, live, capture_by_id),
            "live_outside_this_pass": rows_for(excluded, live, capture_by_id),
        },
    }


def warnings_for(header, diagnostics, raw_stats, footer, live_stats, live):
    warnings = []
    if footer is None:
        warnings.append("File RSSI senza footer: sessione interrotta o ancora aperta.")
    elif raw_stats.get("partial_footer"):
        warnings.append("Footer RSSI incompleto.")
    if footer and footer.get("raw_written") != raw_stats.get("valid_rows", 0):
        warnings.append("Il contatore raw_written non coincide con le righe valide nel file.")
    if any(raw_stats.get(k) for k in ("bad_rows", "conflicting_blocks", "rows_after_footer",
                                     "capture_time_reversals", "no_final_newline")):
        warnings.append("File RSSI non integro: righe non valide o conflittuali escluse.")
    if raw_stats.get("duplicate_rows"):
        warnings.append("Righe RSSI identiche duplicate contate una sola volta.")
    if raw_stats.get("missing_blocks_between_first_and_last"):
        warnings.append("Ci sono buchi nel tratto RSSI registrato: non è un censimento di tutti i burst.")
    if footer and any(footer.get(k) for k in ("raw_queue_drops", "raw_sd_drops")):
        warnings.append("La strumentazione ha perso alcune finestre RSSI (coda o scheda).")
    if live_stats.get("bad_rows") or live_stats.get("bad_header"):
        warnings.append("CSV live parziale o non valido: non usare le assenze come certezza.")
    if not live_stats["file_exists"] and diagnostics.get("accepted") != 0:
        warnings.append("CSV live non presente; i mancati riscontri non equivalgono a frame persi.")
    if diagnostics.get("accepted", len(live)) != len(live):
        warnings.append("Le righe live verificate non coincidono con accepted dell’ultimo log.")
    if diagnostics.get("sd_drops"):
        warnings.append("Il firmware ha segnalato perdite di salvataggio dei frame live.")
    return warnings


def render(report):
    print(f"Sessione {report['header']['session']} · {report['header']['dial_hz']} Hz")
    c = report["capture_dispositions"]
    print(f"Finestre RSSI: {sum(c.values())} (in coda {c['queued']}, filtrate "
          f"{c['filtered']}, coda piena {c['queue_full']})")
    print(f"Frame live verificati (CRC e metadati): {report['live_frames_verified']}")
    for name in ("queued", "all"):
        p = report["replays"].get(name)
        if p is None:
            continue
        label = "Solo finestre ammesse dal firmware" if name == "queued" else "Tutte le finestre scritte"
        print(f"\n{label}: {p['host_frames']} frame sul PC")
        print(f"  In comune: {p['shared_exact']} · senza riscontro nel CSV live: "
              f"{p['only_pc_vs_live_csv']} · solo live tra le finestre analizzate: "
              f"{p['only_live_in_replay_scope']}")
        print("  Senza riscontro live per decisione ESP: " + ", ".join(
            f"{k}={v['unmatched_host_frames']}" for k, v in p["by_disposition"].items()))
        if p["live_without_rssi_window"] or p["live_outside_this_pass"]:
            print("  Live senza finestra RSSI: "
                  f"{p['live_without_rssi_window']} · fuori da questo passaggio: "
                  f"{p['live_outside_this_pass']}")
        if p["disagreement_blocks"]:
            print(f"  Disaccordo di contenuto su {len(p['disagreement_blocks'])} blocchi.")
    radio = report["last_field_log"]
    if radio:
        print("\nUltimo log ESP: " + ", ".join(f"{key}={radio[key]}" for key in
              ("captures", "accepted", "filtered", "input_drops", "retry_drops", "sd_drops")
              if key in radio))
    foot = report["rssi_footer"]
    if foot:
        print("Contatori RSSI: " + ", ".join(f"{key}={foot[key]}" for key in
              ("raw_enqueued", "raw_written", "raw_queue_drops", "raw_sd_drops",
               "raw_queue_peak", "raw_push_max_us", "raw_rearm_max_us", "raw_poll_max_us")
              if key in foot))
    for warning in report["warnings"]:
        print(f"Nota: {warning}")
    print("Stesso decoder; sul PC le prove differite finiscono prima della finestra successiva. "
          "I risultati non sono una misura di sensibilità RF.")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("rssi", type=Path, help="file .rssi della sessione")
    parser.add_argument("--csv", type=Path, help="frame live (default: <session>.csv accanto)")
    parser.add_argument("--log", type=Path, help="diagnostica ESP (default: <session>.log accanto)")
    parser.add_argument("--mode", choices=("both", "queued", "all"), default="both")
    parser.add_argument("--json", type=Path, help="salva anche dettaglio locale in un file nuovo")
    parser.add_argument("--cc", default="cc", help="compilatore C per Linux (default: cc)")
    args = parser.parse_args(argv)
    try:
        if args.json and args.json.exists():
            raise ValueError("il file JSON esiste già; non lo sovrascrivo")
        header, captures, footer, raw_stats = read_rssi(args.rssi)
        live, live_stats = read_live(args.csv or args.rssi.with_name(f"{header['session']}.csv"))
        last_log = read_log(args.log or args.rssi.with_name(f"{header['session']}.log"), header)
        captures_by_id = {c.block: c for c in captures}
        outcomes = {}
        with tempfile.TemporaryDirectory(prefix="monomesh-adsb-host-") as directory:
            native = Path(directory) / "replay"
            if captures:
                build_native(native, args.cc)
            for name in ("queued", "all"):
                if args.mode not in ("both", name):
                    continue
                chosen = [c for c in captures if name == "all" or c.disposition == "queued"]
                host = host_pass(native, header, chosen)
                outcomes[name] = compare(host, live, captures_by_id, {c.block for c in chosen})
        report = {"header": header, "rssi_footer": footer, "rssi_integrity": raw_stats,
                  "capture_dispositions": {d: sum(c.disposition == d for c in captures)
                                           for d in DISPOSITIONS},
                  "live_csv_integrity": live_stats, "live_frames_verified": len(live),
                  "last_field_log": last_log, "replays": outcomes,
                  "warnings": warnings_for(header, last_log, raw_stats, footer, live_stats, live)}
        if args.json:
            with args.json.open("x", encoding="utf-8") as file:
                json.dump(report, file, ensure_ascii=False, indent=2)
                file.write("\n")
        render(report)
    except (OSError, ValueError, subprocess.CalledProcessError) as err:
        print(f"Replay non riuscito: {err}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
