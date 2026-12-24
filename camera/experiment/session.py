"""X-E2 4.11 stock boot, Kaizen Setup, capture, playback and return to shooting.

Run via make session-run. Requires the local reference emulator and private
firmware inputs. Only the emulated board is accessed.
"""
import asyncio
from io import BytesIO
from pathlib import Path
import struct
import sys

from PIL import Image, ImageChops, ImageStat

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "build/kaizen/session"
sys.path[:0] = [str(ROOT / "camera/usb-dev"), str(Path.cwd())]

import kaizen
from emulator.viewer.camera_catalog import CameraCatalog
from tools import firmware_registry as registry
from tools.bringup import strict_rec, emulator_target
from tools.bringup.probe_plan import prepare
from tools.bringup.reference_inputs import firmware_document
from tools.emulator.prepare.card import CardFiles
from tools.emulator_workflow.scene import load_scene
from tools.raw_exposure.remote import connect_controls
from tools.verify_sd_boot_v1_emulator import hold_contacts

FID = "xe2-411"
TRACE = 0x395400
FORMATS = ("jpeg", "raw", "both")


class Camera:
    def __init__(self, previous=None):
        doc = firmware_document(registry.load(FID))
        recipe = emulator_target.RECIPES[FID]
        def restore(board):
            previous.b.retain_persistent_media(board)
            CardFiles.for_board(board).retain(previous.media.medium(), True, False)

        self.b = asyncio.run(strict_rec.boot(
            doc, prepare(FID), {}, stock_card=True, card_present=True,
            cold_observer=restore if previous else None,
            option_overlay_id=recipe.still_option_overlay_id, instruction_limit=1_200_000_000))
        self.b.instruction_ceiling = self.b.instructions + 90_000_000_000
        load_scene(self.b, registry.ROOT / CameraCatalog.load(FID).data["scene"]["asset"])
        connect_controls(self.b)
        self.b.session.set_position("focus_mode_selector", "M")
        self.advance(700)
        self.media = CardFiles.for_board(self.b)
        assert self.media.medium().sectors == 16777216

    def word(self, address):
        return int.from_bytes(self.b.read_memory(address, 4), "little")

    def field(self, name):
        if name in kaizen.FIELDS:
            return self.word(kaizen.STATE + 4 * kaizen.FIELDS.index(name))
        return self.word(kaizen.STATE + 0xc8 + 4 * kaizen.UI.index(name))

    def advance(self, ms, until=None):
        end = self.b.virtual_ticks + ms * 12000
        while self.b.virtual_ticks < end:
            self.b.run(400000 if until else 40000)
            if self.b.failure:
                raise RuntimeError(self.b.failure)
            if until and until():
                return
        if until:
            trace = struct.unpack("<9I", self.b.read_memory(TRACE, 36))
            raise TimeoutError(f"phase {self.field('phase')}, crashes {self.field('crashes')}, trace {trace}")

    def pin(self, pin, level, port=0):
        hold_contacts(self.b, [dict(control="x", port=port, pin=pin, level=level)])

    def key(self, value, channel=9):
        session = self.b.session
        for adc in ("adc", "keys_adc", "boot_adc"):
            try:
                samples = list(session.adc_samples(adc))
                break
            except Exception:
                continue
        else:
            raise RuntimeError("No ADC on board")
        for voltage, duration in ((value, 40), (1023, 60)):
            samples[channel] = voltage
            session.set_adc_samples(adc, samples)
            self.advance(duration)

    def dial(self, steps):
        for phase in ((2, 0, 1, 3) if steps > 0 else (1, 0, 2, 3)) * abs(steps):
            self.pin(8, phase & 1, 3)
            self.pin(9, phase >> 1, 3)
            self.advance(6)
        self.advance(60)

    def launch(self):
        assert self.word(0xf9ecf4) == 0xeaffff23
        self.b.write_memory(kaizen.HOME, (OUT / "resident.bin").read_bytes())
        self.b.write_memory(0x620000, bytes(0x2000))
        state = bytearray(kaizen.STATE_BYTES)
        struct.pack_into("<4I", state, 0, 0x4b5a4e52, 0, 3000, 1)
        struct.pack_into("<I", state, 0xc8 + 4 * kaizen.UI.index("stay"), 1)
        self.b.write_memory(kaizen.STATE, bytes(state))
        self.b.write_memory(TRACE, bytes(40))
        self.b.write_memory(0x391000, (OUT / "launch.bin").read_bytes())
        self.b.write_memory(0x393004, bytes(4))
        branch = 0xea000000 | (((0x391000 - 0xf9ecf4 - 8) >> 2) & 0xffffff)
        self.b.write_memory(0xf9ecf4, struct.pack("<I", branch))
        self.pin(2, 0)
        self.advance(150)
        self.pin(2, 1)
        self.advance(1500)
        assert self.word(0x393004) == 100 and self.field("phase") == 2
        assert self.word(0xf9ecf4) == 0xeaffff23

    def setup(self, mode):
        old = self.word(0xcbf170)
        returned = self.field("returns")
        self.key(100)
        assert self.word(TRACE) == 4
        self.dial(FORMATS.index(mode) - old)
        self.key(100)
        if old != FORMATS.index(mode):
            self.advance(4000, lambda: self.field("phase") == 2 and self.field("returns") > returned)
            self.advance(150)
        assert self.word(0xcbf170) == FORMATS.index(mode)
        assert self.word(TRACE) == 0 and not self.field("crashes")

    def shutter(self, capture):
        returned = self.field("returns")
        self.pin(2, 0)
        self.advance(350)
        if capture:
            self.pin(3, 0)
            self.advance(150)
            self.pin(3, 1)
        self.pin(2, 1)
        self.advance(8000, lambda: self.field("phase") == 2 and self.field("returns") > returned)
        self.advance(200)
        assert not self.field("crashes") and not self.field("unrestored")

    def screen(self, view, name, count=1):
        self.advance(30000, lambda: self.word(TRACE) == view)
        assert self.word(TRACE + 4) == 0 and self.word(TRACE + 8) == count
        address = self.word(0xc7c1f4) & 0x3fffffff
        data = bytes(self.b.read_memory(address, 720 * 480 * 4))
        frame = Image.frombytes("RGBA", (720, 480), data, "raw", "ABGR").convert("RGB")
        frame.save(OUT / (name + ".png"))
        return frame


