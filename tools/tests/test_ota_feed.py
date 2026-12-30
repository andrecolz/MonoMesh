from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from make_ota_release import FIRMWARE, MANIFEST, publish_internal  # noqa: E402


class InternalFeedTest(unittest.TestCase):
    def test_latest_manifest_changes_without_overwriting_versioned_assets(self):
        with tempfile.TemporaryDirectory() as directory:
            feed = Path(directory)
            publish_internal(feed, "v1.3.3", b"first binary", b"first manifest")
            publish_internal(feed, "v1.3.4", b"second binary", b"second manifest")

            latest = feed / "latest" / "download" / MANIFEST
            first = feed / "download" / "v1.3.3" / FIRMWARE
            second = feed / "download" / "v1.3.4" / FIRMWARE
            self.assertEqual(latest.read_bytes(), b"second manifest")
            self.assertEqual(first.read_bytes(), b"first binary")
            self.assertEqual(second.read_bytes(), b"second binary")

            with self.assertRaisesRegex(ValueError, "Bump the test version"):
                publish_internal(feed, "v1.3.4", b"different rebuild", b"different manifest")
            self.assertEqual(latest.read_bytes(), b"second manifest")
            self.assertEqual(second.read_bytes(), b"second binary")

    def test_profiles_share_release_without_crossing_feeds(self):
        from make_ota_release import LITE_MANIFEST, LITE_FIRMWARE
        with tempfile.TemporaryDirectory() as directory:
            feed = Path(directory)
            for lite in (False, True):
                payload = b"lite" if lite else b"standard"
                publish_internal(feed, "v1.3.4", payload, payload + b" manifest", lite)
            latest = feed / "latest/download"
            builds = feed / "download/v1.3.4"
            self.assertEqual((latest / MANIFEST).read_bytes(), b"standard manifest")
            self.assertEqual((latest / LITE_MANIFEST).read_bytes(), b"lite manifest")
            self.assertEqual((builds / FIRMWARE).read_bytes(), b"standard")
            self.assertEqual((builds / LITE_FIRMWARE).read_bytes(), b"lite")

    def test_reject_wrong_missing_or_ambiguous_target_before_signing(self):
        from make_ota_release import check_profile, TARGET, LITE_TARGET
        for lite in (False, True):
            target = LITE_TARGET if lite else TARGET
            firmware = target.encode() + b"\0"
            self.assertEqual(check_profile(firmware, lite), target)
            for bad in (b"", (TARGET + "\0" + LITE_TARGET + "\0").encode(), firmware):
                with self.assertRaises(ValueError):
                    check_profile(bad, not lite)
