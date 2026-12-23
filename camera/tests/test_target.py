"""Check the X-E2 event catalog and local update verification."""

import hashlib
import tempfile
import unittest
from pathlib import Path

from camera.xe2.target import FIRMWARE, key_header, read, verify_update


class TargetTests(unittest.TestCase):
    def setUp(self) -> None:
        self.records = read(FIRMWARE / "control-ids.generated.json")

    def test_other_body(self) -> None:
        self.records["firmware_id"] = "xe2s-111"
        with self.assertRaisesRegex(ValueError, "xe2-411"):
            key_header(self.records)

    def test_duplicate_key(self) -> None:
        rows = self.records["native_key_names"]["rows"]
        rows.append(next(row for row in rows if row["name"] == "KEY_Q"))
        with self.assertRaisesRegex(ValueError, "KEY_Q"):
            key_header(self.records)

    def test_missing_dial_input(self) -> None:
        inputs = self.records["inputs"]
        inputs.remove(next(row for row in inputs if row["debug_key"] == "CMD_RIGHT"))
        with self.assertRaisesRegex(ValueError, "KEY_CMDL_RIGHT"):
            key_header(self.records)

    def test_wrong_shutter_stage(self) -> None:
        inputs = self.records["inputs"]
        half = next(row for row in inputs if row["debug_key"] == "S1")
        half["debug_key"] = "S2"
        with self.assertRaisesRegex(ValueError, "KEY_S1"):
            key_header(self.records)

    def test_local_update(self) -> None:
        update = {"size": 4, "sha256": hashlib.sha256(b"abcd").hexdigest()}
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "local update.DAT"
            path.write_bytes(b"abcd")
            verify_update(path, update)
            path.write_bytes(b"ab")
            with self.assertRaisesRegex(ValueError, "size"):
                verify_update(path, update)
            path.write_bytes(b"abce")
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                verify_update(path, update)
