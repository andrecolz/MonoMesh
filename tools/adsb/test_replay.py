import contextlib
import csv
import io
import json
from pathlib import Path
import tempfile
import unittest

import replay

FIXTURE = Path(__file__).with_name("fixture-871.tsv")
INPUT = FIXTURE.read_text().split()
EXPECTED = "8D000000C8540AFE9FFE693C94EA"
HEADER = ("# monomesh_adsb_rssi_v1 session=1234abcd capture=4321abcd "
          "start_epoch=1797350000 session_ms=1000 raw_start_ms=1100 "
          "dial_hz=1089800000 duration_ms=300000\n")
COLUMNS = "\t".join(replay.COLUMNS) + "\n"
FOOTER = "# end ms=5000 raw_enqueued=3 raw_written=3 raw_queue_drops=0 raw_sd_drops=0\n"


def line(block, disposition, raw=INPUT[4], offset=0):
    return (f"{block}\t{int(INPUT[1])+offset}\t{int(INPUT[2])+offset}\t"
            f"{INPUT[3]}\t180\t{disposition}\t{raw}\n")


class ReplayTests(unittest.TestCase):
    def test_independent_crc_and_metadata(self):
        self.assertEqual(replay.frame_info(EXPECTED), (17, 25, "000000"))
        with self.assertRaises(ValueError):
            replay.frame_info(EXPECTED[:-1] + "B")

    def test_partial_and_conflict(self):
        with tempfile.TemporaryDirectory() as d:
            f = Path(d) / "raw.rssi"
            first = line(871, "queued")
            f.write_text(HEADER + COLUMNS + first + first + line(872, "queued") +
                         line(872, "filtered") + line(875, "queue_full") + "876\t24")
            metadata, rows, end, counts = replay.read_rssi(f)
            self.assertEqual(metadata["raw_start_ms"], 1100)
            self.assertEqual([r.block for r in rows], [871, 875])
            self.assertIsNone(end)
            self.assertEqual(counts["duplicate_rows"], 1)
            self.assertEqual(counts["conflicting_blocks"], 1)
            self.assertEqual(counts["bad_rows"], 1)
            self.assertEqual(counts["no_final_newline"], 1)
            self.assertEqual(counts["missing_blocks_between_first_and_last"], 3)

    def test_native_round_trip_and_decision_breakdown(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            raw = d / "1234abcd-4321abcd.rssi"
            raw.write_text(HEADER + COLUMNS + line(871, "queued") +
                           line(872, "filtered", offset=1000) +
                           line(873, "queue_full", offset=2000) + FOOTER)
            with (d / "1234abcd.csv").open("w", newline="") as out:
                w = csv.writer(out)
                w.writerow(["capture_ms", "block", "icao", "df", "tc", "method", "raw_hex"])
                w.writerow([INPUT[2], 871, "000000", 17, 25, "whole-reply timing", EXPECTED])
                w.writerow([int(INPUT[2])+3000, 874, "000000", 17, 25, "1090 MHz RF", EXPECTED])
            (d / "1234abcd.log").write_text(
                "ms=5000 start_epoch=1797350000 dial=1089800000 captures=6 accepted=2 sd_drops=0\n")
            final = d / "replay.json"
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(replay.main([str(raw), "--json", str(final)]), 0)
            report = json.loads(final.read_text())
            self.assertEqual(report["warnings"], [])
            self.assertEqual(report["live_frames_verified"], 2)
            passes = report["replays"]
            self.assertEqual(passes["queued"]["shared_exact"], 1)
            self.assertEqual(passes["queued"]["only_pc_vs_live_csv"], 0)
            self.assertEqual(passes["all"]["shared_exact"], 1)
            self.assertEqual(passes["all"]["only_pc_vs_live_csv"], 2)
            self.assertEqual(passes["all"]["live_without_rssi_window"], 1)
            self.assertEqual(passes["all"]["by_disposition"]["filtered"]["unmatched_host_frames"], 1)
            self.assertEqual(passes["all"]["by_disposition"]["queue_full"]["unmatched_host_frames"], 1)


if __name__ == "__main__":
    unittest.main()