def verify(frame, photo, detail=False):
    if detail:
        x, y = (photo.width - 720) // 2, (photo.height - 480) // 2
        expected = photo.crop((x, y, x + 720, y + 480))
    else:
        expected = photo.resize(frame.size, Image.Resampling.BOX)
    error = max(ImageStat.Stat(ImageChops.difference(frame, expected)).mean)
    print(f"{frame.size} max channel mean error {error:.2f}", flush=True)
    assert error < 12


def run(mode):
    camera = Camera()
    camera.launch()
    camera.setup(mode)
    camera.shutter(True)
    assert camera.word(0xcbf170) == FORMATS.index(mode)
    assert not camera.media.state()["busy"]
    medium = camera.media.medium()
    prefix = "DCIM/100_FUJI/DSCF0001."
    paths = medium.tree()
    assert (".JPG" in paths) == (mode != "raw")
    assert (".RAF" in paths) == (mode != "jpeg")
    if mode != "jpeg":
        raw = medium.read(prefix + "RAF")
        assert raw.startswith(b"FUJIFILMCCD-RAW ")
        offset, size = struct.unpack_from(">II", raw, 84)
        picture = raw[offset:offset + size]
    if mode != "raw":
        picture = medium.read(prefix + "JPG")
    photo = Image.open(BytesIO(picture)).convert("RGB")
    print(f"{mode} capture {photo.size}", flush=True)
    camera.key(890, 6)
    verify(camera.screen(1, mode), photo)
    preview_reads = camera.word(TRACE + 36)
    assert 0 < preview_reads < camera.word(TRACE + 32)
    print(f"Preview after {preview_reads} sector requests", flush=True)
    camera.key(650)
    grid = camera.screen(2, mode + "-grid")
    verify(grid.crop((24, 24, 186, 132)), photo)
    if mode == "raw":
        camera.key(100)
        camera.screen(1, "raw-again")
        camera.key(100)
        verify(camera.screen(3, "raw-detail"), photo, detail=True)
    camera.shutter(False)
    assert camera.media.medium().revision == medium.revision
    assert camera.word(0xf9ecf4) == 0xeaffff23 and camera.word(0x10e3658) == 0xe92d4830
    print(f"PASS  {mode} capture, SD playback, grid and shutter return", flush=True)


