"""Read the X-E2 4.11 catalog for the host build or check a local update."""

from __future__ import annotations

import argparse
import hashlib
import json
from collections.abc import Mapping
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
FIRMWARE = ROOT / "catalog/firmware/xe2/4.11"
RUN = ROOT / "configurations/emulator/xe2-411/run.json"
BODY = ROOT / "catalog/bodies/xe2/body.json"

# Match scanner names to the catalog's control and action. The control alone
# cannot distinguish dial direction or the two stages of the shutter.
CONTROLS = {
    "KEY_Q": ("quick_menu_button", "K_Q"),
    "KEY_OK": ("menu_ok_button", "EXE_M"),
    "KEY_DISP_BACK": ("disp_back_button", "DISP_B"),
    "KEY_CMDL_LEFT": ("command_dial", "CMD_LEFT"),
    "KEY_CMDL_RIGHT": ("command_dial", "CMD_RIGHT"),
    "KEY_CMDL_PUSH": ("command_dial", "CMD_PUSH"),
    "KEY_UP": ("selector.up", "UP"),
    "KEY_DOWN": ("selector.down", "DOWN"),
    "KEY_PLAY": ("playback_button", "K_PLAY"),
    "KEY_S1": ("shutter_button", "S1"),
    "KEY_S2": ("shutter_button", "S2"),
}


def read(path: Path) -> dict[str, Any]:
    record = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(record, dict):
        raise ValueError(f"expected a JSON object in {path}")
    return record


def key_header(records: Mapping[str, Any]) -> str:
    if records["firmware_id"] != "xe2-411":
        raise ValueError("expected xe2-411 control IDs")
    rows = records["native_key_names"]["rows"]
    lines = ["// Generated from the X-E2 4.11 catalog by camera/xe2/target.py."]
    used = set()
    for name, (control, action) in CONTROLS.items():
        events = [row["event"] for row in rows if row["name"] == name]
        if len(events) != 1:
            raise ValueError(f"expected one native event for {name}")
        event = events[0]
        if type(event) is not int or not 0 < event <= 0xFFFFFFFF or event in used:
            raise ValueError(f"invalid or duplicate event for {name}")
        used.add(event)
        inputs = [r for r in records["inputs"] if r["event"] == event]
        if (
            len(inputs) != 1
            or inputs[0]["target"] != {"kind": "control", "control_id": control}
            or inputs[0]["debug_key"] != action
        ):
            raise ValueError(f"{name} must map to {control} ({action})")
        lines.append(f"#define XE2_{name} {event}u")
    return "\n".join(lines) + "\n"


def verify_update(path: Path, update: Mapping[str, object]) -> None:
    if path.stat().st_size != update["size"]:
        raise ValueError(f"{path} does not match the X-E2 4.11 update size")
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    if digest.hexdigest() != update["sha256"]:
        raise ValueError(f"{path} does not match the X-E2 4.11 SHA-256")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--header", type=Path)
    action.add_argument("--firmware", type=Path)
    args = parser.parse_args()
    try:
        firmware = read(FIRMWARE / "firmware.json")
        run, body = read(RUN), read(BODY)
        if not (
            firmware["id"] == run["firmware_id"] == run["id"] == "xe2-411"
            and firmware["version"] == "4.11"
            and firmware["body_id"] == run["body_id"] == body["id"] == "xe2"
            and body["soc_id"] == "exr2"
        ):
            raise ValueError(
                "expected matching X-E2 4.11 firmware, EXR II body and emulator run"
            )
        if args.header:
            header = key_header(read(FIRMWARE / "control-ids.generated.json"))
            args.header.write_text(header, encoding="ascii")
        else:
            verify_update(args.firmware, firmware["update"])
            print("PASS  X-E2 4.11 update size and SHA-256")
    except (KeyError, OSError, TypeError, ValueError) as error:
        parser.exit(1, f"X-E2 target error: {error}\n")


if __name__ == "__main__":
    main()