def restart():
    camera = Camera()
    camera.launch()
    default = camera.b.read_memory(0xcb6906, 1)[0]
    camera.key(100)
    camera.dial(1)  # RAW
    camera.key(400, 8)
    camera.dial(2)  # LCD +2
    camera.key(100)
    camera.advance(4000, lambda: camera.field("returns") and camera.field("phase") == 2)
    camera.advance(200)
    camera.shutter(True)
    path = "DCIM/100_FUJI/DSCF0001.RAF"
    data = camera.media.medium().read(path)
    assert data.startswith(b"FUJIFILMCCD-RAW ")
    camera.pin(9, 0, 2)  # Fn2 exits Kaizen.
    camera.advance(120)
    camera.pin(9, 1, 2)
    camera.advance(1300)
    assert camera.field("phase") == 3
    doc = firmware_document(registry.load(FID))
    off = strict_rec.stock_power_off(camera.b, doc, on_progress=lambda _: None)
    assert off["terminal_stop"]["kind"] == "observed-stock-power-off-loop"
    assert not camera.b.nand.state()["busy"] and not camera.media.state()["busy"]

    fresh = Camera(previous=camera)
    assert fresh.word(0xcbf170) == 1
    assert fresh.b.read_memory(0xcb6906, 1)[0] == default + 2
    assert fresh.media.medium().read(path) == data
    fresh.launch()
    fresh.key(890, 6)
    start, size = struct.unpack_from(">II", data, 84)
    verify(fresh.screen(1, "restart"), Image.open(BytesIO(data[start:start + size])).convert("RGB"))
    fresh.shutter(True)
    assert "DSCF0002.RAF" in fresh.media.medium().tree()
    print("PASS  Stock power-off, cold boot, retained LCD and RAW, Review and second RAW")


def brightness():
    camera = Camera()
    camera.launch()
    def setting():
        return camera.b.read_memory(0xcb6906, 1)[0]

    original = setting()
    assert original & 15 == 5
    previous = 0
    for level in (2, -2, -1, 1, 0):
        returned = camera.field("returns")
        camera.key(100)
        camera.key(400, 8)
        camera.dial(level - previous)
        camera.key(100)
        camera.advance(4000, lambda: camera.field("phase") == 2 and camera.field("returns") > returned)
        camera.advance(150)
        assert setting() == original + level, (level, hex(setting()))
        assert camera.word(0xcbf170) == 0
        previous = level
    camera.key(100)
    camera.key(400, 8)
    camera.dial(1)
    camera.key(650)
    camera.shutter(False)
    assert setting() == original
    print("PASS  All five LCD settings, readback, cancel and half-press")


def sequence():
    """Shoot again while the JPEG is still decoding, then change formats."""
    camera = Camera()
    camera.launch()
    camera.key(890, 6)
    camera.screen(1, "empty", count=0)
    camera.key(650)
    assert camera.word(TRACE) == 0
    quality = camera.word(0xcbf164)
    camera.key(100)
    camera.dial(1)
    camera.key(650)
    assert camera.word(TRACE) == 0 and camera.word(0xcbf170) == 0
    camera.shutter(True)
    camera.key(890, 6)
    camera.advance(3000, lambda: camera.word(TRACE + 36) > 0)
    assert camera.word(TRACE) == 101
    camera.shutter(True)
    assert "DSCF0002.JPG" in camera.media.medium().tree()
    camera.setup("raw")
    camera.shutter(True)
    paths = camera.media.medium().tree()
    assert "DSCF0003.RAF" in paths and "DSCF0003.JPG" not in paths
    camera.setup("jpeg")
    camera.shutter(True)
    paths = camera.media.medium().tree()
    assert "DSCF0004.JPG" in paths and "DSCF0004.RAF" not in paths
    assert camera.word(0xcbf170) == 0
    assert camera.word(0xcbf164) == quality
    camera.key(890, 6)
    camera.advance(3000, lambda: camera.word(TRACE + 36) > 0)
    camera.key(650)
    grid = camera.screen(2, "sequence-grid", count=4)
    for slot, file in enumerate(("0004.JPG", "0003.RAF", "0002.JPG", "0001.JPG")):
        data = camera.media.medium().read("DCIM/100_FUJI/DSCF" + file)
        if file.endswith("RAF"):
            start, size = struct.unpack_from(">II", data, 84)
            data = data[start:start + size]
        x = 24 + 170 * slot
        verify(grid.crop((x, 24, x + 162, 132)), Image.open(BytesIO(data)).convert("RGB"))
    camera.key(650)
    assert camera.word(TRACE) == 0
    print("PASS  Empty card, cancel, shutter during decode, JPEG to RAW to JPEG, mixed grid")


if __name__ == "__main__":
    for mode in sys.argv[1:] or FORMATS:
        if mode == "restart":
            restart()
        elif mode == "brightness":
            brightness()
        elif mode == "sequence":
            sequence()
        else:
            run(mode)
