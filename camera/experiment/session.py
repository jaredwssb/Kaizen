"""X-E2 4.11 stock boot, Kaizen Setup, capture, playback and return to shooting.

Run via make session-run. Requires the local reference emulator and private
firmware inputs. Only the emulated board is accessed.
"""
import asyncio
from datetime import datetime
import fcntl
import json
from io import BytesIO
import math
import os
from pathlib import Path
import plistlib
import random
import re
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory

from PIL import Image, ImageChops, ImageDraw, ImageStat

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "build/kaizen/session"
sys.path[:0] = [str(ROOT / "camera/usb-dev"), str(Path.cwd())]

import kaizen
from emulator.boards.service_rehearsal import _inputs as switch
from emulator.viewer.camera_catalog import CameraCatalog
from tools import firmware_registry as registry
from tools.bringup import strict_rec, emulator_target
from tools.bringup.probe_plan import prepare
from tools.bringup.reference_inputs import firmware_document
from tools.emulator.prepare.card import CardFiles
from fujimod._native.emulator import CardMedium
from tools.emulator_workflow.scene import load_scene
from tools.raw_exposure.remote import connect_controls
from tools.verify_sd_boot_v1_emulator import hold_contacts

FID = "xe2-411"
TRACE = 0x395400
# TRACE 19: who takes the photos. Fuji does it in the build for the camera, and here until a test says otherwise.
MECHANICAL, ELECTRONIC, FUJI = 0, 1, 2
# The live picture is whole 14 ms after the middle of its exposure. The emulator takes each at one moment, and without this it
# is slower than the sensor and leaves two of three out.
PICTURE_TICKS = 14 * 12000
FUJI_SCENE = 0x15D6130  # How bright the scene was when Fuji last measured it
SETTINGS = 0xcb6788  # Fuji's stored ones, by the offsets of settings.generated.json.
FORMATS = ("jpeg", "raw", "both")
DRIVES = {0: 0, "burst": 1, 2: 2, 10: 3}  # by the seconds of the self-timer
SPEEDS = dict(zip("B T 4 8 15 30 60 125 180 250 500 1000 2000 4000 A".split(), range(1, 16)))


def watch(board, *ranges):
    """What the program writes to these registers from now on, for `written`."""
    native = board.native if hasattr(board.native, "transaction_watch_begin") else board._native
    native.transaction_watch_begin(list(ranges), 400000)


def written(board):
    """[(ms, address, value)]"""
    native = board.native if hasattr(board.native, "transaction_watch_end") else board._native
    seen = json.loads(native.transaction_watch_end())
    assert not seen["omitted"]
    return [(one["tick"] / 12000, one["address"], one["value"]) for one in seen["transactions"] if one["operation"] == "write"]


class Camera:
    def __init__(self, previous=None, *, continuous=False, free_clusters=None, locked=False, files=None, lens=None, fast=None,
                 watched=()):
        doc = firmware_document(registry.load(FID))
        recipe = emulator_target.RECIPES[FID]
        def restore(board):
            previous.b.retain_persistent_media(board)
            CardFiles.for_board(board).retain(CardFiles.for_board(previous.b).medium(), True, False)

        def fill(board):
            card = CardFiles.for_board(board)
            card.retain(filled(card.medium(), free_clusters), True, False)

        def lock(board):
            card = CardFiles.for_board(board)
            card.board.native.card_contacts(card.name, True, True)

        def observe(board):
            change = restore if previous else fill if free_clusters else lock if locked else None
            if change:
                change(board)
            if watched:
                watch(board, *watched)

        self.b = asyncio.run(strict_rec.boot(
            doc, prepare(FID), {}, stock_card=True, card_present=True,
            cold_observer=observe,
            option_overlay_id=recipe.still_option_overlay_id, instruction_limit=1_200_000_000, card_files=files,
            # Continuous drive waits for a face result on every frame. A single
            # electronic shot stalls if the virtual detector gives one early.
            stock_face_results=continuous, stock_lens=lens, card_high_speed=fast))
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

    def key(self, value, channel=9, hold_ms=40):
        session = self.b.session
        for adc in ("adc", "keys_adc", "boot_adc"):
            try:
                samples = list(session.adc_samples(adc))
                break
            except Exception:
                continue
        else:
            raise RuntimeError("No ADC on board")
        for voltage, duration in ((value, hold_ms), (1023, 60)):
            samples[channel] = voltage
            session.set_adc_samples(adc, samples)
            self.advance(duration)

    def dial(self, steps):
        for phase in ((2, 0, 1, 3) if steps > 0 else (1, 0, 2, 3)) * abs(steps):
            self.pin(8, phase & 1, 3)
            self.pin(9, phase >> 1, 3)
            self.advance(6)
        self.advance(60)

    def names(self):
        return list(dict.fromkeys(re.findall(r"[\w.]+\.\w+", json.dumps(self.media.medium().tree()))))

    def launch(self, *, electronic=False, slowest=0):
        assert self.word(0xf9ecf4) == 0xeaffff23
        self.b.write_memory(kaizen.HOME, (OUT / "resident.bin").read_bytes())
        self.b.write_memory(0x620000, bytes(0x2000))
        state = bytearray(kaizen.STATE_BYTES)
        struct.pack_into("<4I", state, 0, 0x4b5a4e52, 0, 3000, 0)
        struct.pack_into("<I", state, 0xc8 + 4 * kaizen.UI.index("stay"), 1)
        self.b.write_memory(kaizen.STATE, bytes(state))
        self.files = self.kept()[3] if "KAIZEN.SET" in self.media.medium().tree() else 0
        self.b.write_memory(TRACE, bytes(76) + struct.pack("<I", FUJI) + bytes(24))
        self.b.write_memory(0x391000, (OUT / "launch.bin").read_bytes())
        self.b.write_memory(0x393000, struct.pack("<3I", electronic, 0, slowest))
        branch = 0xea000000 | (((0x391000 - 0xf9ecf4 - 8) >> 2) & 0xffffff)
        self.b.write_memory(0xf9ecf4, struct.pack("<I", branch))
        self.pin(2, 0)
        self.advance(150)
        self.pin(2, 1)
        # Kaizen's task waits. The half-press and the settings make Fuji set up live view again.
        self.advance(600)
        self.b.write_memory(kaizen.STATE + 4 * kaizen.FIELDS.index("go"), struct.pack("<I", 1))
        self.advance(900)
        assert self.word(0x393004) == 100 and self.field("phase") == 2 and self.field("look")
        assert self.word(0xf9ecf4) == 0xeaffff23

    def half(self, address):
        return int.from_bytes(self.b.read_memory(address, 2), "little", signed=True)

    def brightness(self):
        """What Kaizen's light says about the scene, on Fuji's scale: 100 per stop, more for a brighter one."""
        light = self.field("lines") * 4095 / self.field("rest") * self.field("times") / 512
        return 1410.6 - 100 * math.log2(light)

    def mean_y(self):
        """Both Y samples of each pair in the live picture, not what Kaizen says about it."""
        frame = self.b.read_memory(self.word(0xc7c180) & 0x3ffffff0, 720 * 480 * 2)
        return (sum(frame[::4]) + sum(frame[1::4])) / (720 * 480)

    def live_frames(self, ms):
        """How many different sensor frames reach the live picture."""
        seen = set()
        for _ in range(ms // 10):
            self.advance(10)
            for bank in json.loads(self.b.native.device_states("image-output-channel")):
                seen.add((bank[0] if isinstance(bank, list) else bank)["source_frame"])
        return len(seen - {None})

    def speed(self, speed):
        self.b.session.set_position("shutter_speed_dial", speed)
        self.advance(1000)
        assert self.field("speed") == SPEEDS[speed] and self.field("phase") == 2

    def quick_menu(self, row):
        self.pin(5, 0, 4)
        self.advance(60)
        self.pin(5, 1, 4)
        self.advance(500)
        for _ in range(row):
            self.key(400, 8)
        assert self.field("menu") == 1 and self.field("row") == row

    def setup(self, mode):
        """Kaizen's own setting. Nothing of Fuji's is needed for it."""
        returned = self.field("returns")
        self.key(100)
        assert self.word(TRACE) == 4
        self.dial(FORMATS.index(mode) - self.files)
        self.key(100)
        self.files = FORMATS.index(mode)
        self.advance(100)
        assert self.word(TRACE) == 0 and not self.field("crashes") and self.field("returns") == returned

    def kept(self):
        """What the card has: look, ISO, timer, files and brightness of the newest record."""
        data = self.media.medium().read("KAIZEN.SET")
        records = [data[at:at + 512] for at in (0, 512) if data[at:at + 8] in (b"KAIZEN 1", b"KAIZEN 2")]
        return tuple(max(records, key=lambda r: struct.unpack_from("<I", r, 8))[12:17])

    def shutter(self, capture, hold_ms=150, timeout_ms=8000, half_ms=350):
        returned = self.field("returns")
        self.pin(2, 0)
        self.advance(half_ms)
        if capture:
            self.pin(3, 0)
            self.advance(hold_ms)
            assert self.field("phase") == 5 and self.field("returns") == returned
            self.pin(3, 1)
        self.pin(2, 1)
        self.advance(timeout_ms, lambda: self.field("phase") == 2 and self.field("returns") > returned)
        self.advance(200)
        assert not self.field("crashes") and not self.field("unrestored")
        assert self.field("returns") == returned + 1
        assert self.word(0xf9ecf4) == 0xeaffff23 and self.word(0x10e3658) == 0xe92d4830
        assert not self.media.state()["busy"]

    def jpeg(self, number):
        data = self.media.medium().read(f"DCIM/100_FUJI/DSCF{number:04}.JPG")
        picture = Image.open(BytesIO(data))
        picture.load()
        assert picture.size == (4896, 3264)
        return picture

    def screen(self, view, name, count=1):
        self.advance(30000, lambda: self.word(TRACE) == view)
        assert self.word(TRACE + 4) == 0 and self.word(TRACE + 8) == count
        address = self.word(0xc7c1f4) & 0x3fffffff
        data = bytes(self.b.read_memory(address, 720 * 480 * 4))
        frame = Image.frombytes("RGBA", (720, 480), data, "raw", "ABGR").convert("RGB")
        frame.save(OUT / (name + ".png"))
        return frame

    def work(self, ms=1000):
        """How many instructions both cores need for a ms."""
        before = self.b.instructions, self.b.virtual_ticks
        self.advance(ms)
        return (self.b.instructions - before[0]) * 12000 / (self.b.virtual_ticks - before[1])

    def noticed(self, name=None):
        """Whether anything is orange above the shooting line."""
        panel = self.b.read_memory(self.word(0xc7c1f4) & 0x3fffffff, 720 * 480 * 4)
        screen = Image.frombytes("RGBA", (720, 480), bytes(panel), "raw", "ABGR")
        if name:
            screen.save(OUT / (name + ".png"))
        return any(color == (255, 106, 19, 255) for _, color in screen.crop((24, 380, 400, 420)).getcolors(1 << 16))


def verify(frame, photo, detail=False):
    """The middle at 100 %, or all of the photo in its own shape with black around it."""
    if detail:
        x, y = (photo.width - 720) // 2, (photo.height - 480) // 2
        expected = photo.crop((x, y, x + 720, y + 480))
    else:
        wide, high = frame.size
        size = min(wide, photo.width * high // photo.height), min(high, photo.height * wide // photo.width)
        if max(wide - size[0], high - size[1]) < 2:  # The frame has the photo's shape already.
            size = frame.size
        at = (wide - size[0]) // 2, (high - size[1]) // 2
        around = frame.copy()
        around.paste(0, (*at, at[0] + size[0], at[1] + size[1]))
        assert not around.getbbox(), (size, around.getbbox())
        expected = Image.new("RGB", frame.size)
        expected.paste(photo.resize(size, Image.Resampling.BOX), at)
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
    print(f"PASS  {mode} capture, SD playback, grid and shutter return", flush=True)


def told(camera, act):
    """What the decoder and the scaler are told, without the places in RAM."""
    native = camera.b.native if hasattr(camera.b.native, "transaction_watch_begin") else camera.b._native
    clocks = [0xfff88014, 0xfff88018, 0xfff88030]
    native.transaction_watch_begin([(0xfff63000, 0xfff63200), (0xfff65000, 0xfff65200),
                                    *((at, at + 4) for at in clocks)], 100000)
    act()
    seen = native.transaction_watch_end()
    seen = json.loads(seen) if isinstance(seen, (str, bytes)) else seen
    assert not seen["omitted"]
    for clock in clocks:  # They are left as they were.
        values = [one["value"] for one in seen["transactions"] if one["address"] == clock]
        assert len(set(values)) > 1 and values[0] == values[-1], hex(clock)
    return [(one["address"], one["value"]) for one in seen["transactions"] if one["operation"] == "write"
            and one["address"] not in (*clocks, 0xfff63100, 0xfff6310c, 0xfff65010, 0xfff6501c)]


def as_told(ours, theirs, data):
    """Kaizen's writes are among those of Fuji's playback, in the same order."""
    lengths = [[value for at, value in part if at == 0xfff63110][-1] for part in (ours, theirs)]
    # Fuji counts a few bytes in front of a RAF's preview too.
    assert lengths[0] == len(data) and lengths[1] - lengths[0] in range(128)
    ours, theirs = ([one for one in part if one[0] != 0xfff63110] for part in (ours, theirs))
    assert len(ours) > 60 and any(theirs[i:i + len(ours)] == ours for i in range(len(theirs))), (len(ours), len(theirs))
    print(f"{len(data):,} bytes: {len(ours) + 1} writes like Fuji's", flush=True)


def leave(camera):
    camera.pin(9, 0, 2)  # Fn2 exits Kaizen.
    camera.advance(120)
    camera.pin(9, 1, 2)
    camera.advance(3000)


def review():
    """Review opens JPEGs and the previews of RAFs with Fuji's hardware, as Fuji's playback does, or without it."""
    camera = Camera()
    camera.launch(electronic=True)
    camera.speed("30")  # A long file.
    camera.shutter(True)
    camera.setup("raw")
    camera.shutter(True)
    opened, medium = lambda: camera.word(TRACE + 100), camera.media.medium()
    data = medium.read("DCIM/100_FUJI/DSCF0002.RAF")
    start, size = struct.unpack_from(">II", data, 84)
    files = data[start:start + size], medium.read("DCIM/100_FUJI/DSCF0001.JPG")
    photos = [Image.open(BytesIO(data)).convert("RGB") for data in files]

    def timed(act):
        """Until the sharp picture is there, from the first contact."""
        camera.b.write_memory(TRACE, struct.pack("<I", 255))
        begin = camera.b.virtual_ticks
        act()
        camera.advance(6000, lambda: camera.word(TRACE) in (1, 3))
        return (camera.b.virtual_ticks - begin) / 12000

    kaizen, times = [], {}
    kaizen.append(told(camera, lambda: timed(lambda: camera.key(890, 6))))
    verify(camera.screen(1, "review-raf", count=2), photos[0])
    kaizen.append(told(camera, lambda: times.update(hardware=timed(lambda: camera.dial(1)))))
    verify(camera.screen(1, "review-jpeg", count=2), photos[1])
    assert opened() == 2
    # To 100 % and back without the card.
    reads = camera.word(TRACE + 32)
    camera.key(100)
    verify(camera.screen(3, "review-detail", count=2), photos[1], detail=True)
    camera.key(650)
    verify(camera.screen(1, "review-back", count=2), photos[1])
    assert opened() == 2 and camera.word(TRACE + 32) == reads
    # The same without the hardware.
    camera.key(890, 6)
    assert camera.word(TRACE) == 0
    Stills(camera, ELECTRONIC).hardware(1)
    timed(lambda: camera.key(890, 6))
    verify(camera.screen(1, "review-raf-alone", count=2), photos[0])
    times["alone"] = timed(lambda: camera.dial(1))
    verify(camera.screen(1, "review-jpeg-alone", count=2), photos[1])
    camera.key(100)
    verify(camera.screen(3, "review-detail-alone", count=2), photos[1], detail=True)
    assert opened() == 2
    camera.key(890, 6)
    leave(camera)

    def fuji(act):
        act()
        camera.advance(1500)
    fujis = [told(camera, lambda: fuji(lambda: camera.key(890, 6, hold_ms=300))),
             told(camera, lambda: fuji(lambda: camera.dial(1)))]
    for ours, theirs, data in zip(kaizen, fujis, files):
        as_told(ours, theirs, data)
    print(f"Next photo sharp after {times['hardware']:.0f} ms, or {times['alone']:.0f} ms without the hardware", flush=True)
    assert times["hardware"] < 200
    print("PASS  Fuji's hardware opens photos in Review, and Kaizen does without it")


def review_shapes():
    """16:9 and square photos keep their shape in Review, as in Fuji's playback."""
    camera = Camera()
    camera.launch()  # This lets Fuji take photos without a lens.
    leave(camera)
    tree, files = lambda: camera.media.medium().tree(), []
    for number, shape in enumerate(((4896, 2760), (3264, 3264)), 1):
        # Fuji's Q menu: the size is the second in the second row, where it opens the next time. A
        # click goes to the next shape.
        camera.pin(5, 0, 4)
        camera.advance(80)
        camera.pin(5, 1, 4)
        camera.advance(500)
        for selector in (400, 835) if number == 1 else ():
            camera.key(selector, 8, hold_ms=100)  # Fuji does not see every press of 40 ms.
            camera.advance(300)
        camera.dial(1)
        camera.advance(300)
        camera.pin(2, 0)  # A half-press closes the menu.
        camera.advance(300)
        camera.pin(2, 1)
        camera.advance(600)
        camera.pin(2, 0)
        camera.advance(350)
        camera.pin(3, 0)
        camera.advance(150)
        camera.pin(3, 1)
        camera.pin(2, 1)
        path = f"DCIM/100_FUJI/DSCF{number:04}.JPG"
        camera.advance(8000, lambda: path in tree() and not camera.media.state()["busy"])
        camera.advance(1500)
        files.append(camera.media.medium().read(path))
        size = Image.open(BytesIO(files[-1])).size
        assert size == shape, (number, size)
    files.reverse()  # The newest is the first.
    photos = [Image.open(BytesIO(data)).convert("RGB") for data in files]
    camera.launch()

    def pictures(name):
        """Thumbnails are checked in the grid, which has nothing else."""
        seen = []
        for number, (photo, act) in enumerate(zip(photos, (lambda: camera.key(890, 6), lambda: camera.dial(1)))):
            camera.b.write_memory(TRACE, struct.pack("<I", 255))
            seen.append(told(camera, lambda: (act(), camera.advance(6000, lambda: camera.word(TRACE) == 1))) if name == "shape"
                        else act())
            verify(camera.screen(1, f"review-{name}-{number}", count=2), photo)
            camera.key(100)
            verify(camera.screen(3, f"review-{name}-{number}-detail", count=2), photo, detail=True)
            camera.key(650)
            verify(camera.screen(1, f"review-{name}-{number}-back", count=2), photo)
        camera.key(650)
        grid = camera.screen(2, f"review-{name}-grid", count=2)
        for slot, photo in enumerate(photos):
            verify(grid.crop((24 + 170 * slot, 24, 186 + 170 * slot, 132)), photo)
        camera.key(650)
        assert camera.word(TRACE) == 0
        return seen

    kaizen = pictures("shape")
    assert camera.word(TRACE + 100) == 2
    Stills(camera).hardware(1)
    pictures("shape-alone")
    assert camera.word(TRACE + 100) == 2
    leave(camera)
    for number, (data, ours) in enumerate(zip(files, kaizen)):
        act = (lambda: camera.dial(1)) if number else lambda: camera.key(890, 6, hold_ms=300)
        as_told(ours, told(camera, lambda: (act(), camera.advance(1500))), data)
    print("PASS  16:9 and square photos keep their shape, with and without the hardware and in the grid")


def review_others():
    """The hardware gets only files like those of Fuji's cameras. Others open too, and do not end its use."""
    def picture(width, height, mode="RGB"):
        parts = [Image.linear_gradient("L").rotate(turn).resize((width, height)) for turn in (0, 90, 180)]
        image = Image.merge("RGB", parts)
        image.paste((250, 40, 30), (width // 2 - 200, height // 2 - 100, width // 2 + 60, height // 2 + 90))
        return image.convert(mode)

    made = [(picture(2448, 1632), 2), (picture(6400, 1440), 1), (picture(1600, 1200, "L"), 0), (picture(1620, 1080), 1),
            (picture(4896, 2760), 1), (picture(3264, 3264), 1), (picture(9600, 1440), 1)]
    files = {}
    for number, (image, sampling) in enumerate(made, 1):
        data = BytesIO()
        image.save(data, "JPEG", quality=95, subsampling=sampling)
        files[f"DCIM/100_FUJI/DSCF{number:04}.JPG"] = data.getvalue()
    camera = Camera(files=files)
    camera.launch()
    opened = 0
    for number, hardware in ((7, 0), (6, 1), (5, 1), (4, 0), (3, 0), (2, 1), (1, 0), (2, 1), (3, 0), (4, 0), (5, 1)):
        camera.b.write_memory(TRACE, struct.pack("<I", 255))
        if number == len(made):
            camera.key(890, 6)
        else:
            camera.dial(1 if number < before else -1)
        before, opened = number, opened + hardware
        photo = Image.open(BytesIO(files[f"DCIM/100_FUJI/DSCF{number:04}.JPG"])).convert("RGB")
        verify(camera.screen(1, f"review-other-{number}", count=7), photo)
        assert camera.word(TRACE + 100) == opened, number
    camera.key(100)
    verify(camera.screen(3, "review-other-detail", count=7), photo, detail=True)
    print("PASS  4:2:0, gray, odd sizes and the longest panorama open without the hardware, others with it")


def handoff():
    camera = Camera()
    camera.launch()
    camera.quick_menu(0)
    camera.dial(-2)  # Silver
    camera.key(100)
    assert camera.field("committed") == 5
    # Right after a turn of the dial, and once the live picture has followed.
    for number, (speed, delay) in enumerate((("125", 30), ("60", 300), ("125", 850)), 1):
        camera.b.session.set_position("shutter_speed_dial", speed)
        camera.advance(delay)
        assert camera.field("phase") == 2 and camera.field("returns") == number - 1
        camera.shutter(True)
        assert camera.field("photos") == number and camera.field("committed") == 5
        picture = camera.jpeg(number)
        assert abs(float(picture.getexif().get_ifd(34665)[33434]) * int(speed) - 1) < 0.04
        red, green, blue = picture.split()
        assert not ImageChops.difference(red, green).getbbox()
        assert not ImageChops.difference(red, blue).getbbox()
        assert ImageStat.Stat(green).stddev[0] > 5
    # The same from Kaizen's own still, although Fuji is set to the mechanical shutter.
    stills = Stills(camera)
    camera.setup("both")
    data = stills.take(4, ("JPG", "DNG"))[1]
    assert Image.open(BytesIO(data)).getexif().get_ifd(34665)[65000] == 5
    camera.key(890, 6)
    photo = camera.screen(1, "silver-still", count=4)
    camera.key(100)
    detail = camera.screen(3, "silver-detail", count=4)
    for shown in (photo, detail, camera.jpeg(4).convert("RGB")):
        red, green, blue = shown.split()
        assert not ImageChops.difference(red, green).getbbox()
        assert not ImageChops.difference(red, blue).getbbox()
        assert ImageStat.Stat(green).stddev[0] > 5
    print("PASS  Silver reaches Fuji's JPEGs at any time after the dial, and Kaizen's still")


def timers():
    camera = Camera()
    camera.launch()
    durations = []
    for number, seconds in enumerate((2, 10, 0), 1):
        choose_drive(camera, seconds)
        start = camera.b.virtual_ticks
        camera.shutter(True, timeout_ms=seconds * 1000 + 8000)
        durations.append((camera.b.virtual_ticks - start) / 12_000_000)
        assert camera.field("photos") == number and camera.field("drive_kept") == DRIVES[seconds]
        camera.jpeg(number)
    # Compare with an untimed shot on the same board, including card writes.
    assert abs(durations[1] - durations[0] - 8) < 0.3, durations
    added = [round(elapsed - durations[-1], 2) for elapsed in durations[:2]]
    assert abs(added[0] - 2) < 0.25 and abs(added[1] - 10) < 0.25, added
    print(f"PASS  Self-timer selection and return to normal shooting. Added seconds {added}")


def preview():
    """The live picture follows the dial and the ISO without Fuji. Its photo has the same settings."""
    camera = Camera()
    camera.launch()
    returned = camera.field("returns")

    def shown(label):
        camera.advance(900)
        mean = camera.mean_y()
        assert abs(mean - camera.field("luma")) < 5
        assert camera.field("returns") == returned and not camera.field("trouble")
        print(f"{label}, mean Y {mean:.1f}", flush=True)
        return mean

    # Pass through 1/250 without stopping.
    camera.b.session.set_position("shutter_speed_dial", "250")
    camera.advance(120)
    camera.b.session.set_position("shutter_speed_dial", "125")
    mid = shown("1/125 ISO 200")
    camera.b.session.set_position("shutter_speed_dial", "1000")
    dark = shown("1/1000 ISO 200")
    camera.b.session.set_position("shutter_speed_dial", "60")
    light = shown("1/60 ISO 200")
    assert dark + 10 < mid < light - 10

    for confirm in (False, True):
        camera.quick_menu(1)
        camera.dial(2)
        assert camera.field("iso") == 3 and camera.field("iso_kept") == 1
        assert shown("1/60, trying ISO 800") > light + 15
        camera.key(100 if confirm else 650)
        kept = shown("After OK" if confirm else "After BACK")
        assert camera.field("iso") == camera.field("iso_kept") == (3 if confirm else 1)
        assert kept > light + 15 if confirm else abs(kept - light) < 2
    assert "DSCF" not in camera.media.medium().tree()
    camera.shutter(True)
    tags = camera.jpeg(1).getexif().get_ifd(34665)
    assert tags[34855] == 800 and abs(float(tags[33434]) - 1 / 60) < 0.001
    print("PASS  Live pixels follow shutter and ISO, cancel leaves ISO alone, capture agrees")


def taken_by_both(camera, stills, number, speed):
    """Fuji's photo and Kaizen's own with this dial. Their ISO, time and brightness, after the live picture's."""
    camera.speed(speed)
    live, isos, times, light = camera.mean_y(), [], [], []
    for own in (False, True):
        number += 1
        stills.native(own)
        if own:
            stills.take(number, ("JPG",))
        else:
            camera.shutter(True)
        picture = camera.jpeg(number)
        tags = picture.getexif().get_ifd(34665)
        isos.append(tags[34855])
        times.append(float(tags[33434]))
        light.append(ImageStat.Stat(picture.convert("L")).mean[0])
    print(f"1/{speed} s: Fuji ISO {isos[0]}, Kaizen ISO {isos[1]}, 1/{1 / times[0]:.0f} and 1/{1 / times[1]:.0f} s, "
          f"mean Y {live:.0f} live, {light[0]:.0f} and {light[1]:.0f} in the photos", flush=True)
    return number, isos, times, [live, *light]


LUMA, LUMA_BRIGHT = 106, 116  # the live picture of the gray scene, indoors and in daylight. Such an even gray gets more light there


def auto_iso():
    """Kaizen's Auto is the Auto ISO that was last used in Fuji's menu, and goes as far as the look says."""
    camera = Camera()
    fuji_iso = lambda: camera.word(0xcbf18c)  # 1 to 5 is Auto up to 400, 800 and so on.
    # Fuji's Q menu: ISO is next to the custom settings, AUTO2 is three clicks from 200.
    camera.pin(5, 0, 4)
    camera.advance(80)
    camera.pin(5, 1, 4)
    camera.advance(500)
    camera.key(835, 8)
    camera.advance(300)
    camera.dial(3)
    camera.advance(300)
    camera.pin(2, 0)  # A half-press closes the menu.
    camera.advance(300)
    camera.pin(2, 1)
    camera.advance(600)
    assert not camera.word(0xca7e28) and fuji_iso() == 3
    limits = lambda: [camera.b.read_memory(SETTINGS + at, 1)[0] >> 5 for at in (351, 350, 347)]
    before = limits()
    camera.launch(electronic=True)
    assert camera.field("iso_kept") == 0
    stills, number = Stills(camera, ELECTRONIC), 0
    camera.setup("jpeg")
    for choice, speeds in ((2, ("125",)), (-2, ("15", "60", "125", "1000"))):
        camera.quick_menu(1)
        camera.dial(choice)
        camera.key(100)
        for speed in speeds:
            number, isos, _, light = taken_by_both(camera, stills, number, speed)
            assert fuji_iso() == (13 if choice > 0 else 4)
            if choice > 0:
                assert isos == [400, 400]
            else:
                assert all(200 <= iso <= 3200 for iso in isos)
                if speed == "1000":  # Too dark for the limit, which the live picture shows.
                    assert isos[0] == 3200 and isos[1] > 3100 and max(light) - min(light) < 3
    changed = [i + 1 for i, both in enumerate(zip(before, limits())) if both[0] != both[1]]
    assert changed == [2], (before, limits())
    print("PASS  Fuji's photos get Auto ISO, the same one as before, and both stop where the look says")


def metering(scenes):
    """Kaizen's Auto gives a scene as much light as Fuji's does. The look, the last photo and what came before do
    not change that, and exposure compensation adds to it."""
    import numpy
    camera = Camera()
    camera.launch(electronic=True)
    stills, number = Stills(camera, ELECTRONIC), 0
    camera.setup("raw")
    camera.quick_menu(1)
    camera.dial(-1)
    camera.key(100)
    camera.speed("125")

    def live():
        camera.advance(700)
        return numpy.log2(camera.field("lines") * camera.field("times") / camera.field("rest"))

    def photos():
        """In stops, by how much Kaizen's is brighter than Fuji's, and how bright that one is.

        Kaizen's own light may move by its step of an eighth between the two; that does not count.
        """
        nonlocal number
        number += 2
        stills.native(False)
        camera.shutter(False)  # Fuji reads the card again after Kaizen's photo, and meters late then.
        live()
        asked = camera.brightness()
        camera.shutter(True)
        moved = (asked - camera.brightness()) / 100
        assert abs(moved) < 0.2
        fuji = camera.media.medium().read(f"DCIM/100_FUJI/DSCF{number - 1:04}.RAF")
        stills.native(True)
        own = stills.take(number)
        light = [numpy.log2(developed(data)[0] + 1.0) for data in (own, fuji)]
        return float(numpy.median(light[0] - light[1])) - moved, float(numpy.median(light[1]))

    if scenes:
        # Fuji meters for itself after a turned dial, so that comes before. The orange room is last: next to Fuji's
        # software the white balance stays what Fuji measured last, and no wall is gray with that of a room before.
        stills.native(False)
        camera.shutter(True)
        number = 1
        album = ROOT / "apps/web/public/features/playback/img"
        for name in ("16", "74", "a gray wall", "against the light", "iv4"):
            if name[0] == "a":
                photo = Image.new("RGB", (720, 480), (124,) * 3 if "wall" in name else (203,) * 3)
                if "light" in name:
                    ImageDraw.Draw(photo).ellipse((250, 130, 470, 350), fill=(63,) * 3)
            else:
                photo = Image.open(album / f"{name}.webp").convert("RGB")
                wide = min(photo.width, photo.height * 3 // 2)
                left, top = (photo.width - wide) // 2, (photo.height - wide * 2 // 3) // 2
                photo = photo.crop((left, top, left + wide, top + wide * 2 // 3)).resize((720, 480))
            camera.b.set_scene_rgb(720, 480, photo.tobytes(), white_luminance=24)
            live()
            shown = camera.brightness()
            off, _ = photos()
            # By now Fuji's software has had the scene in its own live picture.
            alone = (camera.half(FUJI_SCENE) - shown) / 100
            print(f"Scene {name}: photos {off:+.2f} stops apart, Fuji alone would give {-alone:+.2f}", flush=True)
            assert abs(off) < 0.1 and abs(alone) < 0.15
        print("PASS  Kaizen gives real scenes the light that Fuji does")
        return

    usual = live()
    camera.speed("15")
    assert live() > usual + 0.5  # At ISO 200 this is too long.
    stills.native(False)
    camera.shutter(True)
    number = 1
    camera.speed("125")
    after, looks = live(), []
    for _ in range(6):
        camera.quick_menu(0)
        camera.dial(1)
        camera.key(100)
        looks.append(live())
    print("Live light in stops, after a photo with too much:", round(after - usual, 2),
          "and with the other looks:", *(f"{x - usual:.2f}" for x in looks), flush=True)
    assert max(abs(x - usual) for x in (after, *looks)) < 0.15
    camera.quick_menu(0)
    camera.dial(-6)
    camera.key(100)
    seen = []
    for dial in ("0", "+1", "-1"):
        camera.b.session.set_position("exposure_compensation_dial", dial)
        live()
        off, light = photos()
        seen.append(light + off)
        print(f"Compensation {dial}: {seen[-1] - seen[0]:+.2f} stops, {off:+.2f} against Fuji", flush=True)
        assert abs(off) < 0.1
    assert abs(seen[1] - seen[0] - 1) < 0.25 and abs(seen[2] - seen[0] + 1) < 0.25
    print("PASS  Kaizen meters like Fuji, whatever the look and what came before")


def light_changes():
    """Fuji's next photo gets the light that Kaizen's picture has, however the scene has changed since Fuji
    last saw it, and whenever the button comes. Fuji also learns only then that the speed dial has turned."""
    camera = Camera()
    camera.launch(electronic=True)
    stills = Stills(camera, ELECTRONIC)
    stills.native(False)
    camera.quick_menu(1)
    camera.dial(-1)
    camera.key(100)
    camera.speed("125")

    def scene(light):
        camera.b.set_scene_rgb(6, 4, bytes(v for i in range(24) for v in [60 + 5 * i] * 3), white_luminance=light)
        camera.advance(700)

    scene(24)
    camera.shutter(True)
    off = []
    for i, light in enumerate((6, 24, 12, 48, 14, 11, 24, 8, 30, 12, 20, 16)):
        scene(light)
        camera.advance(7 * i % 19)  # at another point of Fuji's frame, which takes 18.3 ms
        shown, returned = camera.brightness(), camera.field("returns")
        assert camera.word(0x1654e4c) != 0x3f00     # Kaizen came between two of Fuji's measurements
        camera.pin(2, 0)
        camera.advance(150)
        off.append((camera.half(FUJI_SCENE) - shown) / 100)
        camera.pin(2, 1)
        camera.advance(4000, lambda: camera.field("phase") == 2 and camera.field("returns") > returned)
        camera.advance(100)
    print("Half-presses, in stops against the picture:", *(f"{x:+.2f}" for x in off), flush=True)
    # The live picture stays as it is up to an eighth of a stop.
    assert max(map(abs, off)) < 0.15 and abs(sum(off)) / len(off) < 0.05

    for number, (speed, half) in enumerate((("A", 200), ("125", 200), ("A", 0), ("125", 60)), 2):
        camera.b.session.set_position("shutter_speed_dial", speed)
        scene(10 * number)
        camera.shutter(True, half_ms=half)
        assert camera.media.medium().read(f"DCIM/100_FUJI/DSCF{number:04}.JPG")
        print(f"Dial at {speed}, full press after {half} ms: photo {number}", flush=True)
    print("PASS  Changed light and a turned dial reach Fuji before its next photo")


def look_range():
    """A look brings its Auto ISO and its dynamic range, to Fuji's photos and to Kaizen's own."""
    import numpy
    camera = Camera()
    setting = lambda: (camera.word(0xcbf18c), camera.word(0xcbf77c), camera.word(0xcbf1b8), camera.word(0xcbf194))
    camera.launch(electronic=True, slowest=4)  # 1/250 s for AUTO1, which goes from 200 to 800.
    stills, number, now = Stills(camera, ELECTRONIC), 0, [0, 0]
    assert setting() == (2, 10, 11, 1) and camera.field("iso_kept") == 0
    camera.setup("both")

    def choose(look, iso):
        for row, to in enumerate((look, iso)):
            if to != now[row]:
                camera.quick_menu(row)
                camera.dial(to - now[row])
                camera.key(100)
                now[row] = to

    def both(times):
        """A photo of each, with the same RAW data."""
        nonlocal number
        camera.advance(900)
        live, pictures, data = camera.mean_y(), [], []
        assert camera.field("times") == times
        for own in (False, True):
            number += 1
            stills.native(own)
            if own:
                stills.take(number, ("JPG", "DNG"))
            else:
                camera.shutter(True, timeout_ms=12000)
            pictures.append(camera.jpeg(number).convert("RGB"))
            data.append(stills.read(number, "DNG" if own else "RAF"))
        tags = [picture.getexif().get_ifd(34665) for picture in (camera.jpeg(number - 1), camera.jpeg(number))]
        assert tags[0][34855] == tags[1][34855]
        assert (developed(data[0])[0] == developed(data[1])[0]).all()
        light = [ImageStat.Stat(picture.convert("L")).mean[0] for picture in pictures]
        print(f"Look {now[0]}, ISO {tags[0][34855]}, times {times}: mean Y {live:.0f} live, {light[0]:.0f} and "
              f"{light[1]:.0f} in the photos, the same RAW data", flush=True)
        small = [picture.resize((1224, 816), Image.Resampling.BOX) for picture in pictures]
        verify(small[1], small[0])
        assert abs(light[0] - light[1]) < 3
        return pictures[1], data[1]

    # Pastel has 400 %, which needs ISO 800. With less of it, there is less range, for Fuji as well.
    camera.speed("125")
    choose(4, 3)
    photo, raw = both(2048)
    assert setting()[3] == 3 and Image.open(BytesIO(raw)).getexif()[50730] == 2
    first, = struct.unpack_from("<I", raw, 4)
    assert first == 8 and developed(raw)[0].max() < 4096
    choose(4, 2)
    both(1024)
    assert setting()[3] == 2
    # Kaizen's own work instead of the hardware's.
    choose(4, 3)
    stills.hardware(1)
    number += 1
    stills.native(True)
    stills.take(number, ("JPG", "DNG"))
    stills.hardware(0)
    verify(camera.jpeg(number).convert("RGB").resize((1224, 816), Image.Resampling.BOX),
           photo.resize((1224, 816), Image.Resampling.BOX))
    # The same light with 100 and 400 %: only the highlights are different, and they are all there.
    levels = []
    for iso, speed in ((1, "8"), (3, "30")):
        choose(4, iso)
        camera.speed(speed)
        number += 1
        stills.take(number, ("JPG", "DNG"))
        levels.append(numpy.asarray(camera.jpeg(number).convert("L").resize((612, 408), Image.Resampling.BOX)).astype(int))
    plain, wide = levels
    dark, white = plain < 120, plain >= plain.max() - 1
    print(f"White at 100 %: {white.mean():.1%}. There 400 % has levels {wide[white].min()} to {wide[white].max()}, "
          f"and below mid gray it differs by {abs(plain - wide)[dark].mean():.1f}", flush=True)
    assert white.mean() > 0.01 and numpy.ptp(wide[white]) > 10 and abs(plain - wide)[dark].mean() < 3

    # Auto. The shutter button right after OK: the photo has the new look with all that belongs to it.
    camera.speed("1000")
    stills.native(False)
    camera.setup("jpeg")
    for look, iso, wanted in ((3, 1600, (3, 10, 5, 1)), (4, 3200, (4, 16, 5, 3)), (1, 3200, (4, 13, 5, 2))):
        now[1] = camera.field("iso_kept")
        if now[1]:
            choose(now[0], 0)
        choose(look, 0)
        camera.shutter(True)
        number += 1
        assert setting() == wanted, setting()
        fuji = camera.jpeg(number)
        assert fuji.getexif().get_ifd(34665)[34855] == iso
        stills.native(True)
        number += 1
        stills.take(number, ("JPG",))
        stills.native(False)
        own = camera.jpeg(number)
        light = [camera.mean_y(), *(ImageStat.Stat(one.convert("L")).mean[0] for one in (fuji, own))]
        print(f"Look {look}: Auto up to {iso}, Kaizen ISO {own.getexif().get_ifd(34665)[34855]}, "
              f"mean Y {light[0]:.0f} live, {light[1]:.0f} and {light[2]:.0f} in the photos", flush=True)
        assert iso * 0.97 < own.getexif().get_ifd(34665)[34855] <= iso and max(light) - min(light) < 4
    # Not darker than the lowest ISO, even in more light than that needs.
    camera.speed("15")
    number += 1
    camera.shutter(True)
    assert camera.jpeg(number).getexif().get_ifd(34665)[34855] == 400
    # The speed dial at A: 1/60 s before more ISO.
    choose(0, 0)
    number, isos, times, _ = taken_by_both(camera, stills, number, "A")
    assert setting() == (4, 10, 5, 1) and all(abs(1 / time - 60) < 2 for time in times) and min(isos) > 200
    print("PASS  Each look has its Auto ISO and dynamic range, in Fuji's photos, Kaizen's stills and live")


def electronic():
    camera = Camera()
    camera.launch(electronic=True)
    for number, speed in enumerate(("125", "4000", "60"), 1):
        camera.b.session.set_position("shutter_speed_dial", speed)
        camera.advance(850)
        assert camera.field("phase") == 2
        camera.shutter(True)
        assert camera.field("photos") == number and not camera.word(0xcd3e78)
        shot = camera.jpeg(number).getexif().get_ifd(34665)[33434]
        assert abs(float(shot) * int(speed) - 1) < 0.04, shot
    print("PASS  Electronic shutter saves single shots at 1/125, 1/4000 and 1/60")


class Cold(Camera):
    """Kaizen alone, from the boot ROM on: the start block that is in the camera's flash since stage 1 finds it
    on the card. Fuji's software never runs."""
    def __init__(self, previous=None, *, flash=None, locked=False, lens=None, fast=None, watched=(), program=None, broken=(), contacts=()):
        """`flash` gives changes to the flash: (place, bytes) and (page, spare bytes) of each. `program` is another
        build than the usual one. `broken` blocks of the flash hold nothing, which the virtual camera's own controls must not see.
        `contacts` are (port, pin, level) from the start on."""
        def insert(board):
            card = CardFiles.for_board(board)
            if previous:
                previous.b.retain_persistent_media(board)
                card.retain(CardFiles.for_board(previous.b).medium(), True, False)
            else:
                probe = ROOT / "build/kaizen/autostart/probe"
                at = json.loads((probe / "manifest.json").read_text())["blocks"][0]["native_offset"]
                data, spare = flash(board) if flash else ([], [])
                data.insert(0, (at, (probe / "stage1-block-2.patched.bin").read_bytes()))
                board.native.nand_retain("nand", board.native.nand_medium("nand").with_inputs(data, spare))
            if locked:
                card.board.native.card_contacts(card.name, True, True)
            if watched:
                watch(board, *watched)

        self.b = strict_rec.construct(
            firmware_document(registry.load(FID)), prepare(FID), {}, stock_card=True, card_present=True, cold_observer=insert,
            option_overlay_id=emulator_target.RECIPES[FID].still_option_overlay_id, instruction_limit=1_200_000_000,
            card_files=None if previous else {"FM_EXR2.BIN": (program or OUT / "FM_EXR2.BIN").read_bytes()}, stock_lens=lens,
            picture_ticks=PICTURE_TICKS, card_high_speed=fast)
        self.b.instruction_ceiling = self.b.instructions + 90_000_000_000
        load_scene(self.b, registry.ROOT / CameraCatalog.load(FID).data["scene"]["asset"])
        connect_controls(self.b)
        self.b.session.set_position("focus_mode_selector", "M")
        if broken:
            self.b.native.nand_retain("nand", self.b.native.nand_medium("nand").with_inputs(
                [(at * 0x20000, bytes(0x20000)) for at in broken], []))
        for port, pin, level in contacts:
            self.pin(pin, level, port)
        self.media = CardFiles.for_board(self.b)
        self.advance(3000, lambda: self.field("phase") == 2)
        self.started = self.b.virtual_ticks / 12000
        self.advance(500)
        self.files = self.kept()[3] if "KAIZEN.SET" in self.names() else 0

    def card(self, present, wait_ms=800):
        self.media.board.native.card_contacts(self.media.name, present, False)
        self.advance(wait_ms)

    def crash(self):
        """Core 0 comes across an instruction that it must not have, once."""
        crashes, at = self.field("crashes"), self.b.native.reg_read(0, '"Pc"')
        kept = bytes(self.b.read_memory(at, 4))
        self.b.write_memory(at, b"\0\0\0\xef")
        while self.field("crashes") == crashes and not self.b.failure:
            self.b.run(5)
        self.b.write_memory(at, kept)
        assert self.field("crashes") == crashes + 1


class Stills:
    """Photos that Kaizen takes itself."""
    def __init__(self, camera, shutter=MECHANICAL):
        self.camera = camera
        self.shutter = shutter
        self.stored = 0
        self.native(True)

    def hardware(self, longest):
        """TRACE 24: the longest JPEG that Fuji's hardware may make, without its tags. 0 for its own limit, 1 for none."""
        self.camera.b.write_memory(TRACE + 96, struct.pack("<I", longest))

    def by_hardware(self):
        return self.camera.word(TRACE + 92)

    def native(self, on):
        self.camera.b.write_memory(TRACE + 76, struct.pack("<I", self.shutter if on else FUJI))

    def press(self, hold_ms=100):
        for pin, level in ((2, 0), (3, 0)):
            self.camera.pin(pin, level)
            self.camera.advance(hold_ms)
        self.camera.pin(3, 1)
        self.camera.pin(2, 1)

    def taken(self, hold_ms=100):
        """Press and wait until live view is back. Developing and storing come later."""
        camera = self.camera
        camera.b.write_memory(TRACE + 88, bytes(4))
        self.press(hold_ms)
        camera.advance(3500, lambda: camera.word(TRACE + 88) > 0)
        assert not camera.word(TRACE + 84) and camera.field("phase") == 2

    def saved(self, files, timeout_ms=30000):
        """Wait until so many more files are on the card. Fuji's software has no part in it."""
        camera, photos, returned = self.camera, self.camera.field("photos"), self.camera.field("returns")
        self.stored += files
        camera.advance(timeout_ms, lambda: camera.field("phase") == 2 and (
            camera.word(TRACE + 80) == self.stored or camera.word(TRACE + 84)))
        camera.advance(200)
        assert not camera.word(TRACE + 84) and camera.word(TRACE + 80) == self.stored, "still failed"
        assert camera.field("photos") == photos and camera.field("returns") == returned, "Fuji had the camera"
        assert not camera.field("crashes") and not camera.field("unrestored") and not camera.field("trouble")

    def burst(self, ms, until=None):
        """Hold the button. When each photo was done, in ms, and how many pictures reached the live one meanwhile."""
        camera, times, seen = self.camera, [], set()

        def watch(ms, until=None):
            ends = camera.b.virtual_ticks + ms * 12000
            while camera.b.virtual_ticks < ends and not (until and until(times)):
                camera.b.run(10000)
                assert not camera.b.failure, camera.b.failure
                if camera.word(TRACE + 88):
                    times.append((camera.b.virtual_ticks - began) / 12000)
                    camera.b.write_memory(TRACE + 88, bytes(4))
                for bank in json.loads(camera.b.native.device_states("image-output-channel")):
                    seen.add((bank[0] if isinstance(bank, list) else bank)["source_frame"])

        camera.b.write_memory(TRACE + 88, bytes(4))
        camera.pin(2, 0)
        camera.advance(100)
        camera.pin(3, 0)
        began = camera.b.virtual_ticks
        watch(ms, until)
        camera.pin(3, 1)
        camera.pin(2, 1)
        watch(400)                                  # what is under way
        return times, len(seen - {None})

    def read(self, number, kind="DNG"):
        return self.camera.media.medium().read(f"DCIM/100_FUJI/DSCF{number:04}.{kind}")

    def take(self, number, kinds=("DNG",)):
        self.taken()
        self.saved(len(kinds))
        data = [self.read(number, kind) for kind in kinds]
        return data[0] if len(data) == 1 else data


def developed(data):
    """What an independent RAW reader makes of a DNG or RAF: its mosaic inside the picture, and its Exif."""
    import numpy
    import rawpy
    with rawpy.imread(BytesIO(data)) as raw:
        assert raw.raw_image.shape[1] == 4992
        rows = raw.raw_image[16:16 + 3264, 24:24 + 4896].astype(numpy.int32)
        return rows, raw.raw_pattern.tolist(), raw.camera_whitebalance, raw.rgb_xyz_matrix.tolist()


def receiver_clocks(camera, act):
    """The clock that what takes in the sensor's data gets with each new mode. It changes while that stands still."""
    native = camera.b.native if hasattr(camera.b.native, "transaction_watch_begin") else camera.b._native
    native.transaction_watch_begin([(0xfff11000, 0xfff11004), (0xfff88024, 0xfff88030)], 100000)
    result = act()
    seen = native.transaction_watch_end()
    seen = json.loads(seen) if isinstance(seen, (str, bytes)) else seen
    assert not seen["omitted"]
    steps, clocks, clock, gate = [], [], 3, True
    for one in seen["transactions"]:
        at, value = one["address"], one["value"]
        if one["operation"] != "write":
            continue
        if at == 0xfff11000:
            steps.append("on" if value == 2 else "off" if not value & 2 else "starts")
            if value == 2:
                # Fuji lets it run where another part of the software needs the clock too.
                order = [step for step in ("off", "still", "clock", "runs", "starts", "on") if step in steps]
                assert steps[-len(order):] == order and {"off", "on"} < set(order), steps
                clocks.append((clock, "still" in steps))
                steps = []
        elif at == 0xfff88024 and value >> 28 & 7 != clock:
            clock = value >> 28 & 7
            steps.append("clock")
        elif at == 0xfff8802c and bool(value & 2) != gate:
            gate = not gate
            steps.append("runs" if gate else "still")
    assert gate
    return result, clocks


def still():
    """Compare Kaizen's own frames with Fuji's RAW of the same scene and exposure."""
    import numpy
    camera = Camera()
    camera.launch(electronic=True)
    stills = Stills(camera, ELECTRONIC)
    camera.setup("raw")
    for number, speed in ((1, "125"), (3, "1000"), (5, "15")):
        stills.native(False)
        camera.speed(speed)
        _, theirs = receiver_clocks(camera, lambda: camera.shutter(True))
        fuji = camera.media.medium().read(f"DCIM/100_FUJI/DSCF{number:04}.RAF")
        stills.native(True)
        data, clocks = receiver_clocks(camera, lambda: stills.take(number + 1))
        assert clocks == [(2, True), (3, True)] and [2, 3] in [[a, b] for (a, _), (b, _) in zip(theirs, theirs[1:])], (clocks, theirs)
        assert len(data) == 34282496
        (ours, pattern, white, matrix), (theirs, *same) = developed(data), developed(fuji)
        different = int((ours != theirs).sum())
        assert pattern == same[0] and matrix == same[2]
        tags = Image.open(BytesIO(data)).getexif().get_ifd(34665)
        assert tags[34855] == 200 and abs(float(tags[33434]) * int(speed) - 1) < 0.05, tags
        print(f"1/{speed}: {different} of {ours.size} samples differ from Fuji's RAW, "
              f"live view after {camera.word(TRACE + 88)} ms", flush=True)
        assert not different
        # Kaizen keeps the white balance and the brightness of its live picture.
        gains = [[round(302 * w[i] / w[1]) for i in (0, 2)] for w in (white, same[1])]
        small = numpy.frombuffer(data, "u1", 816 * 544 * 3, 1024).reshape(-1, 3)
        small = (small * (0.299, 0.587, 0.114)).sum(1).mean()
        print(f"  White balance {gains[0]}, Fuji's {gains[1]}. Mean Y {small:.1f}, live {camera.mean_y():.1f}")
        assert abs(small - camera.mean_y()) < 8
    print("PASS  Kaizen's full frames are Fuji's, sample for sample, and share its numbering")


def still_shutter(speeds):
    """The mechanical shutter: Kaizen's frames against Fuji's at the same place of the dial."""
    camera = Camera()
    camera.launch()
    stills = Stills(camera)
    camera.setup("raw")
    for number, speed in zip(range(1, 99, 2), speeds):
        stills.native(False)
        camera.speed(speed)
        _, theirs = receiver_clocks(camera, lambda: camera.shutter(True))
        fuji = camera.media.medium().read(f"DCIM/100_FUJI/DSCF{number:04}.RAF")
        stills.native(True)
        data, clocks = receiver_clocks(camera, lambda: stills.take(number + 1))
        assert clocks == [(2, True), (3, True)] and [2, 3] in [[a, b] for (a, _), (b, _) in zip(theirs, theirs[1:])], (clocks, theirs)
        ours, theirs = developed(data)[0], developed(fuji)[0]
        different = int((ours != theirs).sum())
        seconds = float(Image.open(BytesIO(data)).getexif().get_ifd(34665)[33434])
        print(f"1/{speed}: {different} of {ours.size} samples differ from Fuji's RAW, mean {ours.mean():.0f}, "
              f"time 1/{1 / seconds:.1f} s, live view after {camera.word(TRACE + 88)} ms", flush=True)
        assert not different and abs(seconds * int(speed) - 1) < 0.07
    print("PASS  With the mechanical shutter too, Kaizen's full frames are Fuji's, sample for sample")


def still_endless():
    """Bulb and Time without Fuji's software: as long as the shutter was open, as much light, and the tags say so."""
    camera = Camera()
    camera.launch()
    camera.b.set_scene_rgb(6, 4, bytes(72 * [90]), white_luminance=2)
    stills = Stills(camera)
    camera.setup("raw")
    number, light = 0, []

    def photo(speed, act, seconds):
        nonlocal number
        number += 1
        camera.speed(speed)
        camera.b.write_memory(TRACE + 88, bytes(4))
        act()
        camera.advance(6000, lambda: camera.word(TRACE + 88) > 0)
        stills.saved(1)
        data = stills.read(number)
        tags = Image.open(BytesIO(data)).getexif().get_ifd(34665)
        rows, time = developed(data)[0], float(tags[33434])
        light.append(float(rows.mean()) / (time + 0.00042))    # The emulated curtains pass that much more.
        print(f"{speed}: {time:.3f} s at ISO {tags[34855]}, mean {rows.mean():.0f}, {light[-1]:.0f} for a second", flush=True)
        assert tags[34855] == 200 and rows.max() < 16383 and abs(time - seconds) < 0.06, (rows.max(), seconds)
        assert abs(light[-1] / light[0] - 1) < 0.01

    def press(level):
        camera.pin(2, level)
        camera.pin(3, level)

    def hold(ms):
        def act():
            press(0)
            camera.advance(ms)
            press(1)
        return act

    def line():
        """Everything Kaizen shows while shooting, and the place of the speed in it."""
        panel = camera.b.read_memory(camera.word(0xc7c1f4) & 0x3fffffff, 720 * 480 * 4)
        screen = Image.frombytes("RGBA", (720, 480), bytes(panel), "raw", "ABGR").crop((0, 320, 720, 480))
        speed = screen.crop((24, 112, 144, 160))
        screen.paste(0, (24, 112, 144, 160))
        return screen.tobytes(), speed

    def twice():
        before, name = line()
        hold(100)()
        camera.advance(900)
        counted = []
        for second in (1, 2):               # The first look is between 0.8 and 0.9 s.
            assert line()[0] == before
            counted.append(line()[1])
            camera.advance(500 if second == 1 else 0)
            if second == 1:
                counted.append(line()[1])
                camera.advance(500)
        counted[0].save(OUT / "still-second-0.png")
        counted[1].save(OUT / "still-second-1.png")
        assert counted[0].tobytes() == name.tobytes() != counted[1].tobytes()
        assert not camera.word(TRACE + 88)
        hold(100)()
        camera.advance(500)
        assert line()[1].tobytes() == name.tobytes()

    # The shutter opens 40 ms after the press, and closes in the second frame after the button is up.
    photo("4", hold(100), 0.25)
    photo("B", hold(1000), 1.0)
    photo("B", hold(20), 0.06)
    photo("T", twice, 2.0)

    # After the self-timer the button is up already, so Bulb is like Time.
    choose_drive(camera, 2)

    def later():
        hold(100)()
        camera.advance(2900)
        hold(100)()

    photo("B", later, 1.0)
    print("PASS  Bulb and Time without Fuji's software, by the button and with the right light and tags")


def choose_drive(camera, drive):
    camera.quick_menu(2)
    camera.dial(DRIVES[drive] - camera.field("drive"))
    camera.key(100)
    camera.advance(300)
    assert camera.field("drive_kept") == DRIVES[drive] and not camera.field("menu")


def alike(photos):
    """Photos of one burst: the same exposure in the tags, and the same light."""
    assert len({(p.getexif().get_ifd(34665)[33434], p.getexif().get_ifd(34665)[34855]) for p in photos}) == 1
    light = [ImageStat.Stat(p.convert("L").resize((612, 408))).mean[0] for p in photos]
    assert max(light) - min(light) < 0.5, light


def full_burst(stills, room):
    """Without the hardware each photo takes seconds, and RAM is full after `room` of them. The burst waits for a place
    and then goes on, and nothing is lost. The hardware comes back after a second of that."""
    stills.hardware(1)
    began = stills.camera.b.virtual_ticks

    def until(times):
        if stills.camera.b.virtual_ticks - began > (room * 170 + 1000) * 12000:
            stills.hardware(0)
        return len(times) > room + 1
    times, _ = stills.burst(30000, until)
    apart = [b - a for a, b in zip(times, times[1:])]
    assert max(apart[:room - 1]) < 180 and apart[room - 1] > 900 and not stills.camera.noticed(), times
    stills.saved(len(times), 60000)
    return times


def still_burst():
    """Kaizen's burst next to Fuji's software, and the same choice for Fuji's own photos."""
    camera = Camera(continuous=True)
    camera.launch(electronic=True)      # the virtual X-E2 does not finish Fuji's own burst with the mechanical shutter
    stills = Stills(camera)
    camera.speed("125")
    choose_drive(camera, "burst")
    times, _ = stills.burst(1500)
    assert 8 <= len(times) <= 9 and max(b - a for a, b in zip(times, times[1:])) < 180, times
    stills.saved(len(times))
    count = len(times)
    alike([camera.jpeg(n) for n in range(1, count + 1)])
    print(f"Kaizen: {count} photos in 1.5 s", flush=True)
    count += len(full_burst(stills, 4))
    # Fuji's photos: it gets the choice as from its own menu, and gives it back.
    stills.native(False)
    for hold in (1750, 700):
        before = camera.field("photos")
        camera.shutter(True, hold_ms=hold, timeout_ms=12000)
        took = camera.field("photos") - before
        assert camera.word(0xcbf114) == 1 and camera.word(0xcbf738) == 3 and took >= hold / 250, took
        count += took
        print(f"Fuji: {took} photos in {hold} ms", flush=True)
    for drive, timer, continuous in ((2, 2, 0), ("burst", 0, 1), (0, 0, 0)):
        choose_drive(camera, drive)
        camera.shutter(False)
        assert (camera.word(0xcbf268), camera.word(0xcbf114)) == (timer, continuous) and camera.field("drive_kept") == DRIVES[drive]
    assert sum(name.endswith(".JPG") for name in camera.names()) == count
    check_card(camera.media.medium())
    print(f"PASS  Bursts by Kaizen and by Fuji, chosen in Q, and Fuji's drive and timer go back. {count} photos")


def cold_halation():
    """Interrupt a JPEG, then lose power with more pending photographs than RAM slots."""
    def setup():
        camera = Cold()
        camera.advance(900)
        camera.quick_menu(0)
        camera.dial(2)  # Golden Hour
        camera.key(100)
        camera.advance(500)
        camera.speed("125")
        choose_drive(camera, "burst")
        return camera, Stills(camera)

    camera, stills = setup()
    stills.taken(60)
    stills.saved(1)
    reference = stills.read(1, "JPG")
    del stills, camera

    camera, stills = setup()
    stills.taken(60)
    camera.advance(4000, lambda: camera.word(TRACE + 140) > 256)
    paused = set()

    def watch(times):
        if times:
            assert not camera.word(TRACE + 80) and not stills.by_hardware()
            paused.add(camera.word(TRACE + 140))
        return False

    times, pictures = stills.burst(570, watch)
    assert len(times) == 4 and max(b - a for a, b in zip(times, times[1:])) < 180, times
    assert len(paused) == 1 and min(paused) > 256 and camera.word(TRACE + 144) == 1, paused
    stills.saved(1 + len(times), 60000)
    assert stills.read(1, "JPG") == reference and stills.by_hardware() == 1 + len(times)
    assert not camera.word(TRACE + 140) and pictures >= 2 * len(times) - 2
    alike([camera.jpeg(n) for n in range(2, len(times) + 2)])
    print(f"Halation paused at row {min(paused)}, first JPEG byte-identical after {len(times)} more photos", flush=True)

    # Drop all RAM while the first of nine new sources is being processed.
    first = stills.stored + 1
    times, _ = stills.burst(12000, lambda shots: len(shots) >= 9)
    assert len(times) == 9 and max(b - a for a, b in zip(times, times[1:])) < 180, times
    assert camera.word(TRACE + 80) == stills.stored and camera.word(TRACE + 148) == stills.stored + len(times)
    assert sorted(n for n in camera.names() if n.startswith("KZFX")) == [
        f"KZFX{i:04}.JPG" for i in range(first, first + len(times))]
    longest = max(b - a for a, b in zip(times, times[1:]))
    print(f"Nine pending JPEGs on card, longest burst interval {longest:.2f} ms", flush=True)
    camera = Cold(previous=camera)
    stills = Stills(camera)
    stills.saved(len(times), 60000)
    assert camera.word(TRACE + 152) == len(times) and stills.by_hardware() == len(times)
    assert camera.word(TRACE + 156) == len(times)
    assert not any(n.startswith("KZFX") or n.endswith(".KZQ") for n in camera.names())
    alike([camera.jpeg(n) for n in range(first, first + len(times))])
    check_card(camera.media.medium())
    del stills, camera

    # Lose RAM after the paired RAW lands. The same data becomes the final DNG.
    camera, stills = setup()
    camera.setup("both")
    stills.taken(60)
    camera.advance(15000, lambda: camera.word(TRACE + 80) == 1)
    assert "DSCF0001.JPG" not in camera.names() and "DSCF0001.KZQ" not in camera.names()
    raw = camera.media.medium().read("DCIM/100_FUJI/KZFX0001.DNG")
    assert len(raw) == 0x146000 + 4992 * 3300 * 2
    camera = Cold(previous=camera)
    stills = Stills(camera)
    stills.saved(1)
    assert "KZFX0001.DNG" not in camera.names() and stills.read(1, "DNG") == raw
    assert stills.by_hardware() == 1 and not camera.word(TRACE + 156)
    assert camera.jpeg(1).size == (4896, 3264)
    check_card(camera.media.medium())
    print("PASS  Halation yields to shooting and recovers nine sources and an interrupted pair")


def cold_burst():
    """Bursts of a Kaizen that runs alone."""
    camera = Cold()
    stills = Stills(camera)
    camera.speed("125")
    choose_drive(camera, "burst")
    assert camera.kept()[2] == DRIVES["burst"]
    count = 0
    # A short press is one photo.
    stills.taken(60)
    stills.saved(1)
    count += 1
    for kind, files, ms in (("jpeg", 1, 3000), ("both", 2, 900)):
        camera.setup(kind)
        times, pictures = stills.burst(ms)
        apart = [b - a for a, b in zip(times, times[1:])]
        print(f"{kind}: {len(times)} photos in {ms / 1000:.1f} s, one every {sum(apart) / len(apart):.0f} ms, {pictures} live pictures", flush=True)
        # Include the full brake settling time. The last shot can finish after release.
        assert len(times) * 180 >= ms and max(apart) < 180 and pictures >= 2 * len(times) - 2, (times, pictures)
        stills.saved(len(times) * files)
        alike([camera.jpeg(n) for n in range(count + 1, count + len(times) + 1)])
        count += len(times)
    camera.setup("jpeg")
    count += len(full_burst(stills, 8))
    # B and T are one photo each, however long the button is down.
    for speed in ("B", "T"):
        camera.speed(speed)
        times, _ = stills.burst(700)
        if speed == "T":
            assert not times and camera.field("phase") == 2
            times, _ = stills.burst(700)
        assert len(times) == 1, times
        stills.saved(1)
        count += 1
    camera.speed("125")
    # The power switch: what the burst has taken is stored first.
    times, _ = stills.burst(1200)
    count += len(times)
    power_off(camera)
    check_card(camera.media.medium())
    assert sum(name.endswith(".JPG") for name in camera.names()) == count
    # A card that takes no more ends the burst.
    again = Cold(camera)
    assert again.field("drive_kept") == DRIVES["burst"]
    stills = Stills(again)
    again.media.board.native.card_contacts(again.media.name, False, False)
    times, _ = stills.burst(2500)
    assert 1 <= len(times) <= 8 and again.noticed("cold-burst-no-card") and not again.field("crashes"), times
    print(f"PASS  Bursts without Fuji's software: {count} photos, all stored, and an end without a card")


def still_review():
    """A still next to Fuji's JPEG with the same look: single photo, grid and 100 % crop."""
    camera = Camera()
    camera.launch()
    stills = Stills(camera)
    camera.setup("raw")
    camera.speed("30")
    data = stills.take(1)
    camera.setup("jpeg")
    stills.native(False)
    camera.shutter(True)
    fuji = camera.jpeg(2).convert("RGB")
    camera.key(890, 6)
    camera.screen(1, "still-newest", count=2)
    camera.dial(1)
    photo = camera.screen(1, "still-photo", count=2)
    verify(photo, fuji)
    print(f"Preview after {camera.word(TRACE + 32)} sector requests", flush=True)
    camera.key(100)
    detail = camera.screen(3, "still-detail", count=2)
    print(f"100 % after {camera.word(TRACE + 32)} sector requests", flush=True)
    verify(detail, fuji, detail=True)
    camera.key(650)
    camera.screen(1, "still-again", count=2)
    camera.key(650)
    grid = camera.screen(2, "still-grid", count=2)
    for slot in range(2):
        verify(grid.crop((24 + 170 * slot, 24, 186 + 170 * slot, 132)), fuji)
    camera.shutter(False)
    assert camera.media.medium().read("DCIM/100_FUJI/DSCF0001.DNG") == data
    print("PASS  Review shows Kaizen's stills like Fuji's JPEG of the same light")


def still_jpeg():
    """Kaizen's JPEG next to its own DNG and to Fuji's JPEG of the same light, with two looks.
    First from Fuji's hardware, then Kaizen's own work."""
    camera = Camera()
    camera.launch()
    stills = Stills(camera)
    camera.setup("both")
    camera.speed("125")
    for number, look, hardware in ((1, 0, 1), (3, 4, 1), (5, 4, 0)):
        stills.hardware(0 if hardware else 1)
        if look and hardware:
            camera.quick_menu(0)
            camera.dial(look)
            camera.key(100)
            camera.advance(900)
        start = camera.b.virtual_ticks
        before = stills.by_hardware()
        ours, dng = stills.take(number, ("JPG", "DNG"))
        assert stills.by_hardware() - before == hardware
        print(f"{'Fuji hardware' if hardware else 'Kaizen alone'}: live view after {camera.word(TRACE + 88)} ms, both files after "
              f"{(camera.b.virtual_ticks - start) / 12e6 - 0.2:.1f} s", flush=True)
        stills.native(False)
        between = (camera.b.virtual_ticks - start) / 12e6
        camera.shutter(True, timeout_ms=12000)
        stills.native(True)
        fuji = camera.jpeg(number + 1)
        picture = camera.jpeg(number)
        # The DNG's preview has the same look, but averages the sensor's data first.
        preview = Image.frombytes("RGB", (816, 544), dng[1024:1024 + 816 * 544 * 3])
        verify(preview, picture.convert("RGB"))
        verify(picture.convert("RGB").resize((1224, 816), Image.Resampling.BOX), fuji.convert("RGB"))
        verify(picture.convert("RGB").crop((2088, 1392, 2808, 1872)), fuji.convert("RGB"), detail=True)
        tags, theirs = picture.getexif(), fuji.getexif()
        assert all(tags[i] == theirs[i] for i in (271, 272, 274)), (dict(tags), dict(theirs))
        more, other = tags.get_ifd(34665), theirs.get_ifd(34665)
        assert more[34855] == other[34855] == 200 and more[40962] == 4896 and more[40963] == 3264
        assert abs(float(more[33434]) / float(other[33434]) - 1) < 0.05
        # Fuji's photo came later, but its clock stands still while Kaizen has the camera.
        taken, later = (datetime.strptime(date, "%Y:%m:%d %H:%M:%S") for date in (tags[306], theirs[306]))
        assert tags[306] == more[36867] and (later - taken).total_seconds() < between + 3, (taken, later, between)
        clock = (taken - datetime(2026, 10, 11, 2, 13)).total_seconds() - start / 12e6     # the virtual camera's
        assert 18 < clock < 20, clock
        # The thumbnail is the second directory's.
        first, = struct.unpack_from("<I", ours, 16)
        second, = struct.unpack_from("<I", ours, 12 + first + 2 + 12 * struct.unpack_from("<H", ours, 12 + first)[0])
        entries = dict(struct.unpack_from("<H6xI", ours, 14 + second + 12 * i)
                       for i in range(struct.unpack_from("<H", ours, 12 + second)[0]))
        small = Image.open(BytesIO(ours[12 + entries[513]:12 + entries[513] + entries[514]])).convert("RGB")
        assert small.size == (160, 120)
        verify(small.crop((0, 7, 160, 113)), picture.convert("RGB"))
        print(f"{len(ours)} bytes, Fuji's {len(camera.media.medium().read(f'DCIM/100_FUJI/DSCF{number + 1:04}.JPG'))}", flush=True)
    camera.key(890, 6)
    verify(camera.screen(1, "still-jpeg", count=6), fuji.convert("RGB"))
    camera.dial(1)
    verify(camera.screen(1, "still-jpeg-own", count=6), picture.convert("RGB"))
    camera.shutter(False)
    check_card(camera.media.medium())
    print("PASS  Kaizen's full-size JPEGs look like Fuji's, with tags, thumbnail and a DNG of the same number")


def still_press():
    """Live view and the buttons while stills are developed, a full series, the self-timer and its cancel."""
    camera = Camera()
    camera.launch()
    stills = Stills(camera)
    camera.speed("125")

    def line():
        """The colors above the shooting line: white while photos wait, orange for a notice."""
        panel = camera.b.read_memory(camera.word(0xc7c1f4) & 0x3fffffff, 720 * 480 * 4)
        screen = Image.frombytes("RGBA", (720, 480), bytes(panel), "raw", "ABGR")
        colors = {color for _, color in screen.crop((24, 380, 400, 420)).getcolors(1 << 16)}
        return (255, 255, 255, 255) in colors, (255, 106, 19, 255) in colors

    luma, returned = camera.mean_y(), camera.field("returns")
    assert line() == (False, False)
    stills.hardware(1)  # Kaizen's own development takes long enough to look at.
    stills.taken()
    camera.advance(100)
    frames = camera.live_frames(300)
    print(f"{frames} sensor frames of live view in 0.3 s while the still is developed", flush=True)
    assert frames > 5 and abs(camera.mean_y() - luma) < 2 and line() == (True, False)
    for _ in range(3):
        stills.taken(60)
    # There is room for four. The next press says so and changes nothing.
    camera.advance(100)
    camera.b.write_memory(TRACE + 88, bytes(4))
    stills.press(60)
    camera.advance(300)
    assert not camera.word(TRACE + 88) and line() == (False, True)
    assert camera.field("returns") == returned and not camera.word(TRACE + 80) and not camera.field("photos")
    # Review has them from memory. They are developed meanwhile, and as every place is taken, the first one done is stored at once.
    camera.key(890, 6)
    waiting = camera.screen(1, "still-waiting", count=4)
    camera.dial(3)
    first = camera.screen(1, "still-waiting-first", count=4)
    camera.advance(7000)
    assert camera.field("returns") == returned and camera.word(TRACE) == 1 and camera.word(TRACE + 80) == 1
    stills.hardware(0)
    camera.key(890, 6)
    stills.saved(4, 60000)
    camera.advance(100)
    assert line() == (False, False) and camera.word(TRACE + 80) == 4
    verify(waiting, camera.jpeg(4).convert("RGB"))
    verify(first, camera.jpeg(1).convert("RGB"))
    assert camera.jpeg(2) and camera.jpeg(3) and "DSCF0005" not in camera.media.medium().tree()

    camera.setup("raw")
    choose_drive(camera, 2)
    start = camera.b.virtual_ticks
    stills.take(5)
    print(f"Self-timer: live view back {camera.word(TRACE + 88)} ms after the press", flush=True)
    assert 2100 < camera.word(TRACE + 88) < 2400 and camera.b.virtual_ticks > start + 2 * 12_000_000
    # BACK stops the timer. Nothing is stored or handed over.
    returned = camera.field("returns")
    stills.press()
    camera.advance(500)
    camera.key(650)
    camera.advance(3000)
    assert camera.word(TRACE + 80) == stills.stored and camera.field("returns") == returned
    assert "DSCF0006" not in camera.media.medium().tree() and camera.field("phase") == 2
    print("PASS  Live view during development, four stills in a row, Review from memory, self-timer and its cancel")


def still_hardware(high):
    """What Kaizen writes to Fuji's still processor, scaler and JPEG encoder is what Fuji writes for its own
    photo with the same look, at each ISO and dynamic range. Some of them, with a look each."""
    camera = Camera()
    native = camera.b.native if hasattr(camera.b.native, "transaction_watch_begin") else camera.b._native
    camera.launch()
    stills = Stills(camera)
    camera.setup("jpeg")
    camera.speed("250")
    clocks = [0xfff88000 + i for i in (0x10, 0x14, 0x18, 0x2c, 0x30)]
    blocks = [(0xfff30000, 0xfff47000), (0xfff62000, 0xfff66000), (clocks[0], clocks[-1] + 4)]

    def written(take):
        native.transaction_watch_begin(blocks, 100000)
        take()
        seen = native.transaction_watch_end()
        seen = json.loads(seen) if isinstance(seen, (str, bytes)) else seen
        assert not seen["omitted"]
        return seen["transactions"]

    def settings(seen, deferred=False):
        """Compare the ISP and each full-size encode. A tagged shot also uses the decoder."""
        now, found, uploads = {}, [], 0
        retry = False
        for one in seen:
            at, value = one["address"], one["value"]
            if one["operation"] != "write":
                if at == 0xfff62024 and value & 0x20 and found and 0xfff62100 in found[-1]:
                    retry = True
                continue
            now[at] = value
            uploads = 0 if at == 0xfff62084 and value == 0x100 else uploads + (at == 0xfff6208c)
            if (at, value) == (0xfff40004, 1) or (at, value) == (0xfff62000, 5) and now[0xfff62044] == 0xcc01320:
                part = (0xfff30000, 0xfff47000) if at == 0xfff40004 else (0xfff62000, 0xfff66000)
                found.append({a: v for a, v in now.items() if part[0] <= a < part[1]})
                if at == 0xfff62000:
                    assert uploads == 32
                    if retry:
                        # A full output buffer retries the same pixels with coarser tables.
                        assert found[-2][0xfff62100] == found[-1][0xfff62100]
                        assert found[-2][0xfff6208c] != found[-1][0xfff6208c]
                        found.pop()
                        retry = False
        assert len(found) == 2 + deferred, [(f.get(0xfff62100), f.get(0xfff6208c)) for f in found]
        if deferred:
            assert now[0xfff63100] == found[2][0xfff62100]  # decoder output feeds final encoder
            assert found[2][0xfff65014] == 4896
            for a, value in found[1].items():
                if a not in (0xfff62100, 0xfff6210c, 0xfff65010, 0xfff65014):
                    assert found[2][a] == value, hex(a)
        return found[:2]

    own = {0xfff38054, 0xfff38058, 0xfff40050, 0xfff6208c, 0xfff6210c}  # white balance, RAW, quantizers, file
    number, before = 1, (0, 0)
    for step, look in ((3, 2), (4, 5), (5, 6), (5, 4)) if high else ((0, 3), (1, 1), (2, 4)):
        for row, steps in ((1, step - before[0]), (0, look - before[1])):
            if steps:
                camera.quick_menu(row)
                camera.dial(steps)
                camera.key(100)
                camera.advance(900)
        before, iso = (step, look), 200 << step
        assert camera.field("committed") == look
        stills.native(False)
        fuji = written(lambda: camera.shutter(True))
        stills.native(True)
        kaizen = written(lambda: stills.take(number + 1, ("JPG",)))
        extra = sum(one["operation"] == "write" and one["address"] == 0xfff63000 and one["value"] & 1
                    for one in kaizen)
        assert extra in (0, 1), extra
        ours_starts = settings(kaizen, bool(extra))
        assert stills.by_hardware() == (number + 1) // 2
        for theirs, ours in zip(settings(fuji), ours_starts):
            different = {f"{a:x}": (theirs.get(a), ours.get(a)) for a in theirs.keys() | ours.keys()
                         if a not in own and theirs.get(a) != ours.get(a)}
            for a in (0xfff65038, 0xfff6503c):
                if a in ours:
                    assert ours[a] == 4096 and theirs[a] in (4095, 4096)
                    different.pop(f"{a:x}", None)
            assert not different, different
        # The clocks are as they were, and nothing of it reaches Fuji's software later.
        for at in clocks:
            values = [one["value"] for one in kaizen if one["address"] == at]
            assert values and values[0] == values[-1], hex(at)
        assert not [one for one in kaizen if one["address"] < clocks[0] and one["pc"] > 0x3f0000]
        tags = camera.jpeg(number + 1).getexif().get_ifd(34665)
        assert tags[34855] == camera.jpeg(number).getexif().get_ifd(34665)[34855] == iso
        print(f"ISO {iso}: checked {sum(map(len, ours_starts))} registers and {1 + extra} JPEG pass(es)", flush=True)
        number += 2
    print("PASS  Fuji's hardware gets from Kaizen what it gets from Fuji")


def still_repair():
    """With lists of bad pixels in the factory data, Fuji's repair hardware gets from Kaizen what it gets from Fuji.
    Without the hardware Kaizen changes the same samples itself."""
    import numpy
    from emulator.raw_processing import sparse_records, sparse_repair
    camera = Camera()
    native = camera.b.native if hasattr(camera.b.native, "transaction_watch_begin") else camera.b._native
    factory, raw, pitch, rows = camera.word(0xbfd92c) & 0x3fffffff, 0x146000, 4992, 3300

    def lists(at, counts, *sides):
        """Fuji's calibration data in RAM. The virtual camera's lists are empty."""
        data = b""
        for side in sides:
            bits = sum((x | 1 << 13 | y << 17 | 2 << 30) << 34 * i for i, (x, y) in enumerate(side))
            data += bits.to_bytes((len(side) * 34 + 63) // 64 * 8, "little")
        camera.b.write_memory(factory + at, data)
        camera.b.write_memory(factory + counts, b"".join(len(side).to_bytes(3, "little") for side in sides))
        return [(side, seam) for side, seam in zip(sides, (0, 3660))]

    # One set up to ISO 1600, and one from ISO 3200 on.
    low = lists(0x76800, 0x28e0, [(600, 400), (601, 401), (1801, 1203)], [(20, 1700), (740, 2200)])
    low += lists(0x3b4940, 0x28f2, [(1500 + 12 * i, 1500) for i in range(6)], [(30, 1503)])
    lists(0x11c840, 0x28e6, [(900, 77)], [(100 + i, 2100 + 3 * i) for i in range(9)])
    lists(0x3b8ba8, 0x28f8, [(1700, 1600)], [(300, 903), (301, 909)])
    camera.launch()
    stills = Stills(camera)
    camera.setup("raw")
    camera.speed("125")

    def written(take):
        """All that is written to the block, with its clock, until the still processor starts."""
        native.transaction_watch_begin([(0xfff1a000, 0xfff1a230), (0xfff8802c, 0xfff88030), (0xfff40004, 0xfff40008)], 200000)
        take()
        seen = native.transaction_watch_end()
        seen = json.loads(seen) if isinstance(seen, (str, bytes)) else seen
        assert not seen["omitted"]
        found, start, clock = [], None, 0
        for one in seen["transactions"]:
            at, value = one["address"], one["value"]
            if one["operation"] != "write":
                continue
            if at == 0xfff8802c:
                if (value ^ clock) & 1 << 6:
                    found.append(("clock", value >> 6 & 1))
                clock = value
                continue
            if at == 0xfff40004:
                assert not value & 1 or len(found) > 500, "developed before the repair"
                continue
            if at == 0xfff1a004:
                start = start or value
                value -= start
            found.append((at, value))
        assert not clock & 1 << 6
        return found

    number = 1
    for row, steps in ((1, 0), (1, 4), (0, 4)):     # and with a sensor two stops below the photo's ISO
        if steps:
            camera.quick_menu(row)
            camera.dial(steps)
            camera.key(100)
            camera.advance(900)
        stills.native(False)
        fuji = written(lambda: camera.shutter(True))
        stills.native(True)
        kaizen = written(lambda: stills.take(number + 1))
        assert [value & 7 for at, value in fuji if at == 0xfff1a000 and value & 7] == [1, 1, 3, 3]
        assert fuji == kaizen, (len(fuji), len(kaizen), [both for both in zip(fuji, kaizen) if both[0] != both[1]][:8])
        print(f"look {camera.field('committed')}: {len(fuji)} writes like Fuji's", flush=True)
        number += 2

    # The emulated block changes nothing. Kaizen's own repair follows the rule that the emulator has for it.
    for row in (0, 1):
        camera.quick_menu(row)
        camera.dial(-4)
        camera.key(100)
        camera.advance(900)
    before = stills.take(number)
    stills.hardware(1)
    after = numpy.frombuffer(stills.take(number + 1)[raw:], "<u2").astype(int)
    wanted = numpy.frombuffer(before[raw:], "<u2").astype(int)
    source, changed = before[raw:], 0
    for side, seam in low:
        start = 2 * (4 + seam)
        read = lambda at, size: source[start + at:start + at + size]
        for at, value in sparse_repair(read, [(x, 1, y, 2, 0) for x, y in side], pitch=pitch, rows=3296).items():
            changed += wanted[(start + at) // 2] != value
            wanted[(start + at) // 2] = value
    assert changed >= 8 and (after == wanted).all(), (changed, (after != wanted).sum())
    print(f"PASS  Fuji's hardware repairs the listed samples for Kaizen, or Kaizen does, {changed} of 12 changed")


def still_long():
    """Files that are too long for the hardware, then leaving right after a series."""
    camera = Camera()
    camera.launch()
    stills = Stills(camera)
    camera.setup("jpeg")
    camera.speed("125")
    # Coarser steps make it fit. If nothing does, Kaizen makes the file without the hardware.
    full, number = len(stills.take(1, ("JPG",))), 2
    for longest, hardware in ((full * 2 // 3, True), (20000, False)):
        before = stills.by_hardware()
        stills.hardware(longest)
        size = len(stills.take(number, ("JPG",)))
        assert stills.by_hardware() - before == hardware and (
            size < longest + 65536 if hardware else size > full * 0.8)
        verify(camera.jpeg(number).convert("RGB").resize((1224, 816), Image.Resampling.BOX),
               camera.jpeg(number - 1).convert("RGB"))
        print(f"At most {longest} bytes: {size}, {'by the hardware' if hardware else 'by Kaizen'}", flush=True)
        number += 1
    stills.hardware(0)

    # Whoever leaves right after a series does not wait long.
    before = stills.by_hardware()
    for _ in range(3):
        stills.taken(60)
    start = camera.b.virtual_ticks
    camera.pin(9, 0, 2)  # Fn2 exits Kaizen.
    camera.advance(120)
    camera.pin(9, 1, 2)
    camera.advance(20000, lambda: camera.field("phase") == 3)
    print(f"Three waiting stills stored {(camera.b.virtual_ticks - start) / 12e6:.1f} s after Fn2", flush=True)
    camera.advance(500)
    assert stills.by_hardware() == before + 3 and camera.word(TRACE + 80) == stills.stored + 3
    assert all(camera.jpeg(number + i) for i in range(3)) and not camera.field("unrestored")
    check_card(camera.media.medium())
    print("PASS  Files that are too long are made again, and a series is finished before Kaizen leaves")


def still_leave():
    """While a still is developed without Fuji's hardware: a setting, a Bulb exposure, and Fn2, for which core 1 has to go back to Fuji."""
    camera = Camera()
    camera.launch()
    stills = Stills(camera)
    stills.hardware(1)
    camera.speed("125")
    stills.taken()
    camera.advance(700)
    # The change is for the next photo. This one stays a JPEG.
    camera.setup("raw")
    assert not camera.word(TRACE + 80)
    stills.saved(1)
    camera.jpeg(1)
    assert "DSCF0001.DNG" not in camera.media.medium().tree()

    camera.setup("jpeg")
    stills.taken()
    camera.advance(700)
    camera.speed("B")
    stills.taken(1000)
    stills.saved(2)
    seconds = [float(camera.jpeg(number).getexif().get_ifd(34665)[33434]) for number in (2, 3)]
    assert seconds[0] < 0.01 and abs(seconds[1] - 1) < 0.1 and not camera.field("photos"), seconds

    camera.speed("125")
    for _ in range(2):
        stills.taken()
    camera.pin(9, 0, 2)  # Fn2 exits Kaizen.
    camera.advance(120)
    camera.pin(9, 1, 2)
    start = camera.b.virtual_ticks
    camera.advance(60000, lambda: camera.field("phase") == 3)
    print(f"Both waiting stills stored {(camera.b.virtual_ticks - start) / 12e6:.1f} s after Kaizen left", flush=True)
    camera.advance(500)
    assert not camera.media.state()["busy"] and not camera.word(TRACE + 84) and camera.word(TRACE + 80) == 5
    camera.jpeg(4)
    camera.jpeg(5)
    # Fuji's own playback opens Kaizen's JPEG.
    camera.key(890, 6, hold_ms=300)
    camera.advance(2000)
    frame = camera.b.read_memory(camera.word(0xc7c180) & 0x3ffffff0, 720 * 480 * 2)
    luma = bytearray(720 * 480)
    luma[::2], luma[1::2] = frame[::4], frame[1::4]
    shown = Image.frombytes("L", (720, 480), bytes(luma))
    shown.save(OUT / "still-fuji-playback.png")
    expected = camera.jpeg(5).convert("L").resize((720, 480), Image.Resampling.BOX)
    error = ImageStat.Stat(ImageChops.difference(shown, expected)).mean[0]
    print(f"Fuji's playback, mean error {error:.2f}", flush=True)
    assert error < 4
    # Fuji goes on with the next number.
    camera.pin(2, 0)
    camera.advance(500)
    camera.pin(2, 1)
    camera.advance(1500)
    camera.pin(2, 0)
    camera.advance(500)
    camera.pin(3, 0)
    camera.advance(150)
    camera.pin(3, 1)
    camera.pin(2, 1)
    camera.advance(4000)
    camera.jpeg(6)
    check_card(camera.media.medium())
    print("PASS  Development goes on after a setting, a Bulb exposure and leaving Kaizen, and no photo is lost")


def power_off(camera):
    """The power switch. How many seconds the camera takes."""
    switch(camera.b, json.loads(Path(registry.ROOT / emulator_target.RECIPES[FID].persistence_template).read_text())["off_inputs"])
    start = camera.b.virtual_ticks
    while not camera.b.failure and camera.b.virtual_ticks - start < 40 * 12_000_000:
        try:
            camera.b.run(400000)
        except Exception:
            if not camera.b.failure:
                raise
    assert str(camera.b.failure["message"]).startswith("supply off:"), camera.b.failure
    return (camera.b.virtual_ticks - start) / 12e6


def off():
    """Kaizen switches the camera off like Fuji does: the same words to the same devices, the same ultrasound and
    supplies in the same order. If the switch goes back while the dust goes, live view does too."""
    word, level = (0xfff8405c, 0xfff8401c), range(0xfff89000, 0xfff89400, 0x40)

    def watched(camera):
        native = camera.b.native if hasattr(camera.b.native, "transaction_watch_begin") else camera.b._native
        native.transaction_watch_begin([(0xfff10060, 0xfff10064), (0xfff84000, 0xfff84080), (0xfff86000, 0xfff86010),
                                        (0xfff88084, 0xfff88088), (0xfff89000, 0xfff89400)], 400000)
        start = camera.b.virtual_ticks
        seconds = power_off(camera)
        seen = json.loads(native.transaction_watch_end())
        assert not seen["omitted"]
        return seconds, [((one["tick"] - start) / 12000, one["address"], one["value"])
                         for one in seen["transactions"] if one["operation"] == "write"]

    def actions(writes):
        """What the devices see. The pins of a port in one moment count as one."""
        selected, words, waves, supplies, last = {}, [], [], [], None
        for ms, at, value in writes:
            if at in level:
                port, pins = (at - 0xfff89000) // 0x40, [pin for pin in range(16) if value >> 16 + pin & 1]
                for pin in pins:
                    if (port, pin) in ((11, 2), (11, 3), (12, 3)):
                        selected[port, pin] = not value >> pin & 1
                    elif len(pins) == 1 and (port, pin) in ((3, 1), (3, 3), (3, 15), (4, 0), (4, 2), (5, 1), (5, 7), (12, 2)):
                        supplies.append((ms, (port, pin), value >> pin & 1))
            elif at in word:
                words.append((ms, next(device for device, on in selected.items() if on), value))
            elif at == 0xfff10060:
                waves.append((ms, value))
        return words, waves, supplies, writes[-1]

    alone = Camera()
    alone.advance(500)
    fuji_seconds, fuji = watched(alone)
    camera = Camera()
    camera.launch()
    Stills(camera)
    # Changed its mind: dark, and then live view as before.
    before = camera.live_frames(500)
    lit = 4 * camera.b.read_memory((camera.word(0xbfd92c) & 0x3fffffff) + 0xe27, 1)[0]
    native = camera.b.native if hasattr(camera.b.native, "transaction_watch_begin") else camera.b._native
    native.transaction_watch_begin([(0xfff86008, 0xfff8600c)], 1000)
    camera.pin(5, 0)
    camera.advance(400)
    camera.pin(5, 1)
    camera.advance(300)
    seen = [one["value"] for one in json.loads(native.transaction_watch_end())["transactions"] if one["operation"] == "write"]
    assert seen == [0, lit], (seen, lit)
    assert abs(camera.live_frames(500) - before) < 2 < before and not camera.field("crashes") and camera.field("phase") == 2
    stills = Stills(camera)
    camera.speed("125")
    stills.take(1, ("JPG",))
    camera.jpeg(1)
    seconds, kaizen = watched(camera)
    print(f"Off after {seconds:.2f} s, Fuji {fuji_seconds:.2f} s", flush=True)

    (words, waves, supplies, end), (their_words, their_waves, their_supplies, their_end) = actions(kaizen), actions(fuji)
    # Fuji first has other things to do. What counts is from its first word to the hot shoe on.
    first = next(i for i, one in enumerate(their_words) if one[1] == (11, 2))
    note = [one for one in words if one[1] == (12, 3) and not one[2] >> 15]
    assert [one[2] for one in note] == [n << 8 for n in range(0x50, 0x60)]
    ours, theirs = ([one[1:] for one in some if one not in note] for some in (words, their_words[first:]))
    assert ours == theirs, (ours, theirs)
    assert [value for _, value in waves] == [value for _, value in their_waves[-len(waves):]] and len(waves) == 745, len(waves)
    pace = [(some[-1][0] - some[0][0]) / (len(some) - 1) for some in (waves[1:], their_waves[-744:])]
    assert abs(pace[0] / pace[1] - 1) < 0.01, pace
    # Kaizen turns the light off first. The rest goes in the same order, with waits that are no shorter.
    dark = [one for one in supplies if one[1] == (3, 15)]
    assert dark[0][0] < 80 and not dark[0][2], dark
    down, their_down = ([one for one in some if not one[2] and one[1] != (3, 15)][-7:] for some in (supplies, their_supplies))
    assert sorted(one[1] for one in down) == sorted(one[1] for one in their_down)
    for some in (down, their_down):
        at = {pin: ms for ms, pin, _ in some}
        sleeps = next(ms for ms, device, value in (words if some is down else their_words[first:]) if device == (11, 3))
        steps = [at[3, 1] - at[5, 1], at[4, 2] - at[3, 1], at[12, 2] - sleeps]
        assert steps[0] >= 2 and steps[1] >= 24.9 and steps[2] >= 90, steps
    assert end[1:] == their_end[1:] == (0xfff88084, 0)
    assert [one[1:] for one in kaizen[-97:]] == [one[1:] for one in fuji[-97:]]      # nothing is driven any more
    fresh = Camera(previous=camera)
    fresh.launch()
    fresh.shutter(True)                 # Fuji has started as always, and its photo gets the next number
    fresh.jpeg(2)
    Stills(fresh).take(3, ("JPG",))
    check_card(fresh.media.medium())
    print("PASS  Kaizen switches the camera off itself, like Fuji's software, and can be stopped until the dust is gone")


def cold():
    """The camera without Fuji's software: from the power switch to live view, a look, photos, Review, off, and again."""
    camera = Cold()
    print(f"Live view {camera.started:.0f} ms after power", flush=True)
    assert camera.started < 1400
    assert not camera.field("trouble") and camera.field("speed") == SPEEDS["A"]
    # Fuji's kernel is not there. The sensor's tables come from the flash in one piece with some of Fuji's code,
    # and none of that is of use: a crash if anything ran it.
    assert all(camera.word(at) == 0xffffffff for at in (0x43000, 0x93cc94))
    camera.b.write_memory(0xf6a9c0, b"\0\0\0\xef" * ((0x146d000 - 0xf6a9c0) // 4))
    assert abs(camera.field("luma") - LUMA) < 5 and abs(camera.mean_y() - LUMA) < 5, (camera.field("luma"), camera.mean_y())
    assert camera.live_frames(500) > 7            # 10 after a start from Fuji's software, too
    work = camera.work()
    camera.key(890, 6)
    camera.screen(1, "cold-empty", 0)
    print(f"Both cores: {work:.0f} instructions per ms in live view, {camera.work():.0f} in Review", flush=True)
    assert max(work, camera.work()) < 20000     # 574,000 without sleep
    camera.key(650)
    camera.speed("250")
    camera.speed("A")
    camera.quick_menu(0)
    camera.dial(2)
    camera.key(100)
    camera.advance(300)
    assert camera.field("committed") == 2 and not camera.field("menu")
    camera.setup("both")
    assert (camera.kept()[0], camera.kept()[3]) == (2, 2)
    stills = Stills(camera)
    stills.take(1, ("JPG", "DNG"))
    photo = camera.jpeg(1)
    assert abs(ImageStat.Stat(photo.convert("L")).mean[0] - 100) < 25, ImageStat.Stat(photo.convert("L")).mean
    assert photo.getexif()[306].startswith("2026:10:11 02:13"), photo.getexif()[306]      # the virtual camera's clock
    camera.key(890, 6)
    verify(camera.screen(1, "cold-review"), photo)
    # The shutter button leads back to the live picture, and its photo is on the card before the camera is off.
    # Halation waits for the next start.
    stills.taken()
    seconds = power_off(camera)
    print(f"Off after {seconds:.2f} s", flush=True)
    check_card(camera.media.medium())
    assert "KZFX0002.DNG" in camera.names() and "DSCF0002.JPG" not in camera.names()
    again = Cold(camera)
    assert again.field("committed") == 2 and again.files == 2 and again.started < 1400
    stills = Stills(again)
    stills.saved(1)  # its DNG counted when it was staged
    assert not any(name.startswith("KZFX") for name in again.names())
    stills.take(3, ("JPG", "DNG"))
    for number in (1, 2, 3):
        again.jpeg(number)
        stills.read(number)
    check_card(again.media.medium())
    print("PASS  Kaizen starts the camera itself and runs without any of Fuji's software")


def cold_card():
    """The shutter button from every screen, and cards that come and go. Fuji's software does both otherwise."""
    camera = Cold()
    stills = Stills(camera)

    def review(count):
        camera.key(890, 6)
        camera.screen(1, "cold-card", count)

    def photo(number):
        stills.take(number, ("JPG",))
        camera.advance(300)
        assert not camera.word(TRACE) and not camera.field("menu") and camera.field("selected") == camera.field("committed") == 0

    photo(1)
    review(1)
    photo(2)
    review(2)
    camera.key(100)
    camera.advance(1500)
    assert camera.word(TRACE) == 3
    photo(3)
    camera.quick_menu(0)
    camera.dial(2)
    assert camera.field("selected") == 2
    photo(4)
    camera.pin(5, 0, 4)
    camera.advance(40)                      # the menu is not open yet
    camera.pin(5, 1, 4)
    photo(5)
    camera.key(100)
    assert camera.word(TRACE) == 4
    photo(6)

    review(6)
    camera.card(False)
    assert not camera.word(TRACE)
    camera.key(890, 6)
    camera.advance(1000)
    assert camera.word(TRACE) == 1 and camera.word(TRACE + 4) == 1      # Cannot read card
    stills.press()
    camera.advance(20000, lambda: camera.word(TRACE + 84))
    camera.advance(300)
    assert camera.word(TRACE + 84) == 5 and not camera.word(TRACE) and camera.live_frames(200) > 3
    camera.b.write_memory(TRACE + 84, bytes(4))
    camera.card(True)
    assert "KAIZEN.SET" in camera.names()   # it could be another one
    photo(7)
    review(7)
    check_card(camera.media.medium())

    locked = Cold(locked=True)
    before = locked.media.state()["revision"]
    Stills(locked).press()
    locked.advance(20000, lambda: locked.word(TRACE + 84))
    locked.advance(300)
    assert locked.word(TRACE + 84) == 5 and locked.live_frames(200) > 3 and locked.media.state()["revision"] == before
    print("PASS  The shutter button works from every screen, and cards can be changed while the camera is on")


def cold_long():
    """Both cores rest while the shutter is open for long, and the sensor gets the same light for each second."""
    camera = Cold()
    stills = Stills(camera)
    camera.setup("raw")
    camera.b.set_scene_rgb(6, 4, bytes([90]) * 72, white_luminance=2)
    camera.speed("4")
    short = stills.take(1)
    camera.speed("T")
    stills.press()
    camera.advance(300)
    work = camera.work(1000)
    stills.press()
    stills.saved(1)
    long = stills.read(2)
    light = []
    for data in (short, long):
        tags = Image.open(BytesIO(data)).getexif().get_ifd(34665)
        light.append((developed(data)[0].mean() / float(tags[33434]) / tags[34855], float(tags[33434])))
    print(f"{light[1][1]:.2f} s: {work:.0f} instructions per ms with the shutter open, light {light[1][0] / light[0][0]:.3f} of that at 1/4 s", flush=True)
    assert light[1][1] > 1.2 and work < 40000 and abs(light[1][0] / light[0][0] - 1) < 0.02
    print("PASS  The camera rests during a long exposure, which gets the right light")


def cold_roundtrip():
    """Use both emulated EXR II codecs, bypassing only the film operations."""
    with TemporaryDirectory() as directory:
        program = Path(directory) / "roundtrip.bin"
        subprocess.run([sys.executable, ROOT / "camera/usb-dev/build.py", "--linked=0x398000",
                        "-DKZ_ROUNDTRIP=1", ROOT / "camera/experiment/cold.c", program], check=True)
        camera = Cold(fast=True, program=program)
        camera.advance(900)
        camera.quick_menu(0)
        camera.dial(2)
        camera.key(100)
        camera.advance(500)
        camera.speed("125")
        stills = Stills(camera)
        previous = 0
        sizes = [(4896, 3264)] * 4 + [(2448, 3264), (3264, 3264), (4896, 2224), (4896, 1808)]
        for n, size in enumerate(sizes, 1):
            if n <= 4:
                choice = (1, 3, 5, 6)[n - 1]
                camera.quick_menu(1)
                camera.dial(choice - previous)
                previous = choice
            else:
                camera.quick_menu(3)
                camera.dial(1)
            camera.key(100)
            camera.advance(500)
            stills.taken(60)
            camera.advance(5000, lambda: camera.word(TRACE + 148) == n)
            name = f"KZFX{n:04}.JPG"
            source = camera.media.medium().read("DCIM/100_FUJI/" + name)
            at = 4 + int.from_bytes(source[4:6], "big")
            tag = source[at:at + 32]
            assert tag[:9] == bytes.fromhex("ff ef 00 1e") + b"KZFX" + bytes([1])
            iso = int.from_bytes(tag[12:14], "little")
            original = Image.open(BytesIO(source))
            clean = Image.open(BytesIO(source[:at] + source[at + 32:]))
            assert not ImageChops.difference(original, clean).getbbox()
            stills.saved(1)
            assert name not in camera.names() and camera.word(TRACE + 156) == stills.by_hardware() == n
            final = stills.read(n, "JPG")
            assert source[:at] == final[:at] and final[at:at + 8] != tag[:8]
            result = Image.open(BytesIO(final))
            assert result.size == original.size == size
            stats = ImageStat.Stat(ImageChops.difference(original, result))
            mae = sum(stats.mean) / 3
            mse = sum(x * x for x in stats.rms) / 3
            psnr = 10 * math.log10(255 ** 2 / mse) if mse else math.inf
            print(f"ISO {iso}, {size}, {len(source)} bytes, MAE {mae:.3f}/255, PSNR {psnr:.2f} dB", flush=True)
            assert mae < 1 and psnr > 42
        check_card(camera.media.medium())
        # Alter the seed without fixing the checksum. A reboot must leave the source intact.
        stills.taken(60)
        camera.advance(5000, lambda: camera.word(TRACE + 148) == 9)
        medium = camera.media.medium()
        path = "DCIM/100_FUJI/KZFX0009.JPG"
        source = medium.read(path)
        at = 4 + int.from_bytes(source[4:6], "big") + 20
        offset = at % 512
        block = source[at - offset:at - offset + 512]
        sector, = [i for i, data in medium.sparse_sectors().items() if data == block]
        damaged = bytearray(block)
        damaged[offset] ^= 1
        medium.write_sectors(sector, bytes(damaged))
        camera.media.set_inserted(False)
        camera.b.native.card_insert(camera.media.name, medium, True, False)
        camera = Cold(previous=camera)
        camera.advance(500)
        assert camera.media.medium().read(path) == source[:at] + bytes([source[at] ^ 1]) + source[at + 1:]
        assert "DSCF0009.JPG" not in camera.names() and not camera.word(TRACE + 156)
        assert camera.noticed()
        print("PASS  Native JPEG round trip, all frame sizes, four ISO settings and corrupt-tag recovery")


def cold_compression():
    """Measure lossless coding on actual queue payloads without changing the camera writer."""
    with TemporaryDirectory() as directory:
        probe = Path(directory) / "queue-probe"
        subprocess.run(["cc", "-std=c11", "-O3", "-Wall", "-Wextra", "-Werror",
                        Path(__file__).with_name("queue_probe.c"), "-o", probe], check=True)
        camera = Cold()
        camera.advance(900)
        camera.quick_menu(0)
        camera.dial(2)
        camera.key(100)
        camera.advance(500)
        camera.speed("125")
        camera.setup("both")
        stills = Stills(camera)
        previous = 0
        for n, choice in enumerate((1, 3, 5, 6), 1):
            camera.quick_menu(1)
            camera.dial(choice - previous)
            camera.key(100)
            previous = choice
            camera.advance(500)
            stills.taken(60)
            camera.advance(4000, lambda: camera.word(TRACE + 148) == n)
            source = camera.media.medium().read(f"DCIM/100_FUJI/KZFX{n:04}.DNG")[0x146000 - 512:]
            assert source[:8] == b"KZQ1\x01\0\0\0" and len(source) == 512 + 4992 * 3300 * 2
            iso, = struct.unpack_from("<H", source, 40)
            print(f"ISO {iso}: ", end="", flush=True)
            subprocess.run([probe], input=source[512:], check=True)
            stills.saved(2)
        print("PASS  Four mosaics reconstructed exactly")


def cold_fast():
    """50 MHz for a card that offers it, and 25 for another one: what Fuji's software and Kaizen say to both, and with
    which clock and signals they go on."""
    HOST, PADS = 0xfff50000, 0xfff8941c

    def divider(writes):
        # Fuji stops the clock after each command.
        return [value for _, at, value in writes if at == HOST + 0x2c and value & 4][-1] >> 8 & 255

    def seen(kind, fast):
        camera = kind(fast=fast, watched=((HOST, HOST + 0x40), (PADS, PADS + 4)))
        writes = written(camera.b)
        said, conditions, argument = [], [], 0
        for _, at, value in writes:
            if at == HOST + 8:
                argument = value
            elif at == HOST + 0xa:              # Fuji writes it in halves, the lower one first
                argument |= value << 16
            elif at in (HOST + 0xc, HOST + 0xe):
                command = value >> (24 if at == HOST + 0xc else 8) & 63
                if command == 6:
                    said.append(argument)
                elif command == 41:
                    conditions.append(argument)
        # The virtual card always declines 1.8 V. Identical CMD6 traffic
        # therefore tells us nothing about Fuji's faster UHS-I modes.
        print(f"{kind.__name__} ACMD41 {conditions[-1]:#x}, S18R {conditions[-1] >> 24 & 1}", flush=True)
        assert conditions[-1] == 0x41100000
        # The first six is for the four lines. What the boot ROM did before does not count.
        said = said[len(said) - 1 - said[::-1].index(2):]
        return camera, said, divider(writes), [value for _, at, value in writes if at == PADS][-1] >> 6 & 0xfff

    for fast in (True, False):
        (_, *fuji), (camera, *kaizen) = seen(Camera, fast), seen(Cold, fast)
        print(f"{'Fast' if fast else 'Other'} card: commands {[hex(one) for one in kaizen[0]]}, clock divider {kaizen[1]}, "
              f"signals {kaizen[2]:#x}; Fuji {[hex(one) for one in fuji[0]]}, {fuji[1]}, {fuji[2]:#x}", flush=True)
        assert kaizen == fuji and kaizen[0] == [2, 1] + [0x80fffff1] * fast and kaizen[1] == (0 if fast else 1)
        stills = Stills(camera)
        camera.setup("both")
        stills.take(1, ("JPG", "DNG"))
        camera.card(False)
        watch(camera.b, (HOST, HOST + 0x40))
        camera.card(True)
        assert divider(written(camera.b)) == kaizen[1]
        stills.take(2, ("JPG", "DNG"))
        camera.key(890, 6)
        verify(camera.screen(1, "cold-fast", 2), camera.jpeg(2))
        check_card(camera.media.medium())
    print("PASS  Fast cards get 50 MHz and the others 25, as from Fuji's software")


def cold_crash():
    """Nobody else takes over after a crash. Live view goes on, and the camera switches off if they do not end."""
    camera = Cold()
    for crashes in (1, 2, 3):
        camera.crash()
        camera.advance(300)
        assert camera.field("crashes") == crashes and camera.field("phase") == 2 and camera.live_frames(200) > 3
    stills = Stills(camera)
    stills.taken()
    camera.advance(20000, lambda: camera.word(TRACE + 80) == 1)
    camera.advance(200)
    camera.jpeg(1)
    before = camera.media.medium().revision                 # the last one comes while a photo is on its way to the card
    stills.taken()
    while camera.media.medium().revision == before:
        camera.b.run(20000)
    camera.crash()
    try:
        camera.advance(5000)
    except Exception:
        pass
    assert camera.b.failure and str(camera.b.failure["message"]).startswith("supply off:"), camera.b.failure
    check_card(camera.media.medium(), lost=None)

    # The other core. Nobody develops any more, but the camera goes on, says so in About, and does not stay on forever.
    camera = Cold()
    stills = Stills(camera)
    stills.hardware(1)
    stills.taken()
    camera.advance(300)
    crash, at = kaizen.STATE + 0x80 + 17 * 4, camera.b.native.reg_read(1, '"Pc"')
    kept = bytes(camera.b.read_memory(at, 4))
    camera.b.write_memory(at, b"\0\0\0\xef")
    while not camera.word(crash):
        camera.b.run(5)
    camera.b.write_memory(at, kept)
    camera.advance(500)
    assert not camera.field("crashes") and camera.live_frames(200) > 3
    stills.taken()
    camera.key(100)
    for _ in range(3):
        camera.key(400, 8)
    camera.key(100)
    camera.advance(300)
    panel = bytes(camera.b.read_memory(camera.word(0xc7c1f4) & 0x3fffffff, 720 * 480 * 4))
    Image.frombytes("RGBA", (720, 480), panel, "raw", "ABGR").convert("RGB").save(OUT / "cold-crash-about.png")
    start = camera.b.virtual_ticks
    try:
        camera.advance(200000)
    except Exception:
        if not camera.b.failure:
            raise
    seconds = (camera.b.virtual_ticks - start) / 12e6
    print(f"Off {seconds:.0f} s after the last button with core 1 gone", flush=True)
    assert camera.b.failure and str(camera.b.failure["message"]).startswith("supply off:") and 178 < seconds < 186

    # In the middle of a photo. The motor and the magnets go off, live view comes back, and so does the shutter.
    PORTS = 0xfff89000
    for after in (.01, .02, .03, 5, 20, 40, 65, 100, 150):       # it starts, closes, is open, exposes, and goes back from 77 ms on
        camera = Cold()
        camera.speed("30")
        stills = Stills(camera)
        camera.pin(2, 0)
        camera.advance(100)
        watch(camera.b, (PORTS + 0x40, PORTS + 0x44), (PORTS + 0xc0, PORTS + 0xc4), (PORTS + 0x1c0, PORTS + 0x1c4))
        camera.pin(3, 0)
        pressed = camera.b.virtual_ticks
        while camera.b.virtual_ticks - pressed < after * 12000:
            camera.b.run(100)
        camera.crash()
        after = (camera.b.virtual_ticks - pressed) / 12000
        camera.advance(60)
        camera.pin(3, 1)
        camera.pin(2, 1)
        camera.advance(1000)
        high = {}
        for _, address, value in written(camera.b):
            high.update({(address - PORTS >> 6, pin): value >> pin & 1 for pin in range(16) if value >> 16 + pin & 1})
        on = [pin for pin in ((1, 1), (1, 2), (3, 7), (7, 0), (7, 1), (7, 5)) if high.get(pin)]
        failed, luma = camera.word(TRACE + 84), camera.field("luma")
        print(f"Crash {after:.2f} ms after the button: failure {failed}, live picture {luma}", flush=True)
        assert not on and failed in ((0, 7) if after < 1.1 else (7,) if after < 77 else (0,)) and camera.field("phase") == 2 and camera.live_frames(200) > 3 and abs(luma - LUMA) < 8, on
        camera.b.write_memory(TRACE + 84, bytes(4))
        camera.advance(5000, lambda: "DSCF0001.JPG" in camera.names() or failed)
        camera.advance(300)
        before = len(camera.names())
        stills.taken()
        camera.advance(8000, lambda: len(camera.names()) > before)
        camera.advance(300)
        light = ImageStat.Stat(camera.jpeg(1 if failed else 2).convert("L")).mean[0]
        assert len(camera.names()) == before + 1 and camera.field("crashes") == 1 and abs(light - 115) < 12, (camera.names(), light)
        assert power_off(camera) < 2
    print("PASS  The camera survives three crashes, one during a photo too, and switches itself off after the fourth")


def cold_balance():
    """The live picture finds its white in the light of lamps and of the sky, and the photo gets the same.
    Nothing moves while the scene does not, during a half-press, or in black and white."""
    camera = Cold()
    camera.setup("both")
    stills = Stills(camera)
    lights = {"2500 K": (-.75, .74), "2856 K": (-.55, .48), "3600 K": (-.25, .11), "6000 K": (.25, -.43), "7500 K": (.39, -.61),
              "a green lamp": (.13, .27)}   # stops for red and blue that make it white

    def light(red, blue):
        parts = [2 ** -red, 1, 2 ** -blue]
        camera.b.set_scene_rgb(6, 4, bytes(round(255 * ((20 + 8 * i) / 255 * part / max(parts)) ** (1 / 2.2))
                                           for i in range(24) for part in parts), white_luminance=24)

    def gains():
        both = camera.field("white")
        return both & 0xffff, both >> 16

    def color():
        """Mean Cb and Cr of the live picture. Gray is 0."""
        frame = camera.b.read_memory(camera.word(0xc7c180) & 0x3ffffff0, 720 * 480 * 2)
        return [sum(frame[at::4]) / (720 * 240) - 128 for at in (2, 3)]

    for name, values in lights.items():
        light(*values)
        camera.advance(80)
        began = color()
        camera.advance(920)
        soon = color()
        camera.advance(800)
        then, settled = gains(), color()
        off = [math.log2(gain / usual) - value for gain, usual, value in zip(then, (560, 559), values)]
        print(f"{name}: Cb and Cr {began[0]:+.0f} {began[1]:+.0f}, after 1 s {soon[0]:+.1f} {soon[1]:+.1f}, then "
              f"{settled[0]:+.1f} {settled[1]:+.1f}; {off[0]:+.2f} {off[1]:+.2f} stops from white", flush=True)
        assert max(map(abs, soon)) < 6 and max(map(abs, settled)) < 4 and max(map(abs, off)) < .2
        camera.advance(400)         # the last step can be this late, by 1/100 of a stop
        then = gains()
        camera.advance(1000)
        assert gains() == then

    light(*lights["2856 K"])
    camera.advance(1800)
    then = gains()
    camera.pin(2, 0)
    camera.advance(200)
    light(*lights["7500 K"])
    camera.advance(1000)
    assert gains() == then
    light(*lights["2856 K"])
    camera.advance(300)
    camera.pin(2, 1)
    camera.advance(300)
    data = stills.take(1, ("JPG", "DNG"))[1]
    red, green, blue = ImageStat.Stat(camera.jpeg(1)).mean
    print(f"Photo under 2856 K: {red:.0f} {green:.0f} {blue:.0f}", flush=True)
    assert max(abs(red - green), abs(blue - green)) < 6
    balance = developed(data)[2]
    assert all(abs(balance[at] / balance[1] - gain / 302) < .01 for at, gain in ((0, then[0]), (2, then[1])))

    camera.quick_menu(0)
    camera.dial(5)
    camera.key(100)
    camera.advance(500)
    assert camera.field("committed") == 5        # Silver
    then = gains()
    light(*lights["7500 K"])
    camera.advance(1000)
    assert gains() == then
    camera.quick_menu(0)
    camera.dial(-5)
    camera.key(100)
    camera.advance(1800)
    assert camera.field("committed") == 0 and max(map(abs, color())) < 4
    print("PASS  White balance in six lights, the same in the photo, and still when it should be")


def cold_power():
    """The camera switches itself off after two minutes without a button, and before the battery is empty. Then it
    has stored what was waiting. A battery that is only low gets a notice."""
    def battery(camera, level):
        samples = list(camera.b.session.adc_samples("adc"))
        samples[5] = level
        camera.b.session.set_adc_samples("adc", samples)

    def off(camera, most):
        """The seconds until the supply is off."""
        start = camera.b.virtual_ticks
        while not camera.b.failure and camera.b.virtual_ticks - start < most * 12_000_000:
            try:
                camera.b.run(400000)
            except Exception:
                if not camera.b.failure:
                    raise
        assert camera.b.failure and str(camera.b.failure["message"]).startswith("supply off:"), camera.b.failure
        return (camera.b.virtual_ticks - start) / 12e6

    camera = Cold()
    camera.advance(100000)
    camera.quick_menu(0)
    camera.key(100)
    camera.advance(100000)
    camera.dial(1)
    seconds = off(camera, 130)
    print(f"Off {seconds:.1f} s after the dial", flush=True)
    assert 119.8 < seconds < 120.5          # Fuji's software: 120.06 s

    camera = Cold(camera)
    stills = Stills(camera)
    battery(camera, 600)                # below 612 it is low, below 560 it is at its end
    camera.advance(9000)
    assert not camera.noticed()
    camera.advance(2000)
    assert camera.noticed("battery-low")
    stills.take(1, ("JPG",))
    assert not camera.noticed()
    battery(camera, 500)
    camera.advance(5000)
    battery(camera, 600)
    camera.advance(9000)
    battery(camera, 500)
    camera.advance(9500)
    stills.taken()                      # the camera waits until this one is on the card
    seconds = off(camera, 60)
    print(f"Off {seconds:.1f} s after a photo that the battery had just enough for", flush=True)
    camera.jpeg(2)
    check_card(camera.media.medium())
    print("PASS  The camera switches itself off after two idle minutes and before the battery is empty")


def cold_finder():
    """The viewfinder: an eye is enough. Fuji's software and Kaizen do the same to both panels, their supplies and
    outputs. Then what Kaizen shows there, photos meanwhile, and an eye that comes at the wrong moment."""
    import numpy
    PORTS, PLACE = 0xfff89000, (0x16, 0x18, 0x1a, 0x1b)

    def eye(camera, near, ms=600):
        native = camera.b.native if hasattr(camera.b.native, "set_proximity") else camera.b._native
        native.set_proximity("control_bus0", 0x44, int(near))
        camera.advance(ms)

    def watched(camera, near):
        native = camera.b.native if hasattr(camera.b.native, "transaction_watch_begin") else camera.b._native
        native.transaction_watch_begin([(0xfff6a000, 0xfff6f000), (0xfff84000, 0xfff84080), (0xfff88000, 0xfff88100),
                                        (PORTS, PORTS + 0x400)], 4000000)
        start = camera.b.virtual_ticks
        eye(camera, near, 1600)
        seen = json.loads(native.transaction_watch_end())
        assert not seen["omitted"]
        selected, words, pins, last = {}, [], [], {}
        for one in seen["transactions"]:
            ms, at, value = (one["tick"] - start) / 12000, one["address"], one["value"]
            if one["operation"] != "write":
                continue
            port, register = divmod(at - PORTS, 0x40)
            if 0 <= port < 16:
                for pin in range(16):
                    if register == 0 and value >> 16 + pin & 1:
                        if port == 11 or (port, pin) == (12, 3):
                            selected[port, pin] = not value >> pin & 1
                        elif port in (3, 4, 9, 10, 12):
                            pins.append((ms, port, pin, value >> pin & 1))
                    if port in (9, 10) and register in (12, 16) and value >> 16 + pin & 1:
                        last[at, pin] = value >> pin & 1
            elif at == 0xfff8405c:
                device = next(device for device, on in selected.items() if on)
                if device != (12, 3):               # not the battery's voltage
                    words.append((ms, device, value))
            elif at < 0xfff70000:
                last[at] = value
            elif at in (0xfff88024, 0xfff8802c):
                last[at] = value & (0x70700 if at == 0xfff88024 else 0xa00)
        return words, pins, last

    def compare(near, fuji, kaizen):
        """The words of one switch, the pins, and what the registers have in the end."""
        panels = {"finder": (11, 1), "lcd": (11, 3)}
        runs, times = [], []
        for words, pins, _ in (fuji, kaizen):
            run = {name: [value for _, device, value in words if device == panel] for name, panel in panels.items()}
            changes, level, at = [], {}, {}
            for ms, port, pin, on in pins:
                if port != 3 or pin in (11, 12, 15):
                    if level.get((port, pin)) != on:
                        changes.append((port, pin, on))
                        at.setdefault((port, pin, on), ms)
                    level[port, pin] = on
            sent = [ms for ms, device, _ in words if device == panels["finder"]]
            runs.append((run, changes))
            times.append((at, sent))
        (theirs, their_pins), (ours, our_pins) = runs
        places = [[value & 255 for value in run["finder"][-55:] if value >> 8 in PLACE] for run in (theirs, ours)]
        plain = [[value for value in run["finder"] if value >> 8 not in PLACE] for run in (theirs, ours)]
        count = 51 if near else len(plain[1])       # once at the start; after that, again and again
        assert plain[0][:count] == plain[1][:count] and len(plain[1]) >= count > 49, plain
        assert all(some[count:][:50] == plain[1][count:][:50] for some in plain)
        if near:
            assert 0x110 in ours["lcd"] and ours["lcd"][-1] == 0x110
        else:
            assert theirs["lcd"][-16:] == ours["lcd"][-16:] and ours["lcd"][:2] == theirs["lcd"][:2] == [0x100, 0x110]
        assert sorted(their_pins) == sorted(our_pins), set(their_pins) ^ set(our_pins)
        steps = [[one for one in some if one[0] in (3, 4)] for some in (their_pins, our_pins)]
        assert steps[0] == steps[1] or not near, steps
        for (at, sent) in times:
            if near:
                assert at[12, 2, 0] - at[3, 15, 0] >= 90 or at[3, 15, 0] < 100
                order = [at[12, 2, 0], at[3, 11, 1], at[3, 12, 1], at[4, 4, 1], sent[0]]
            else:
                order = [sent[0], at[4, 4, 0], at[3, 12, 0], at[3, 11, 0], at[9, 4, 0], at[9, 2, 0], at[12, 2, 0], at[12, 2, 1], at[3, 15, 1]]
            assert order == sorted(order), order
        differ = {(at if isinstance(at, int) else at[0]) for at, value in fuji[2].items() if kaizen[2].get(at, value) != value}
        # Kaizen's own layer has another place and size, the finder's live picture is not Fuji's, and nothing
        # looks at the three windows for the focus.
        layer = {0x0c, 0x1c, 0x24, 0x2c, 0x94, 0xa4, 0xb4, 0x10c, 0x110, 0x194}
        assert not {at for at in differ if not (0xfff6b000 <= at < 0xfff6c000 or 0xfff6e000 <= at) or at & 0xfff not in layer}, \
            [(hex(at), hex(fuji[2][at]), hex(kaizen[2][at])) for at in sorted(differ)]
        (at, sent), (_, theirs_sent) = times[1], times[0]
        print(f"{'To the viewfinder' if near else 'Back'}: Kaizen {sent[0] if near else at[3, 15, 1]:.0f} ms, Fuji "
              f"{theirs_sent[0] if near else times[0][0][3, 15, 1]:.0f} ms", flush=True)
        return places

    def shown(camera, name, finder=True):
        """What the panel gets, with everything the outputs put together."""
        assert camera.word(TRACE + 108) == (2 if finder else 0) and camera.b.scanout(1 if finder else 0) is None
        frame = Image.fromarray(numpy.asarray(camera.b.scanout(0 if finder else 1).rgb))
        assert frame.size == ((1024, 768) if finder else (720, 480)), frame.size
        frame.save(OUT / f"cold-finder-{name}.png")
        return frame

    def near(one, other, most):
        """Mean difference of two pictures, both made as small as the smaller."""
        size = min(one.width, other.width), min(one.height, other.height)
        rows = [numpy.asarray(some.resize(size, Image.Resampling.BOX), dtype=float) for some in (one, other)]
        off = abs(rows[0] - rows[1]).mean()
        assert off < most, off
        return off

    def black(frame, *boxes):
        assert all(max(high for _, high in frame.crop(box).getextrema()) == 0 for box in boxes)

    alone, camera = Camera(), Cold()
    camera.setup("both")
    before = [camera.field("luma"), camera.field("white")]
    lcd = shown(camera, "lcd", False)
    places = compare(True, watched(alone, True), watched(camera, True))
    centre = camera.b.read_memory((camera.word(0xbfd92c) & 0x3fffffff) + 0xf62, 1)[0]
    assert all(abs(some[0] - centre) <= 5 for some in places), places
    compare(False, watched(alone, False), watched(camera, False))
    near(shown(camera, "lcd-back", False), lcd, 1)
    eye(camera, True)
    live = shown(camera, "live")
    print(f"Live picture, viewfinder against LCD: {near(live.crop((0, 0, 1024, 568)), lcd.crop((0, 0, 720, 400)), 4):.1f} of 255 apart", flush=True)
    black(live, (0, 682, 1024, 700), (0, 700, 152, 768))
    # The exposure and the white are the same as before.
    assert abs(camera.field("luma") - before[0]) < 4 and camera.live_frames(500) > 7
    assert all(abs((camera.field("white") >> shift & 0xffff) / (before[1] >> shift & 0xffff) - 1) < .02 for shift in (0, 16))
    stills = Stills(camera)
    stills.take(1, ("JPG", "DNG"))
    near(shown(camera, "live-again"), live, 1)
    photo = camera.jpeg(1).convert("RGB")
    camera.quick_menu(1)
    near(shown(camera, "q").crop((0, 0, 1024, 600)), live.crop((0, 0, 1024, 600)), 1)
    eye(camera, False)
    assert camera.field("menu") == 1 and camera.field("row") == 1
    lcd_q = shown(camera, "q-lcd", False)
    eye(camera, True)
    near(shown(camera, "q-again").crop((152, 690, 872, 768)), lcd_q.crop((0, 402, 720, 480)), 1)
    camera.key(100)
    camera.advance(300)

    camera.key(100)                                 # Setup
    page = shown(camera, "setup")
    black(page, (0, 0, 1024, 144), (0, 144, 152, 624), (872, 144, 1024, 624), (0, 624, 1024, 768))
    assert max(high for _, high in page.getextrema()) == 255
    eye(camera, False)
    near(shown(camera, "setup-lcd", False), page.crop((152, 144, 872, 624)), .01)
    eye(camera, True)
    camera.key(650)

    camera.key(890, 6)
    camera.advance(30000, lambda: camera.word(TRACE) == 1)
    whole = shown(camera, "photo")
    black(whole, (0, 0, 1024, 40), (0, 730, 1024, 768))
    print(f"Photo: {near(whole.crop((0, 43, 1024, 725)), photo, 6):.1f} of 255 apart", flush=True)
    eye(camera, False)
    camera.advance(2000, lambda: camera.word(TRACE) == 1)
    near(shown(camera, "photo-lcd", False), photo, 6)
    eye(camera, True)
    camera.key(100)
    camera.advance(2000, lambda: camera.word(TRACE) == 3)
    near(shown(camera, "detail"), photo.crop((1936, 1248, 2960, 2016)), 4)
    eye(camera, False)
    camera.advance(2000, lambda: camera.word(TRACE) == 3)
    near(shown(camera, "detail-lcd", False), photo.crop((2088, 1392, 2808, 1872)), 4)
    eye(camera, True)
    camera.key(650)
    camera.advance(2000, lambda: camera.word(TRACE) == 1)
    near(shown(camera, "photo-back"), whole, .01)
    camera.key(650)
    camera.advance(2000, lambda: camera.word(TRACE) == 2)
    black(shown(camera, "grid"), (0, 0, 1024, 144), (0, 144, 152, 624), (872, 144, 1024, 624), (0, 624, 1024, 768))
    camera.key(890, 6)
    camera.advance(300)
    near(shown(camera, "live-back"), live, 1)

    # At the wrong moment: during a photo, the timer, and again and again.
    choose_drive(camera, 2)
    camera.b.write_memory(TRACE + 88, bytes(4))
    stills.press()
    for on in (False, True, False, True, False):
        eye(camera, on, 333)
    camera.advance(3500, lambda: camera.word(TRACE + 88) > 0)
    stills.saved(2)
    camera.advance(300)
    near(shown(camera, "timer", False).crop((0, 0, 720, 400)), lcd.crop((0, 0, 720, 400)), 1)
    choose_drive(camera, 0)
    for i in range(12):
        eye(camera, not i & 1, 60 + 47 * i)
    eye(camera, True)
    near(shown(camera, "often"), live, 1)
    camera.b.write_memory(TRACE + 88, bytes(4))
    stills.press()
    eye(camera, False, 0)
    camera.advance(3500, lambda: camera.word(TRACE + 88) > 0)
    stills.saved(2)
    camera.advance(600)
    shown(camera, "during", False)
    eye(camera, True)
    camera.crash()
    camera.advance(300)
    assert camera.field("crashes") == 1
    near(shown(camera, "crash"), live, 1)

    # Off with an eye there. First the switch goes back in time.
    camera.pin(5, 0)
    camera.advance(300)
    assert camera.b.scanout(0) is None and camera.b.scanout(1) is None      # dark
    camera.pin(5, 1)
    camera.advance(600)
    near(shown(camera, "stays"), live, 1)
    native = camera.b.native if hasattr(camera.b.native, "transaction_watch_begin") else camera.b._native
    native.transaction_watch_begin([(0xfff6e000, 0xfff6e400)], 1000)
    seconds = power_off(camera)
    print(f"Off after {seconds:.2f} s", flush=True)
    # What sends the picture to the LCD has no clock now. On a camera, to touch it could stop the processor.
    assert not json.loads(native.transaction_watch_end())["transactions"]
    check_card(camera.media.medium())
    again = Cold(camera)
    eye(again, True)
    near(shown(again, "fresh"), live, 1)
    start = again.b.virtual_ticks
    try:
        again.advance(125000)                       # an eye is no button
    except Exception:
        pass
    assert str(again.b.failure["message"]).startswith("supply off:") and 118 < (again.b.virtual_ticks - start) / 12e6 < 121
    print("PASS  The viewfinder comes with an eye and goes with it, whatever the camera shows or does")


class Mounted:
    """The lens on the camera: what both say to each other, its aperture ring, focus ring and the place of its focus."""
    MOTOR, IRIS_TO, FOCUS_TO, PLACE, LEAVES = 0xa0, 0x62, 0x56, 0x21, 0x40

    def __init__(self, camera):
        self.camera, self.said = camera, []
        self.native = camera.b.native if hasattr(camera.b.native, "take_lens_exchanges") else camera.b._native

    def new(self, *about):
        """(ms, about, asked, answered) since the last time."""
        seen = [(tick / 12000, *rest) for tick, *rest in self.native.take_lens_exchanges("x_mount_lens")]
        self.said += seen
        return [one for one in seen if one[1] in about]

    def place(self):
        self.new()
        value = next(one[3] for one in reversed(self.said) if one[1] == self.PLACE)
        return value - (value >> 15 << 16)

    def ring(self, step, wait_ms=700):
        self.native.set_lens_aperture_ring("x_mount_lens", step)
        self.camera.advance(wait_ms)

    def scene(self, place, wait_ms=100):
        """The scene is sharp with the focus there."""
        self.native.set_scene_focus(str(place))
        self.camera.advance(wait_ms)

    def noticed(self, name=None):
        """The word above the shooting line: "in focus" is green, "not in focus" is orange."""
        camera = self.camera
        panel = bytes(camera.b.read_memory(camera.word(0xc7c1f4) & 0x3fffffff, 720 * 480 * 4))
        screen = Image.frombytes("RGBA", (720, 480), panel, "raw", "ABGR")
        if name:
            screen.save(OUT / (name + ".png"))
        colors = {color for _, color in screen.crop((24, 380, 400, 420)).getcolors(1 << 16)}
        return "in focus" if (76, 217, 100, 255) in colors else "not in focus" if (255, 106, 19, 255) in colors else None

    def press(self, name=None, timeout_ms=3000):
        """The first step of the shutter button. How long until the camera says something about the focus."""
        start = self.camera.b.virtual_ticks
        self.camera.pin(2, 0)
        self.camera.advance(timeout_ms, self.noticed)
        return self.noticed(name), (self.camera.b.virtual_ticks - start) / 12000

    def release(self):
        self.camera.pin(2, 1)
        self.camera.advance(200)
        assert self.noticed() is None

    def check(self):
        assert not self.camera.word(TRACE + 112) and not self.camera.field("crashes"), hex(self.camera.word(TRACE + 112))


def cold_lens():
    """An XF lens without Fuji's software: who it is, its aperture ring, an automatic aperture, what the photos say
    about it, another start, and the camera without it."""
    camera = Cold(lens="prime")
    # The virtual mechanical shutter stays open 0.4 ms too long, which is much of a short time.
    lens, stills = Mounted(camera), Stills(camera, ELECTRONIC)
    camera.advance(400)
    iris = lens.new(lens.IRIS_TO)
    assert [one[2] for one in iris] == [0x7000], iris           # open
    print(f"The lens is ready {iris[0][0] - camera.started:.0f} ms after live view", flush=True)
    assert iris[0][0] - camera.started < 700
    camera.setup("both")
    tags, mean = [], []

    def photo(number):
        jpg, dng = stills.take(number, ("JPG", "DNG"))
        both = [Image.open(BytesIO(data)).getexif().get_ifd(34665) for data in (jpg, dng)]
        for tag in (33434, 33437, 34855, 37386, 41989, 42034, 42035, 42036):
            assert both[0].get(tag) == both[1].get(tag), (tag, both)
        tags.append(both[0])
        mean.append(ImageStat.Stat(camera.jpeg(number).convert("L")).mean[0])

    def light(luminance, wait_ms=0):
        camera.b.set_scene_rgb(6, 4, bytes(v for i in range(24) for v in [60 + 5 * i] * 3), white_luminance=luminance)
        camera.advance(wait_ms)

    # F2, F4 and F16 of the ring give the live picture and the photo the same light.
    lens.ring(1)
    light(1600, 1000)
    for number, (step, f, code) in enumerate(((1, 2, 0), (7, 4, 6), (19, 16, 18)), 1):
        lens.ring(step, 1500)
        said = [one[2] for one in lens.new(lens.IRIS_TO)]
        assert said == ([0x7000 | code << 6] if code else []), said
        assert abs(camera.field("luma") - LUMA_BRIGHT) < 6, camera.field("luma")
        photo(number)
        own = tags[-1]
        product = float(own[33434]) * own[34855] / f ** 2
        print(f"F{float(own[33437])}: 1/{1 / float(own[33434]):.0f} s, ISO {own[34855]}, light {product:.3f}, mean {mean[-1]:.0f}", flush=True)
        assert float(own[33437]) == f and float(own[37386]) == 35 and own[41989] == 53
        assert tuple(map(float, own[42034])) == (35, 35, 2, 2) and own[42035] == "FUJIFILM" and own[42036] == "XF35mmF2 R WR"
    assert max(mean) - min(mean) < 8, mean
    # At A the camera decides. It closes the iris before the shortest time is too long, and opens it again.
    lens.ring(0)
    for luminance, least, most in ((24, 2, 2.9), (12800, 5, 16), (24, 2, 2.9)):
        light(luminance, 2500)
        lens.new()
        camera.advance(1000)
        assert not lens.new(lens.IRIS_TO)                       # it rests
        photo(len(tags) + 1)
        f = float(tags[-1][33437])
        print(f"A with light {luminance}: F{f}, 1/{1 / float(tags[-1][33434]):.0f} s, ISO {tags[-1][34855]}, mean {mean[-1]:.0f}", flush=True)
        assert least <= f <= most
    assert max(mean[3:]) - min(mean[3:]) < 12, mean
    lens.check()

    # Taken off and put on again. Without a lens there is no aperture, neither on the screen nor in a photo.
    before = camera.b.read_memory(camera.word(0xc7c1f4) & 0x3fffffff, 720 * 480 * 4)
    camera.pin(4, 1)
    camera.advance(400)
    assert bytes(before) != bytes(camera.b.read_memory(camera.word(0xc7c1f4) & 0x3fffffff, 720 * 480 * 4))
    photo(7)
    assert not {33437, 37386, 41989, 42034, 42035, 42036} & set(tags[-1]), tags[-1]
    camera.pin(4, 0)
    camera.advance(1500)
    photo(8)
    assert tags[-1][42036] == "XF35mmF2 R WR"
    lens.check()

    # The lens hears that the camera switches off, in Fuji's words, once the dust is gone.
    lens.new()
    switch(camera.b, json.loads(Path(registry.ROOT / emulator_target.RECIPES[FID].persistence_template).read_text())["off_inputs"])
    said = []
    while not camera.b.failure:
        try:
            said += lens.new(lens.MOTOR, lens.LEAVES)
            camera.b.run(20000)
        except Exception:
            break
    assert str(camera.b.failure["message"]).startswith("supply off:"), camera.b.failure
    assert [one[1:3] for one in said][-2:] == [(lens.MOTOR, 0x8001), (lens.LEAVES, 1)], said
    check_card(camera.media.medium())
    print("PASS  An XF lens works without Fuji's software: aperture by its ring or the light, and it is in the photos' tags")


def cold_frames():
    """The same live window and saved frame, including the software encoder and Review."""

    camera = Cold()
    camera.advance(900)
    camera.setup("both")
    stills = Stills(camera)
    native = camera.b.native if hasattr(camera.b.native, "set_proximity") else camera.b._native

    def window(eye, w, h):
        frame = Image.fromarray(camera.b.scanout(0 if eye else 1).rgb)
        width, height = (1024, 682) if eye else (720, 480)
        x = round((width - width * w / 4896) / 4) * 2
        y = (height - round(height * h / 3264)) // 2
        # Ignore the shooting line and the Q strip.
        assert frame.crop((0, 0, width, 320)).getbbox() == (x, y, width - x, 320)
        return frame

    camera.quick_menu(3)
    camera.dial(1)
    window(False, 2448, 3264).save(OUT / "frame-q.png")
    camera.key(650)
    window(False, 4896, 3264)
    for i, (w, h) in enumerate(((4896, 3264), (2448, 3264), (3264, 3264), (4896, 2224), (4896, 1808))):
        if i:
            camera.quick_menu(3)
            camera.dial(1)
            camera.key(100)
            camera.advance(400)
        window(False, w, h).save(OUT / f"frame-lcd-{i}.png")
        native.set_proximity("control_bus0", 0x44, 1)
        camera.advance(600)
        window(True, w, h).save(OUT / f"frame-evf-{i}.png")
        native.set_proximity("control_bus0", 0x44, 0)
        camera.advance(600)
        window(False, w, h)
        jpg, raw = stills.take(i + 1, ("JPG", "DNG"))
        assert stills.by_hardware() == i + 1
        photo = Image.open(BytesIO(jpg))
        tags = photo.getexif().get_ifd(34665)
        assert photo.size == (tags[40962], tags[40963]) == (w, h)
        assert developed(raw)[0].shape == (3264, 4896)
        preview = Image.frombytes("RGB", (816, 544), raw[1024:1024 + 816 * 544 * 3])
        x, y = (816 - w // 6) // 2, (544 - h // 6) // 2
        verify(preview.crop((x, y, x + w // 6, y + h // 6)), photo.resize((w // 6, h // 6), Image.Resampling.BOX))
        camera.key(890, 6)
        verify(camera.screen(1, f"frame-review-{i}", i + 1), photo)
        camera.key(890, 6)
        camera.advance(500)
        print("Frame", i, photo.size, flush=True)
    camera.quick_menu(0)
    camera.dial(2)
    camera.key(100)
    camera.advance(900)
    stills.hardware(1)
    jpg, raw = stills.take(6, ("JPG", "DNG"))
    assert stills.by_hardware() == 5 and Image.open(BytesIO(jpg)).size == (4896, 1808)
    camera = Cold(previous=camera)
    camera.advance(900)
    window(False, 4896, 1808)
    assert not camera.field("crashes")
    print("PASS  Frame icons, trial, cancel, LCD, EVF, JPEG, full RAW, Review and restart")


def cold_prism():
    """An optional live overlay. Only the test knows the virtual subject's distance."""
    import numpy as np

    def patch(eye=False):
        base = camera.word(0xc7c1f4) & 0x3fffffff
        top, left, height, width = (-15, 258, 136, 204) if eye else (192, 288, 96, 144)
        panel = camera.b.read_memory(base + top * 720 * 4, 720 * height * 4)
        return np.frombuffer(bytes(panel), dtype="<u4").reshape(height, 720)[:, left:left + width]

    def capture(name, eye=False):
        frame = np.asarray(camera.b.scanout(0 if eye else 1).rgb)
        # The picture occupies the top 682 EVF rows. Compare against scene coordinates.
        h, w = (682, 1024) if eye else (480, 720)
        area = frame[round(.4 * h):round(.6 * h), round(.4 * w):round(.6 * w)]
        assert not patch(not eye).any(), "previous display left a second patch"
        border = np.ones(area.shape[:2], dtype=bool)
        border[3:-3, 3:-3] = False
        assert not area[border].any() and (patch(eye)[border] == 255).all()
        shift = camera.word(TRACE + 132)
        assert ((patch(eye)[~border] & 255) == (255 if shift else 0)).all()
        Image.fromarray(frame).save(OUT / f"prism-{name}.png")
        return shift

    def toggle():
        camera.pin(10, 0)
        camera.advance(80)
        camera.pin(10, 1)
        camera.advance(200)

    program = OUT / "prism.bin"
    camera = Cold(program=program, lens="prime")
    lens = Mounted(camera)
    camera.advance(900)
    camera.b.session.set_position("focus_mode_selector", "S")
    lens.scene(700)
    lens.press()
    lens.release()
    assert not patch().any()
    # AF can settle a few steps either side. Center the sweep on the actual ring position.
    place = lens.place()
    camera.b.session.set_position("focus_mode_selector", "M")
    for eye, display in enumerate(("lcd", "evf")):
        lens.native.set_proximity("control_bus0", 0x44, eye)
        camera.advance(600)
        shifts = []
        for offset, tag in zip((-90, -30, 0, 30, 90), ("near", "approaching", "aligned", "beyond", "far")):
            lens.scene(place + offset, 300)
            shifts.append(capture(f"{display}-{tag}", eye))
        print(display, "facet displacement in pixels", shifts, flush=True)
        assert shifts[0] > shifts[1] > shifts[2] == 0 < shifts[3] < shifts[4]
        assert camera.live_frames(400) >= 12
        toggle()
        assert not patch(eye).any()
        toggle()
        assert capture(display + "-back", eye) > 0
        camera.quick_menu(0)
        assert not patch(eye).any()
        camera.key(650)
        camera.advance(300)
        assert capture(display + "-after-q", eye) > 0
    lens.native.set_proximity("control_bus0", 0x44, 0)
    camera.advance(600)
    lens.scene(place, 300)
    assert not capture("aligned")
    lens.native.turn_lens_focus_ring("x_mount_lens", 30)
    camera.advance(600)
    assert capture("ring") > 0
    lens.check()

    # A visibly broken patch must not change the decoded pixels of either file.
    camera.setup("both")
    camera.advance(900)
    assert capture("before-shot") > 0
    stills = Stills(camera)
    jpg, raw = stills.take(1, ("JPG", "DNG"))
    toggle()
    assert not patch().any()
    other, negative = stills.take(2, ("JPG", "DNG"))
    assert np.array_equal(developed(raw)[0], developed(negative)[0])
    # Different exposures have independent film grain. Compare the underlying preview exactly,
    # then check that the developed patch agrees after averaging away the grain.
    assert raw[1024:1024 + 816 * 544 * 3] == negative[1024:1024 + 816 * 544 * 3]
    def center(data):
        image = Image.open(BytesIO(data)).crop((1872, 1248, 3024, 2016))
        return np.asarray(image.resize((144, 96), Image.Resampling.BOX), dtype=np.int16)
    assert np.abs(center(jpg) - center(other)).mean() < 1
    toggle()
    camera.key(890, 6)
    verify(camera.screen(1, "prism-review", 2), camera.jpeg(2))
    camera.key(890, 6)
    camera.advance(500)
    capture("after-review")
    assert not camera.field("crashes")

    # Soft detail may need a pass through focus before the peak is known.
    photo = Image.open(ROOT / "apps/web/public/features/playback/img/iv4.webp").convert("RGB")
    camera.b.set_scene_rgb(*photo.size, photo.tobytes(), white_luminance=24)
    place = lens.place()
    lens.scene(place + 200, 3400)
    for offset in (-100, 0, 100):
        lens.scene(place + offset, 350)
    assert capture("soft-past") > 0
    lens.scene(place, 350)
    assert not capture("soft-return"), camera.word(TRACE + 128)

    # No contacts or focus position available.
    camera = Cold(program=program)
    camera.advance(900)
    capture("manual")
    toggle()
    assert not patch().any() and not camera.field("crashes")
    print("PASS  Rectangular microprism on LCD and EVF, manual ring, menus and unaffected JPEG and DNG")


def cold_focus(other=None):
    """Autofocus on the middle of the live picture with the shutter button, following at C, and the ring at M."""
    camera = Cold(lens=other or "prime")
    lens, stills = Mounted(camera), Stills(camera)
    zoom = other == "xf18-55"           # its focus starts at 200, and it is less exact at its short end
    camera.advance(900)
    near = 40 if zoom else 20
    camera.b.session.set_position("focus_mode_selector", "S")
    for place in (600, 1500, 1800, 300) if other else (600, 150, 1500, 100, 1800, 1010):
        lens.scene(place)
        said, ms = lens.press()
        print(f"Scene at {place}: {lens.place()} after {ms:.0f} ms", flush=True)
        assert said == "in focus" and abs(lens.place() - place) <= near and ms < 1200
        lens.release()
    lens.check()

    # The ring moves the focus at M only. The lens tells it in steps, or how fast it turns.
    before = lens.place()
    lens.native.turn_lens_focus_ring("x_mount_lens", 30)
    camera.advance(400)
    assert lens.place() == before
    camera.b.session.set_position("focus_mode_selector", "M")
    camera.advance(100)
    places = []
    for steps in (30, 30, -30):
        lens.native.turn_lens_focus_ring("x_mount_lens", steps)
        camera.advance(500)
        places.append(lens.place())
    print(f"By hand from {before}: {places}", flush=True)
    way = [b - a for a, b in zip([before] + places, places)]
    assert way[0] * way[1] > 0 > way[1] * way[2], way
    camera.pin(2, 0)                    # the shutter button does not
    camera.advance(500)
    assert lens.place() == places[-1] and lens.noticed() is None
    camera.pin(2, 1)
    camera.b.session.set_position("focus_mode_selector", "S")
    camera.advance(200)
    lens.check()
    if other:
        print(f"PASS  {other} focuses by the picture and by hand")
        return

    # A photo waits for the focus, also if the button goes down at once.
    def sharp(number):
        import numpy
        middle = numpy.asarray(camera.jpeg(number).convert("L").crop((1948, 1232, 2948, 2032)), float)
        return float(numpy.abs(numpy.diff(middle)).mean())

    camera.b.session.set_position("focus_mode_selector", "M")
    lens.scene(1500)
    stills.taken()
    stills.saved(1)
    camera.b.session.set_position("focus_mode_selector", "S")
    camera.advance(100)
    camera.b.write_memory(TRACE + 88, bytes(4))
    start = camera.b.virtual_ticks
    stills.press(20)
    camera.advance(3500, lambda: camera.word(TRACE + 88) > 0)
    print(f"Pressed at once: live view after {(camera.b.virtual_ticks - start) / 12000:.0f} ms, focus {lens.place()}", flush=True)
    stills.saved(1)
    found = [sharp(n) for n in (1, 2)]
    print(f"Contrast of the photos: {found[0]:.2f} beside the focus, {found[1]:.2f} in focus", flush=True)
    assert abs(lens.place() - 1500) <= near and found[1] > found[0] * 1.3

    # At C the lens follows while the button is down.
    camera.b.session.set_position("focus_mode_selector", "C")
    lens.scene(600)
    assert lens.press()[0] == "in focus"
    for place in (900, 300, 1700):
        lens.scene(place, 0)
        start = camera.b.virtual_ticks
        camera.advance(3000, lambda: lens.noticed() is None)
        camera.advance(3000, lambda: lens.noticed() == "in focus")
        print(f"Followed to {place}: {lens.place()} after {(camera.b.virtual_ticks - start) / 12000:.0f} ms", flush=True)
        assert abs(lens.place() - place) <= near
    lens.release()
    # The button goes up at any moment, or the lens comes off. The next search is as good.
    camera.b.session.set_position("focus_mode_selector", "S")
    lens.scene(1500)
    for ms in (30, 80, 150, 250, 350, 450, 600):
        camera.pin(2, 0)
        camera.advance(ms)
        lens.release()
    camera.pin(2, 0)
    camera.advance(200)
    camera.pin(4, 1)
    camera.advance(100)
    assert lens.noticed() is None
    camera.pin(2, 1)
    camera.pin(4, 0)
    camera.advance(1500)
    lens.scene(700)
    assert lens.press("cold-focus")[0] == "in focus" and abs(lens.place() - 700) <= near
    lens.release()
    # An eye comes or goes meanwhile. The picture has another size then.
    for near_by, place in ((1, 1500), (0, 300)):
        lens.scene(place)
        camera.pin(2, 0)
        camera.advance(150)
        lens.native.set_proximity("control_bus0", 0x44, near_by)
        camera.advance(2500)
        print(f"Viewfinder {'on' if near_by else 'off'} during the search for {place}: {lens.place()}", flush=True)
        assert abs(lens.place() - place) <= near
        camera.pin(2, 1)
        camera.advance(300)
    # Nothing to see: the lens goes back, and the photo is taken all the same.
    camera.b.set_scene_rgb(6, 4, bytes([128]) * 72)
    camera.advance(600)
    before = lens.place()
    said, ms = lens.press("cold-focus-not")
    camera.advance(50)                  # the lens says where it is a little later
    assert said == "not in focus" and lens.place() == before, (said, lens.place(), before)
    camera.pin(3, 0)
    camera.advance(60)
    camera.pin(3, 1)
    camera.pin(2, 1)
    stills.saved(1)
    lens.check()
    print("PASS  Autofocus on the middle of the picture, following, by hand, and a photo in any case")


def cold_retry():
    """Transfers that fail in the middle. Three in a row cost nothing. After four the photo is lost, and the camera says so,
    but the next one is fine, and so is Review."""
    camera = Cold()
    stills = Stills(camera)

    def fails(direction, times):
        camera.b.native.card_data_fault(camera.media.name, json.dumps(
            dict(direction=direction, sector=None, after_sectors=5, occurrences=times)))

    stills.take(1, ("JPG",))
    fails("write", 3)
    stills.take(2, ("JPG",))
    camera.jpeg(2)
    assert not camera.noticed()
    fails("write", 4)
    stills.taken()
    camera.advance(20000, lambda: camera.word(TRACE + 84))
    camera.advance(300)
    assert camera.word(TRACE + 84) == 5 and camera.noticed()
    camera.b.write_memory(TRACE + 84, bytes(4))
    camera.b.native.card_clear_data_faults(camera.media.name)
    before = len(camera.names())
    stills.taken()
    camera.advance(20000, lambda: len(camera.names()) > before)
    camera.advance(300)
    assert len(camera.names()) == before + 1
    fails("read", 3)
    camera.key(890, 6)
    camera.screen(1, "cold-retry", 3)
    check_card(camera.media.medium(), lost=None)
    assert not camera.field("crashes")
    print("PASS  Transfers that fail are tried again, and a photo that is lost takes nothing with it")


def cold_exfat():
    """An SDXC card's file system. Kaizen stores and shows photos on it, and Fuji's software goes on with the same card."""
    camera = Cold()
    stills = Stills(camera)
    stills.take(1, ("JPG",))
    camera.card(False)
    camera.b.native.card_insert(camera.media.name, exfat({"NOTES.TXT": b"Somebody's"}), False, False)
    camera.media = Exfat.for_board(camera.b)
    camera.card(True)
    assert camera.names() == ["KAIZEN.SET", "NOTES.TXT"], camera.names()
    camera.key(890, 6)
    camera.screen(1, "cold-exfat", 0)
    camera.key(650)
    camera.setup("both")
    stills.take(2, ("JPG", "DNG"))                  # numbers go on over a change of cards
    stills.take(3, ("JPG", "DNG"))
    camera.key(890, 6)
    verify(camera.screen(1, "cold-exfat", 2), camera.jpeg(3))
    camera.key(650)
    stills.taken()
    power_off(camera)
    camera.jpeg(4)
    stills.read(4)
    assert camera.media.read("NOTES.TXT") == b"Somebody's" and camera.kept()[3] == 2

    # The boot ROM cannot read this card, so the same camera starts with Fuji's software.
    fuji = Camera(previous=camera)
    fuji.media = Exfat.for_board(fuji.b)
    fuji.launch()
    stills = Stills(fuji)
    assert fuji.kept()[3] == 2
    stills.take(5, ("JPG", "DNG"))
    stills.native(False)
    fuji.setup("jpeg")
    fuji.shutter(True)
    names = fuji.names()
    print(names, flush=True)
    for number in (2, 3, 4, 5, 6):
        fuji.jpeg(number)
    fuji.key(890, 6)
    verify(fuji.screen(1, "cold-exfat-fuji", 5), fuji.jpeg(6))
    print("PASS  Photos and settings on an exFAT card, by Kaizen alone and next to Fuji's software")


def erase(camera, turn=1):
    """Setup with "Format card" turned to "Erase all", and OK."""
    camera.key(100)
    for key in (400, 400):
        camera.key(key, 8)
    camera.dial(turn)
    camera.advance(200)
    panel = camera.b.read_memory(camera.word(0xc7c1f4) & 0x3fffffff, 720 * 480 * 4)
    Image.frombytes("RGBA", (720, 480), bytes(panel), "raw", "ABGR").convert("RGB").save(OUT / f"cold-erase-{turn > 0}.png")
    camera.key(100)
    assert not camera.word(TRACE)


def cold_swap():
    """A card change cancels the selection and the queued request, even with the shutter held."""
    def replace(camera, locked=False):
        camera.card(False, 150)
        camera.b.native.card_insert(camera.media.name, exfat({"NOTES.TXT": b"keep"}), False, False)
        camera.media = Exfat.for_board(camera.b)
        camera.b.native.card_contacts(camera.media.name, True, locked)
        camera.advance(600)

    camera = Cold()
    camera.key(100)
    for _ in range(2):
        camera.key(400, 8)
    camera.dial(1)
    camera.advance(200)
    replace(camera)
    camera.key(100)
    camera.advance(2000)
    assert "NOTES.TXT" in camera.names() and not camera.word(TRACE)

    camera = Cold()
    stills = Stills(camera)
    stills.hardware(1)                       # keep the writer occupied until after the swap
    stills.taken()
    erase(camera)
    replace(camera)
    assert not camera.word(TRACE + 80)
    stills.saved(1)
    camera.advance(500)
    assert "NOTES.TXT" in camera.names() and "DSCF0001.JPG" in camera.names()

    camera = Cold()
    camera.pin(2, 0)
    camera.advance(100)
    replace(camera, True)
    before = camera.media.medium().revision
    watch(camera.b, (0xfff5000c, 0xfff50010))
    camera.pin(2, 1)
    camera.advance(300)
    Stills(camera).press()
    camera.advance(4000, lambda: camera.word(TRACE + 84) == 5)
    assert not any(value >> 24 & 63 in (24, 25) for _, _, value in written(camera.b))
    assert camera.media.medium().revision == before and camera.names() == ["NOTES.TXT"]
    print("PASS  Card removal cancels both stages of erase and a held press cannot bypass the lock")


def cold_contacts():
    """The switch beside the card opens for a moment, as when something knocks on the camera. That is no other card. And
    OK on "Erase all" again while it is at it."""
    camera = Cold()
    stills, shown = Stills(camera), Mounted(camera)

    def bounce(ms):
        while camera.media.state()["busy"]:     # the virtual card allows that only between two transfers
            camera.b.run(400)
        camera.media.board.native.card_contacts(camera.media.name, False, False)
        end = camera.b.virtual_ticks + ms * 12000
        while camera.b.virtual_ticks < end:
            camera.b.run(4000)
        camera.media.board.native.card_contacts(camera.media.name, True, False)

    bounce(5)                               # with nothing to do
    camera.advance(400)
    camera.setup("both")
    stills.taken()
    for _ in range(12):                     # while the photo is stored
        camera.advance(60)
        bounce(4)
    stills.saved(2)
    camera.key(890, 6)
    camera.screen(1, "cold-contacts")
    bounce(5)
    camera.advance(300)
    assert camera.word(TRACE) == 1          # Review stays
    camera.key(890, 6)
    camera.advance(300)
    # Out for longer than that.
    bounce(40)
    camera.advance(600)
    stills.take(2, ("JPG", "DNG"))
    check_card(camera.media.medium())

    camera.setup("jpeg")
    stills.hardware(1)                      # core 1 is busy with that until after both
    stills.taken()
    erase(camera)
    erase(camera)
    camera.advance(100)
    assert shown.noticed() is None
    stills.saved(1)
    camera.advance(1500)
    assert shown.noticed() is None and [name for name in camera.names() if name.endswith(("JPG", "DNG"))] in ([], ["DSCF0003.JPG"])
    print("PASS  A contact that bounces costs no photo, and a second erase waits for the first")


def cold_faults():
    """Inject stalled devices into a test image. Let the compiler locate the private state."""
    from build import link_arm

    with TemporaryDirectory() as directory:
        source, program = Path(directory) / "addresses.c", Path(directory) / "test.bin"
        source.write_text(f'#include "{Path(__file__).with_name("cold.c")}"\n' + """
            const uint32_t addresses[] = { 0x42abcdef, 0xfe12bcd1,
                (uint32_t)&exposure.waiting, (uint32_t)&exposure.gain_at,
                (uint32_t)&store_memory.used, (uint32_t)&clocks_memory, (uint32_t)&lens.is.scan, (uint32_t)&store_memory.last };
        """)
        data = link_arm(source, 0x398000)
        program.write_bytes(data)
        at = data.index(struct.pack("<II", 0x42abcdef, 0xfe12bcd1))
        waiting, gain_at, used, lock, scan, last = struct.unpack_from("<6I", data, at + 8)
        camera = Cold(program=program)
        camera.b.write_memory(gain_at, struct.pack("<I", 60000))
        camera.b.write_memory(waiting, bytes([1]))
        stills = Stills(camera)
        stills.press()
        camera.advance(3500)
        assert camera.word(TRACE + 84) == 1 and not camera.word(TRACE + 88)
        camera.b.write_memory(waiting, bytes([0]))
        camera.advance(300)
        stills.take(1, ("JPG",))

        # A fault in the update abandons this core's request. The worker can still develop.
        camera.b.write_memory(lock, struct.pack("<I", 1))
        camera.crash()
        camera.advance(100)
        assert not camera.word(lock)
        stills.taken()
        camera.advance(3000, lambda: camera.word(TRACE + 80) == 2)
        camera.advance(200)
        assert camera.field("crashes") == 1 and not camera.word(TRACE + 84)
        camera.jpeg(2)

        # A stuck writer owns the SD host throughout shutdown. No concurrent status command.
        camera.b.write_memory(used, struct.pack("<I", 1))
        watch(camera.b, (0xfff5000c, 0xfff50010))
        assert 3 <= power_off(camera) < 6
        assert not written(camera.b)

        # A slow lens that finds nothing looks everywhere, and the photo waits for that.
        camera = Cold(program=program, lens="prime")
        lens, stills = Mounted(camera), Stills(camera)
        camera.advance(900)
        camera.b.session.set_position("focus_mode_selector", "S")
        camera.b.set_scene_rgb(6, 4, bytes([128]) * 72)
        camera.b.write_memory(scan, struct.pack("<i", 600))
        camera.advance(600)
        start = camera.b.virtual_ticks
        stills.press()
        camera.advance(9000, lambda: camera.word(TRACE + 84) or camera.word(TRACE + 80) == 1)
        print(f"A photo {(camera.b.virtual_ticks - start) / 12000:.0f} ms after the press, with a slow lens", flush=True)
        assert camera.b.virtual_ticks - start > 3500 * 12000 and not camera.word(TRACE + 84)
        lens.check()

        # A saved 9999 must not make a new folder on every start.
        camera = Cold(program=program)
        camera.b.write_memory(last, struct.pack("<I", 9999))
        choose_drive(camera, 2)
        camera.advance(500)
        assert struct.unpack_from("<H", camera.media.medium().read("KAIZEN.SET"), 512 + 17)[0] == 9999
        camera = Cold(camera)
        Stills(camera).take(1, ("JPG",))
        camera.advance(500)
        camera = Cold(camera)
        Stills(camera).take(2, ("JPG",))

        # A dead peer holding the clock lock cannot leave the magnets energized forever.
        camera = Cold(program=program)
        camera.b.write_memory(lock + 4, struct.pack("<I", 1))
        try:
            Stills(camera).press()
            camera.advance(1000)
        except Exception:
            if not camera.b.failure:
                raise
        assert camera.b.failure and camera.b.failure["message"].startswith("supply off:"), camera.b.failure
    print("PASS  Stalled exposure, a slow lens, abandoned clock requests and shutdown with a busy card")


def cold_safety():
    """Startup leftovers, capture timestamps, overlapping failures and power with a held shutter."""
    def partial(board):
        block = 0x20000
        first = bytes(board.native.nand_medium("nand").read(7 * block, block))
        number = 0x29 << 1
        number |= number.bit_count() & 1
        note = (number.to_bytes(2, "big") * 2).ljust(64, bytes([255]))
        board.write_memory(0xcbf114, struct.pack("<I", 1))
        board.write_memory(0x2068000 + 5 * block, b"missing!")
        return [(0x37a * block, first)], [(0x37a * 64 + i, note) for i in range(64)]

    camera = Cold(flash=partial)
    assert camera.word(TRACE + 124) >> 16 == 7 and camera.field("drive_kept") == 0
    assert bytes(camera.b.read_memory(0x2068000 + 5 * 0x20000, 8)) == bytes(8)
    stills = Stills(camera)
    camera.speed("4")
    watch(camera.b, (0xfff89040, 0xfff89044), (0xfff890c0, 0xfff890c4), (0xfff1038c, 0xfff10390))
    stills.press()
    events = written(camera.b)
    supply = next(t for t, a, v in events if a == 0xfff890c0 and v == 0x800080)
    run = next(t for t, a, v in events if a == 0xfff89040 and v == 0x20002)
    brake = next(t for t, a, v in events if a == 0xfff89040 and v == 0x40004)
    opened = next(t for t, a, v in events if t > brake and a == 0xfff1038c and v == 0x10002)
    # Allow one millisecond for the firmware's whole-ms clock.
    assert run - supply >= 6 and opened - brake >= 11, (supply, run, brake, opened)
    assert not camera.word(TRACE + 88)
    camera.b.write_memory(TRACE + 84, struct.pack("<I", 5))  # previous write failed mid-exposure
    camera.advance(3000, lambda: camera.word(TRACE + 80) == 1)
    stills.stored = 1
    assert camera.word(TRACE + 84) == 5
    choose_drive(camera, 10)
    stills.press()
    camera.advance(11000)
    stills.saved(1)
    choose_drive(camera, 0)
    stills.take(3, ("JPG",))
    times = [datetime.strptime(camera.jpeg(i).getexif().get_ifd(34665)[36867], "%Y:%m:%d %H:%M:%S") for i in (2, 3)]
    assert 0 <= (times[1] - times[0]).total_seconds() < 6, times
    camera.pin(2, 0)
    camera.advance(150)
    assert power_off(camera) < 2
    camera = Cold()
    camera.pin(2, 0)
    samples = list(camera.b.session.adc_samples("adc"))
    samples[5] = 500
    camera.b.session.set_adc_samples("adc", samples)
    try:
        camera.advance(14000)
    except Exception:
        if not camera.b.failure:
            raise
    assert camera.b.failure and camera.b.failure["message"].startswith("supply off:")
    print("PASS  Partial calibration, stale drive, overlapping failures, timer dates and held-button shutdown")


def cold_erase():
    """The card is empty after two deliberate steps in Setup. It still starts Kaizen, and the numbers go on."""
    camera = Cold()
    program = camera.media.medium().read("FM_EXR2.BIN")
    camera.setup("both")
    stills = Stills(camera)
    stills.take(1, ("JPG", "DNG"))
    stills.take(2, ("JPG", "DNG"))
    erase(camera, -1)
    camera.advance(500)
    assert "DSCF0002.DNG" in camera.names()
    start = camera.b.virtual_ticks
    erase(camera)
    camera.advance(3000, lambda: camera.names() == ["FM_EXR2.BIN", "KAIZEN.SET"])
    print(f"Empty {(camera.b.virtual_ticks - start) / 12000:.0f} ms after Setup was opened", flush=True)
    camera.advance(300)
    assert camera.media.medium().read("FM_EXR2.BIN") == program and camera.kept()[3] == 2 and not camera.noticed()
    check_card(camera.media.medium())
    camera.key(890, 6)
    camera.screen(1, "cold-erase", 0)
    camera.key(650)
    # A photo that is not on the card yet is stored there afterwards. Without the hardware its JPEG takes seconds.
    stills.hardware(1)
    stills.taken()
    erase(camera)
    stills.saved(2)
    stills.hardware(0)
    assert camera.names() == ["DSCF0003.DNG", "DSCF0003.JPG", "FM_EXR2.BIN", "KAIZEN.SET"], camera.names()
    erase(camera)
    camera.advance(3000, lambda: len(camera.names()) == 2)
    power_off(camera)
    check_card(camera.media.medium())

    again = Cold(camera)
    stills = Stills(again)
    stills.take(4, ("JPG", "DNG"))
    check_card(again.media.medium())
    again.card(False)
    again.b.native.card_insert(again.media.name, exfat({"NOTES.TXT": b"Somebody's"}), False, False)
    again.media = Exfat.for_board(again.b)
    again.card(True)
    stills.take(5, ("JPG", "DNG"))
    erase(again)
    again.advance(2000)
    assert again.names() == ["KAIZEN.SET"], again.names()
    stills.take(6, ("JPG", "DNG"))
    assert again.names() == ["DSCF0006.DNG", "DSCF0006.JPG", "KAIZEN.SET"], again.names()

    locked = Cold(locked=True)
    before = locked.media.state()["revision"]
    erase(locked)
    locked.advance(500)
    assert locked.noticed("cold-erase-locked") and locked.media.state()["revision"] == before
    print("PASS  Erasing the card takes two steps, leaves what starts Kaizen, and photos still to come are safe")


def cold_prepare():
    """A card without a file system gets one in Setup. macOS likes it, puts Kaizen on it, and the camera starts from it."""
    camera = Cold()
    stills = Stills(camera)
    camera.setup("both")
    stills.take(1, ("JPG", "DNG"))
    # From another system: a partition table for large disks, and data where the new file system comes.
    foreign = CardMedium.blank(json.dumps(dict(sectors=16777216, max_dirty_sectors=1 << 21)))
    foreign.write_sectors(0, bytes(446) + struct.pack("<4x B3xII", 0xee, 1, 0xffffffff) + bytes(48) + b"\x55\xaa" + b"EFI PART".ljust(512, b"\1") + b"\xa5" * 32 * 512)
    foreign.write_sectors(8192, b"\xa5" * 512 * 20000)
    camera.card(False)
    camera.b.native.card_insert(camera.media.name, foreign, False, False)
    camera.card(True)
    assert camera.media.medium().sparse_sectors() == foreign.sparse_sectors()
    stills.press()
    camera.advance(4000, lambda: camera.word(TRACE + 84))
    camera.advance(500)
    assert camera.noticed() and camera.media.medium().sparse_sectors() == foreign.sparse_sectors()
    began = camera.b.virtual_ticks
    erase(camera)

    def ready():
        try:
            return camera.names() == ["KAIZEN.SET"]
        except Exception:                       # no file system yet
            return False

    camera.advance(4000, ready)
    print(f"Ready {(camera.b.virtual_ticks - began) / 12000:.0f} ms after Setup was opened", flush=True)
    check_card(camera.media.medium())
    stills.take(2, ("JPG", "DNG"))
    check_card(camera.media.medium())
    power_off(camera)

    camera.b.native.card_insert(camera.media.name, by_mac(camera.media.medium(), {"FM_EXR2.BIN": (OUT / "FM_EXR2.BIN").read_bytes()}), False, False)
    again = Cold(camera)
    stills = Stills(again)
    stills.take(3, ("JPG", "DNG"))
    check_card(again.media.medium())
    print("PASS  A card without a file system gets one, which macOS accepts and the camera starts from")


def cold_first(steps=(1, 2, 3)):
    """The three builds for the first starts on a camera, with a lens on it. Each does all that somebody could do with
    it, but nothing that it must not: `docs/first-start.md`."""
    CARD, PORTS, CURTAINS = 0xfff5000c, 0xfff89000, (0xfff100c4, 0xfff100d8)
    SHUTTER = {(1, 1), (1, 2), (3, 4), (3, 5), (3, 7), (7, 0), (7, 1), (2, 11)}     # and the ultrasound
    LENS = {(2, 12), (2, 14), (2, 15), (13, 2), (13, 5), (13, 8)}
    ranges = [(at, at + 4) for at in (CARD, *CURTAINS)] + [(PORTS + port * 0x40 + at, PORTS + port * 0x40 + at + 8) for port in range(16) for at in (0, 12)]

    def moved(writes):
        """The pins that were high, and those that were anything else than what the table at the start has made them."""
        pins, table, high, moved = {}, None, set(), set()
        for _, address, value in writes:
            port, at = divmod(address - PORTS, 0x40)
            if table is None and port == 15 and value >> 16 in (1, 4):
                table = dict(pins)                      # the lamp: the pins are ready
            if value == 0xffff0000:                     # nothing is driven any more, when the camera goes off
                continue
            if not at:
                high |= {(port, pin) for pin in range(16) if value >> pin & value >> 16 + pin & 1}
            wide = 2 if at >= 12 else 1
            for n in range(16 // wide):
                if value >> 16 + n * wide & (1 << wide) - 1:
                    pin, now = (port, n + (8 if at == 16 else 0), min(at, 12)), value >> n * wide & (1 << wide) - 1
                    if table is not None and table.get(pin) != now:
                        moved.add(pin[:2])
                    pins[pin] = now
        return high, moved

    for step in steps:
        name, flash = ("1-look", "2-photos", "3-shutter")[step - 1], []

        def contents(board):
            medium = board.native.nand_medium("nand")
            flash.append([bytes(medium.read(at * 0x20000, 0x20000)) for at in range(1024)])
            return [], []

        camera = Cold(program=ROOT / "build/kaizen/first-start" / name / "FM_EXR2.BIN", lens="prime", watched=ranges, flash=contents)
        card = camera.media.medium().revision
        frames, luma = camera.live_frames(500), camera.field("luma")
        assert not camera.field("trouble") and frames > 10 and abs(luma - LUMA) < 8, (camera.field("trouble"), frames, luma)
        stills = Stills(camera)
        for _ in range(2):
            stills.press()
            camera.advance(1500)
        if step == 1:
            assert camera.noticed("cold-first-1")       # Photo not taken
        else:
            stills.saved(2)
            assert not camera.noticed()
            stills.take(3, ("JPG",))
        # Q menu with another look, Setup, Play, the viewfinder, and the self-timer that is stopped.
        camera.quick_menu(0)
        camera.dial(1)
        camera.key(100)
        camera.advance(300)
        assert camera.field("committed") == 1
        camera.key(100)
        assert camera.word(TRACE) == 4
        for key in (400, 400):
            camera.key(key, 8)
        camera.dial(1)
        camera.advance(200)
        panel = camera.b.read_memory(camera.word(0xc7c1f4) & 0x3fffffff, 720 * 480 * 4)
        Image.frombytes("RGBA", (720, 480), bytes(panel), "raw", "ABGR").convert("RGB").save(OUT / f"cold-first-{step}-setup.png")
        for key in (400, 400):
            camera.key(key, 8)
        camera.key(100)
        camera.advance(200)
        panel = camera.b.read_memory(camera.word(0xc7c1f4) & 0x3fffffff, 720 * 480 * 4)
        Image.frombytes("RGBA", (720, 480), bytes(panel), "raw", "ABGR").convert("RGB").save(OUT / f"cold-first-{step}-about.png")
        camera.key(650)
        camera.key(650)
        camera.advance(300)
        assert not camera.word(TRACE)
        camera.key(890, 6)
        camera.advance(2500)
        assert camera.word(TRACE) == 1
        camera.key(890, 6)
        native = camera.b.native if hasattr(camera.b.native, "set_proximity") else camera.b._native
        for near in (1, 0):
            native.set_proximity("control_bus0", 0x44, near)
            camera.advance(900)
        if step > 1:
            assert [one for one in camera.names() if one.startswith("DSCF")] == [f"DSCF{n:04}.JPG" for n in (1, 2, 3)], camera.names()
        assert not camera.field("crashes") and not camera.word(TRACE + 112) and camera.field("phase") == 2
        medium, seconds = camera.media.medium(), power_off(camera)
        writes = written(camera.b)
        commands = [value >> 24 & 63 for _, address, value in writes if address == CARD]
        commands = {("A" if before == 55 else "") + str(one) for before, one in zip([0] + commands, commands)}
        curtains = sum(address in CURTAINS and value >> 16 & 1 for _, address, value in writes)
        high, pins = moved(one for one in writes if one[1] >= PORTS)
        print(f"{name}: off after {seconds:.1f} s, card commands {' '.join(sorted(commands))}, curtains {curtains}, "
              f"the shutter's pins {sorted(high & SHUTTER)}", flush=True)
        assert not pins & LENS and high & SHUTTER == (SHUTTER if step == 3 else set()), (pins & LENS, high)
        assert curtains > 4 if step == 3 else not curtains
        if step == 1:
            assert camera.media.medium().revision == card and commands <= {
                "0", "2", "3", "7", "8", "9", "10", "12", "13", "17", "18", "55", "6", "A6", "A13", "A41", "A42", "A51", "16"}
            assert camera.names() == ["FM_EXR2.BIN"]
        else:
            check_card(camera.media.medium())
        contents(camera.b)                              # only the start block, which was put there for the test
        assert [at for at, (old, new) in enumerate(zip(*flash)) if old != new] == [2]
    print("PASS  The builds for the first starts only do what each of them may")


def cold_broken():
    """A start that cannot go all the way. The lamp keeps saying how far it came, and the camera can be switched off."""
    LAMP = 0xfff893c0
    # Without the factory's data there is no screen, and without the sensor's tables no picture.
    for name, broken, lamp in (("factory", (7, 8, 9), (False, True)), ("tables", (0x19,), (True, True))):
        camera = Cold(broken=broken, watched=[(LAMP, LAMP + 4)])
        camera.advance(1500)
        for pin in (2, 3):
            camera.pin(pin, 0)
            camera.advance(200)
        for pin in (3, 2):
            camera.pin(pin, 1)
        camera.quick_menu(0)
        camera.key(100)
        camera.key(100)
        camera.key(890, 6)
        camera.advance(1000)
        assert not camera.field("crashes") and camera.word(TRACE + 124) >> 16 == (6 if name == "factory" else 1), hex(camera.word(TRACE + 124))
        seconds, level = power_off(camera), 0xffff
        writes = [value for _, _, value in written(camera.b)]
        for value in writes[:-1]:                   # the last lets go of all pins
            level = level & ~(value >> 16) | value & value >> 16
        print(f"Without the {name}: off after {seconds:.1f} s, lamp green {not level & 4}, orange {not level & 1}", flush=True)
        assert (not level & 4, not level & 1) == lamp and seconds < 2
        assert camera.names() in (["FM_EXR2.BIN"], ["FM_EXR2.BIN", "KAIZEN.SET"]), camera.names()
    # A crash on the way: the first word to the screen's panel. The lamp stays orange.
    from build import link_arm

    with TemporaryDirectory() as directory:
        source, program, boards = Path(directory) / "crash.c", Path(directory) / "crash.bin", []
        source.write_text(f'#include "{Path(__file__).with_name("cold.c")}"\nconst uint32_t sends[] = {{ 0x42abcdef, (uint32_t)&serial_send }};\n')
        data = bytearray(link_arm(source, 0x398000))
        at = struct.unpack_from("<I", data, data.index(struct.pack("<I", 0x42abcdef)) + 4)[0] - 0x398000
        data[at:at + 4] = struct.pack("<I", 0xef000000)
        program.write_bytes(data)
        try:
            Cold(program=program, watched=[(LAMP, LAMP + 4)], flash=lambda board: (boards.append(board), ([], []))[1])
            raise AssertionError("It started")
        except TimeoutError:
            camera = Cold.__new__(Cold)
            camera.b = boards[0]
    assert camera.field("crashes") == 1 and camera.field("phase") == 1
    seconds = power_off(camera)
    lamp = [value for _, _, value in written(camera.b)]
    print(f"After a crash: off after {seconds:.1f} s, lamp {[hex(value) for value in lamp]}", flush=True)
    assert lamp[-3:] == [0x40004, 0x10000, 0xffff0000] and seconds < 1
    # The battery has gone during an exposure, so the shutter is closed: neither open nor held. The motor has to open it, with
    # the same steps as after a photo. The virtual shutter always starts open, and complains when the motor goes on from there.
    PORTS, boards = 0xfff89000, []
    try:
        Cold(contacts=((0, 6, 0), (0, 9, 0), (0, 2, 0)), watched=[(PORTS + 0x40, PORTS + 0x44), (PORTS + 0xc0, PORTS + 0xc4)],
             flash=lambda board: (boards.append(board), ([], []))[1])
        raise AssertionError("The shutter stays closed")
    except Exception as error:
        assert "driven past" in str(error), error
    seen = [((address - PORTS >> 6, pin), value >> pin & 1) for _, address, value in written(boards[0])
            for pin in range(16) if value >> 16 + pin & 1 and (address - PORTS >> 6, pin) in ((1, 1), (1, 2), (3, 4), (3, 5), (3, 7))]
    assert seen[-7:] == [((3, 4), 0), ((3, 5), 1), ((3, 7), 1), ((3, 4), 1), ((3, 5), 1), ((1, 1), 1), ((1, 2), 0)], seen
    print("PASS  A start that fails stops in order, says where, and can be switched off")


def cold_ram():
    """What the RAM holds before the start is anything on a camera. In the emulator it is the same byte everywhere, which
    hides a program that forgets to clear something. Here it is random, and then what the start before this one has left."""
    def start(contents, previous=None):
        def fill(board):
            for at in range(0, RAM, MB) if contents else ():
                old, new = bytes(board.read_memory(at, MB)), bytearray(contents(at))
                for page in range(0, MB, 1024) if len(set(old)) > 1 else ():       # the boot ROM's own
                    if len(set(old[page:page + 1024])) > 1:
                        new[page:page + 1024] = old[page:page + 1024]
                board.write_memory(at, bytes(new))
            board.write_memory(kaizen.STATE, bytes(256))        # or Cold() sees that the one before is running
            return [], []

        camera = Cold(flash=fill)
        frames, luma, trouble = camera.live_frames(300), camera.field("luma"), camera.field("trouble")
        assert not trouble and abs(luma - LUMA) < 5 and frames > 10, (trouble, luma, frames, hex(camera.word(TRACE + 124)))
        camera.setup("both")
        photos = Stills(camera).take(1, ("JPG", "DNG"))
        camera.key(890, 6)
        camera.screen(1, "cold-ram", 1)
        camera.key(650)
        assert not camera.field("crashes")
        left = [bytes(camera.b.read_memory(at, MB)) for at in range(0, RAM, MB)] if not contents else None
        assert power_off(camera) < 2
        return photos, left

    MB, RAM = 1 << 20, 0x20000000
    noise = random.Random(7).randbytes(3 * MB)
    first, left = start(None)
    again, _ = start(lambda at: noise[at // MB * 4099 * 4 % MB:][:MB])
    assert again == first
    again, _ = start(lambda at: left[at // MB])
    assert again == first
    print("PASS  Kaizen starts from any contents of the RAM, and takes the same photo, bit for bit")


def cold_flash():
    """Flash with bad blocks, and the factory's data the way a used camera has them: in one record of 33 blocks
    that lie anywhere. One that has always been empty has no block. The virtual camera has only its short copy."""
    block, size, EMPTY = 0x20000, 0x420000, 12
    record = bytearray()

    def worn(board):
        flash = board.native.nand_medium("nand")
        record[:] = bytes(flash.read(7 * block, 0x42000)).ljust(size, b"\0")
        for n in range(3, 33):
            record[(n + 1) * block - 0x100:(n + 1) * block - 0xf0] = b"block %02d of 33  " % n
        record[EMPTY * block:(EMPTY + 1) * block] = b"\xff" * block
        data, spare = [], []

        def note(number, good=True):
            number <<= 1
            number |= number.bit_count() & 1
            return (number.to_bytes(2, "big") * 2 + b"\xff" + (b"\xff" if good else b"\0")).ljust(64, b"\xff")

        def put(place, content, number, good=True, last=None):
            data.append((place * block, bytes(content)))
            spare.extend((place * 64 + page, note(number if page < 63 or last is None else last, good)) for page in range(64))

        places = random.Random(5).sample(range(0x37a, 0x3cb), 35)
        bad, unfinished = sorted(places)[:2]            # the first that a search meets
        put(bad, b"\xee" * block, 0x29 + 5, good=False)
        put(unfinished, b"\xdd" * block, 0x29 + 6, last=0x29 + 7)
        for n, place in enumerate(one for one in places if one not in (bad, unfinished)):
            if n != EMPTY:
                put(place, record[n * block:(n + 1) * block], 0x29 + n)
        # And one among the software, which goes on in the block after it.
        data.append((0x11 * block, bytes(flash.read(0x10 * block, 0x30 * block))))
        spare.append((0x10 * 64, note(0x7fff, good=False)))
        return data, spare

    camera = Cold(flash=worn)
    assert bytes(camera.b.read_memory(0x2068000, size)) == record, "the short copy" if camera.word(0xbfd92c) else "nothing"
    assert not camera.field("trouble") and abs(camera.field("luma") - LUMA) < 5
    Stills(camera).take(1, ("JPG",))
    camera.jpeg(1)
    print("PASS  Kaizen finds Fuji's tables and the factory's data around bad blocks")


def still_off():
    """The power switch while Kaizen has the camera: with nothing to do, with two photos waiting, with the shutter open,
    and with the self-timer running, which it stops."""
    previous = None
    for count, kind in ((0, "nothing"), (2, "two photos waiting"), (1, "the shutter open"), (0, "the self-timer running")):
        camera = Camera(previous=previous)
        camera.launch()
        stills = Stills(camera)
        if count:
            camera.setup("both")
        if count == 1:
            camera.speed("T")
            stills.press()
            camera.advance(700)
            assert not camera.word(TRACE + 88)
        for _ in range(count - 1 and count):
            stills.taken()
        if count == 2:
            camera.key(890, 6)
            camera.screen(1, "still-off", count=count)
        if "timer" in kind:
            choose_drive(camera, 2)
            stills.press()
            camera.advance(500)
        print(f"Off {power_off(camera):.1f} s after the switch with {kind}", flush=True)
        assert camera.word(TRACE + 80) == 2 * count and not camera.word(TRACE + 84) and not camera.field("crashes")
        previous = camera
    assert "DSCF0004" not in camera.media.medium().tree()
    for number in (1, 2, 3):
        time = float(camera.jpeg(number).getexif().get_ifd(34665)[33434])
        assert len(stills.read(number)) == 34282496 and (time > 0.5) == (number == 3), time
    check_card(camera.media.medium())
    print("PASS  The power switch works under Kaizen, and photos that were waiting are stored first")


def still_card():
    """Stills in a row, a press while one is stored, one by Fuji, the highest ISO, and a restart."""
    camera = Camera()
    camera.launch()
    stills = Stills(camera)
    camera.setup("raw")
    camera.speed("125")
    files = {n: stills.take(n) for n in (1, 2)}
    # A press while one is stored is a photo like any other.
    stills.taken()
    camera.advance(9000, lambda: camera.media.state()["busy"])
    stills.taken(60)
    stills.saved(2)
    files |= {n: stills.read(n) for n in (3, 4)}
    # Review shows one from memory while core 1 stores it, and later from the card.
    stills.taken()
    camera.advance(9000, lambda: camera.media.state()["busy"])
    camera.key(890, 6)
    memory = camera.screen(1, "still-storing", count=5)
    camera.key(890, 6)
    stills.saved(1)
    files[5] = stills.read(5)
    camera.key(890, 6)
    assert camera.screen(1, "still-stored", count=5).tobytes() == memory.tobytes()
    camera.key(890, 6)
    camera.advance(300)
    # Fuji sees what Kaizen has stored and goes on with the next number.
    stills.native(False)
    camera.shutter(True)
    stills.native(True)
    assert stills.read(6, "RAF").startswith(b"FUJIFILMCCD-RAW ")
    camera.quick_menu(1)
    camera.dial(5)
    camera.key(100)
    camera.advance(900)
    assert camera.field("iso_kept") == 6
    files[7] = stills.take(7)
    tags = Image.open(BytesIO(files[7])).getexif()
    print(f"ISO {tags.get_ifd(34665)[34855]}, BaselineExposure {float(tags[50730])}", flush=True)
    assert tags.get_ifd(34665)[34855] == 6400 and 1.4 < float(tags[50730]) < 1.6
    dates = [Image.open(BytesIO(data)).getexif()[306] for data in files.values()]
    assert dates == sorted(dates) and all(date[:2] == "20" for date in dates), dates
    check_card(camera.media.medium())

    camera.pin(9, 0, 2)  # Fn2 exits Kaizen.
    camera.advance(120)
    camera.pin(9, 1, 2)
    camera.advance(1300)
    assert camera.field("phase") == 3
    strict_rec.stock_power_off(camera.b, firmware_document(registry.load(FID)), on_progress=lambda _: None)
    fresh = Camera(previous=camera)
    fresh.launch()
    again = Stills(fresh)
    files[8] = again.take(8)
    medium = fresh.media.medium()
    assert all(medium.read(f"DCIM/100_FUJI/DSCF{n:04}.DNG") == data for n, data in files.items())
    check_card(medium)
    print("PASS  Seven stills in one sequence with Fuji's, highest ISO, restart and a clean file system")


def filled(medium, free):
    """The empty card with all but a few clusters taken. They belong to no file."""
    sectors = medium.sparse_sectors()
    start, = struct.unpack_from("<I", sectors[0], 454)
    boot = sectors[start]
    reserved, copies = struct.unpack_from("<H", boot, 14)[0], boot[16]
    size, = struct.unpack_from("<I", boot, 36)
    table = bytearray(b"\xff\xff\xff\x0f" * (128 * size))
    for sector in range(size):
        old = sectors.get(start + reserved + sector)
        for i in range(128 if old else 0):
            if any(old[4 * i:4 * i + 4]):
                table[512 * sector + 4 * i:512 * sector + 4 * i + 4] = old[4 * i:4 * i + 4]
    table[4 * 100:4 * (100 + free)] = bytes(4 * free)
    for copy in range(copies):
        medium.write_sectors(start + reserved + copy * size, bytes(table))
    return medium


def still_failure():
    """No frame from the sensor, a card with room for a JPEG but not for its DNG, and a shutter that does not close."""
    camera = Camera(free_clusters=600)
    camera.launch()
    stills = Stills(camera)
    camera.setup("both")
    camera.speed("125")
    # Take the write that turns RAW on out of the loaded code: the store to
    # +4 after the one to +0x350. The base register is +4 itself.
    size = (OUT / "resident.bin").stat().st_size & ~3
    code = struct.unpack(f"<{size // 4}I", camera.b.read_memory(kaizen.HOME, size))
    found = [i for i, word in enumerate(code) if word & 0x0ff00fff == 0x05800000 and any(
        old & 0x0fff0fff == 0x0580034c | word & 0xf0000 for old in code[max(i - 12, 0):i])]
    assert len(found) == 1, found
    at, luma = kaizen.HOME + 4 * found[0], camera.mean_y()

    def failed(failure, files):
        returned = camera.field("returns")
        stills.press()
        camera.advance(20000, lambda: camera.word(TRACE + 84) == failure)
        camera.advance(3000)
        assert camera.word(TRACE + 80) == files and camera.field("photos") == 0
        assert camera.field("phase") == 2 and camera.field("returns") == returned
        assert not camera.field("crashes") and abs(camera.mean_y() - luma) < 2 and camera.live_frames(200) > 3, camera.mean_y() - luma
        print(f"Failure {failure}: live view after {camera.word(TRACE + 88)} ms", flush=True)
        # Orange above the shooting line, until any press.
        assert camera.noticed(f"still-failure-{failure}")

    camera.b.write_memory(at, struct.pack("<I", 0xe1a00000))
    failed(4, 0)
    camera.b.write_memory(at, struct.pack("<I", code[found[0]]))
    failed(5, 1)
    camera.jpeg(1)
    assert "DNG" not in str(camera.media.medium().tree())
    camera.setup("raw")
    failed(5, 1)
    assert "DSCF0002" not in str(camera.media.medium().tree())
    camera.setup("jpeg")
    # A motor that does not start, so the shutter stays open. The electronic one takes over.
    # The code has 0x20002, its first pin high, and then 0x40000, its second pin low.
    start = [i for i in range(len(code) - 3) if [word & 0xffff0fff for word in (*code[i:i + 2], code[i + 3])]
             == [0xe3000002, 0xe3400002, 0xe3a00701]]
    assert len(start) == 1, start
    camera.b.write_memory(kaizen.HOME + 4 * start[0], struct.pack("<I", code[start[0]] - 2))
    failed(6, 1)
    camera.speed("T")
    camera.advance(1000)
    luma = camera.mean_y()                  # the live picture for T has its own brightness
    failed(6, 1)
    camera.speed("125")
    stills.stored = 1
    stills.take(2, ("JPG",))
    camera.jpeg(2)
    # Only what was filled in advance belongs to no file.
    check_card(camera.media.medium(), 261951 - 600 - 1)
    print("PASS  Live view returns without a frame, with a full card and with a stuck shutter, and no empty file stays")


def still_locked():
    """A card with its lock on: live view goes on, a notice says it, and the card stays as it is."""
    camera = Camera(locked=True)
    camera.launch()
    stills = Stills(camera)
    camera.speed("125")
    before = camera.media.state()["revision"]
    for _ in range(2):
        camera.b.write_memory(TRACE + 84, bytes(4))
        stills.press()
        camera.advance(20000, lambda: camera.word(TRACE + 84))
        camera.advance(300)
        assert camera.word(TRACE + 84) == 5 and not camera.word(TRACE + 80) and camera.live_frames(200) > 3
        assert camera.field("phase") == 2 and not camera.field("returns") and not camera.field("crashes")
    camera.setup("raw")                     # until the camera is off
    camera.advance(300)
    state = camera.media.state()
    assert state["protected"] and state["revision"] == before and not state["data_faults"]
    camera.key(890, 6)
    camera.advance(3000, lambda: camera.word(TRACE) == 1)
    assert not camera.word(TRACE + 4) and not camera.word(TRACE + 8)  # no error and no photos
    print("PASS  A locked card stays as it is, and live view goes on")


def exfat(files=()):
    """A card with exFAT, as SDXC cards have it. The emulator itself only makes FAT32."""
    total, start, table, heap, spc = 16777216, 32768, 2048, 4096, 256
    clusters = (total - start - heap) // spc
    def checksum(data, bits, skip=()):
        value = 0
        for i, byte in enumerate(data):
            if i not in skip:
                value = ((value >> 1 | value << bits - 1) + byte) & ((1 << bits) - 1)
        return value

    upper = struct.pack("<30H", 0xffff, 0x61, *range(0x41, 0x5b), 0xffff, 0x10000 - 0x7b)
    contents = [bytes((clusters + 7) // 8), upper, bytes(spc * 512)]                # the last is the root
    entries = [struct.pack("<BB22s", 0x83, 6, "KAIZEN".encode("utf-16le")).ljust(32, b"\0"), bytes(32),
               struct.pack("<B3xI12xIQ", 0x82, checksum(upper, 32), 3, len(upper))]
    fat, at = [0xfffffff8, 0xffffffff] + [0xffffffff] * 3, 5
    for name, data in dict(files).items():
        text = name.encode("utf-16le")
        entry = bytearray(struct.pack("<BB2xH26x", 0x85, 2, 0x20) + struct.pack(
            "<BBxBH2xQ4xIQ", 0xc0, 3, len(name), checksum(name.upper().encode("utf-16le"), 16), len(data), at, len(data))
            + struct.pack("<BB30s", 0xc1, 0, text))
        struct.pack_into("<3I", entry, 8, *[(2026 - 1980) << 25 | 1 << 21 | 1 << 16] * 3)
        struct.pack_into("<H", entry, 2, checksum(entry, 16, (2, 3)))
        entries.append(bytes(entry))
        contents.append(data)
        at += -(-len(data) // (spc * 512))
    contents[0] = ((1 << at - 2) - 1).to_bytes(len(contents[0]), "little")
    entries[1] = struct.pack("<B19xIQ", 0x81, 2, len(contents[0]))
    contents[2] = b"".join(entries).ljust(spc * 512, b"\0")
    boot = bytearray(11 * 512)
    boot[:11] = b"\xeb\x76\x90EXFAT   "
    struct.pack_into("<QQ5IIHHBBBBB", boot, 64, start, total - start, table, heap - table, heap, clusters, 4, 0x4b5a4e31, 0x100, 0,
                     9, 8, 1, 0x80, 0xff)
    boot[120:510] = b"\xf4" * 390
    for sector in range(9):
        boot[sector * 512 + 510:sector * 512 + 512] = b"\x55\xaa"
    boot += struct.pack("<I", checksum(boot, 32, (106, 107, 112))) * 128
    medium = CardMedium.blank(json.dumps(dict(sectors=total, max_dirty_sectors=1 << 21)))
    medium.write_sectors(0, bytes(446) + struct.pack("<4sB3sII", b"\0\xfe\xff\xff", 7, b"\xfe\xff\xff", start, total - start)
                         + bytes(48) + b"\x55\xaa")
    medium.write_sectors(start, bytes(boot) * 2)
    medium.write_sectors(start + table, struct.pack("<5I", *fat).ljust(512, b"\0"))
    at = 2
    for data in contents:
        medium.write_sectors(start + heap + (at - 2) * spc, data.ljust(-(-len(data) // 512) * 512, b"\0"))
        at += -(-len(data) // (spc * 512))
    return medium


class Exfat(CardFiles):
    """What macOS finds on the emulated camera's exFAT card, after macOS has checked it. The emulator itself only reads FAT32."""
    revision = None

    def medium(self):
        medium = super().medium()
        if medium.revision != self.revision:
            self.revision, self.files = medium.revision, on_mac(medium)
        return self

    def tree(self):
        return json.dumps(sorted(self.files))

    def read(self, path):
        return self.files[path]


def by_mac(medium, files):
    """The card after macOS has put these files on it."""
    with TemporaryDirectory() as directory:
        path, place = Path(directory).resolve() / "card.img", Path(directory).resolve() / "card"
        place.mkdir()
        with path.open("wb") as image:
            image.truncate(medium.sectors * 512)
            for sector, data in medium.sparse_sectors().items():
                image.seek(sector * 512)
                image.write(data)
        found = plistlib.loads(subprocess.run(["hdiutil", "attach", "-nomount", "-imagekey", "diskimage-class=CRawDiskImage",
                                               "-plist", path], capture_output=True, check=True).stdout)["system-entities"]
        disk, part = sorted((entry["dev-entry"] for entry in found), key=len)
        try:
            subprocess.run(["diskutil", "mount", "nobrowse", "-mountPoint", place, part], capture_output=True, check=True)
            for name, data in files.items():
                with (place / name).open("wb") as file:
                    file.write(data)
                    file.flush()
                    fcntl.fcntl(file, fcntl.F_FULLFSYNC)    # or what macOS has not written yet is lost
            subprocess.run(["diskutil", "unmount", place], capture_output=True, check=True)
        finally:
            subprocess.run(["hdiutil", "detach", "-force", disk], capture_output=True, check=True)
        after = CardMedium.blank(json.dumps(dict(sectors=medium.sectors, max_dirty_sectors=1 << 21)))
        with path.open("rb") as image:
            at = 0
            while at < medium.sectors * 512:
                try:
                    at = os.lseek(image.fileno(), at, os.SEEK_DATA)
                except OSError:                 # only a hole is left
                    break
                end = os.lseek(image.fileno(), at, os.SEEK_HOLE)
                # Keep sparse-file seeks independent of Python's buffered read position.
                for pos in range(at, end, 1 << 20):
                    after.write_sectors(pos // 512, os.pread(image.fileno(), min(1 << 20, end - pos), pos))
                at = end
        for name, data in files.items():
            assert bytes(after.read(name)) == data, f"Image import lost {name}"
        return after


def on_mac(medium):
    with TemporaryDirectory() as directory:
        path, place = Path(directory).resolve() / "card.img", Path(directory).resolve() / "card"
        place.mkdir()
        with path.open("wb") as image:
            image.truncate(medium.sectors * 512)
            for sector, data in medium.sparse_sectors().items():
                image.seek(sector * 512)
                image.write(data)
        # A file as a disk that nothing can write to. No other disk has a part in this.
        found = plistlib.loads(subprocess.run(["hdiutil", "attach", "-readonly", "-nomount", "-imagekey", "diskimage-class=CRawDiskImage",
                                               "-plist", path], capture_output=True, check=True).stdout)["system-entities"]
        disk, part = sorted((entry["dev-entry"] for entry in found), key=len)
        try:
            check = subprocess.run(["/sbin/fsck_exfat", "-n", part.replace("disk", "rdisk", 1)], capture_output=True, text=True)
            assert not check.returncode and "appears to be OK" in check.stdout, check.stdout + check.stderr
            subprocess.run(["diskutil", "mount", "readOnly", "-mountPoint", place, part], capture_output=True, check=True)
            return {str(file.relative_to(place)): file.read_bytes() for file in place.rglob("*") if file.is_file()}
        finally:
            subprocess.run(["hdiutil", "detach", "-force", disk], capture_output=True, check=True)


def check_card(medium, lost=0):
    """The file system as macOS sees it, with so many clusters that belong to no file, or any number. The image has holes, so it takes little room."""
    sectors = medium.sparse_sectors()
    start, length = struct.unpack_from("<2I", sectors[0], 454)
    with TemporaryDirectory() as directory:
        path = Path(directory) / "card.img"
        with path.open("wb") as image:
            image.truncate(length * 512)
            for sector, data in sectors.items():
                if sector >= start:
                    image.seek((sector - start) * 512)
                    image.write(data)
        check = subprocess.run(["/sbin/fsck_msdos", "-n", path], capture_output=True, text=True)
    found = re.findall(r"Found (\d+) orphaned", check.stdout)
    wrong = [line for line in check.stdout.splitlines() if not re.match(
        r"\*\* |Warning: (Found (orphan cluster|\d+ orphaned)|Free space in FSInfo|\d+ files)|Fix\?|: no", line) and line.strip()]
    print(f"Card: {check.stdout.strip().splitlines()[-1].removeprefix('Warning: ')}", flush=True)
    assert not wrong and (lost is None or [int(n) for n in found] == [lost] * bool(lost) and (lost or not check.returncode)), (
        check.stdout + check.stderr)


def burst(high):
    camera = Camera(continuous=True)
    # Navigate stock DRIVE before starting the resident. Both rows use the
    # same continuous drive, with the faster rate one step to the right.
    camera.b.session.press("drive_button")
    camera.advance(90)
    camera.b.session.release("drive_button")
    camera.advance(400)
    assert camera.word(0xca7e28) and not camera.word(0xcbf114)
    for value in ([675, 400, 835] if high else [675, 400]):
        camera.key(value, 8)
        camera.advance(400)
    camera.key(100)
    camera.advance(400)
    assert not camera.word(0xca7e28) and camera.word(0xcbf114) == 1
    camera.launch(electronic=True)
    name = "burst-high" if high else "burst-low"
    count = 0
    # Fuji answers the continuous request only after every frame's face
    # detection. The second hold checks that Kaizen can hand over again.
    for hold in (1750, 700):
        released = camera.b.virtual_ticks + (350 + hold) * 12000
        camera.shutter(True, hold_ms=hold, timeout_ms=12000)
        assert not camera.word(0xcd3e70) and not camera.word(0xcd3e78)
        took, count = camera.field("photos") - count, camera.field("photos")
        assert took >= 2, took
        seconds = (camera.b.virtual_ticks - released) / 12e6 - 0.2
        print(f"{name} {hold} ms hold: {took} frames, back {seconds:.2f} s after release", flush=True)
    files = json.loads(camera.media.medium().tree())[0]["children"][0]["children"]
    assert sorted(f["name"] for f in files) == [f"DSCF{i:04}.JPG" for i in range(1, count + 1)]
    for i in range(1, count + 1):
        assert camera.jpeg(i).getexif().get_ifd(34665)[33434] > 0
    camera.key(890, 6)
    camera.advance(3000, lambda: camera.word(TRACE + 36) > 0)
    camera.key(650)
    grid = camera.screen(2, name, count=count)
    for slot in range(min(count, 12)):
        x, y = 24 + 170 * (slot % 4), 24 + 122 * (slot // 4)
        verify(grid.crop((x, y, x + 162, y + 108)), camera.jpeg(count - slot).convert("RGB"))
    print(f"PASS  {name}: two holds, {count} full-resolution JPEGs, returns and grid")


def long_exposure():
    camera = Camera()
    camera.launch()
    # Dial changes happen under Kaizen. Fuji sees them at shutter handoff.
    for number, (position, speed, hold, seconds) in enumerate((
            ("4", 3, 150, 0.25), ("T", 2, 150, 2.0),
            ("B", 1, 2500, 2.5), ("B", 1, 5000, 5.0),
            ("125", 8, 150, 1 / 125)), 1):
        camera.b.session.set_position("shutter_speed_dial", position)
        camera.advance(250)
        assert camera.field("speed") == speed
        camera.shutter(True, hold_ms=hold, timeout_ms=18000)
        exif = camera.jpeg(number).getexif().get_ifd(34665)
        actual = float(exif[33434])
        print(f"Dial {position}, held {hold} ms, EXIF {actual:g} s", flush=True)
        assert abs(actual - seconds) <= seconds * 0.04
    assert "DSCF0006" not in camera.media.medium().tree()
    print("PASS  Fixed, Time and Bulb shutter settings, then return to 1/125")


def restart():
    camera = Camera()
    camera.launch()
    default = camera.b.read_memory(0xcb6906, 1)[0]
    camera.key(100)
    camera.dial(1)  # RAW
    camera.key(400, 8)
    camera.dial(2)  # LCD +2
    camera.key(100)
    camera.advance(200)
    assert camera.kept()[3:] == (1, 4)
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
    """The LCD's light follows the dial in Setup, from the factory's value for each level. BACK and the shutter undo it."""
    camera = Camera()
    camera.launch()
    native = camera.b.native if hasattr(camera.b.native, "transaction_watch_begin") else camera.b._native
    factory = camera.word(0xbfd92c) & 0x3fffffff
    levels = {level: 4 * camera.b.read_memory(factory + 0xe27 + level, 1)[0] for level in range(-2, 3)}
    assert len(set(levels.values())) == 5 and sorted(levels.values(), reverse=True) == list(levels.values())

    def light(act):
        native.transaction_watch_begin([(0xfff86008, 0xfff8600c)], 100000)
        act()
        return [t["value"] for t in json.loads(native.transaction_watch_end())["transactions"] if t["operation"] == "write"]

    returned, previous = camera.field("returns"), 0
    for level in (2, -2, -1, 1, 0):
        camera.key(100)
        camera.key(400, 8)
        turn = 1 if level > previous else -1
        assert light(lambda: camera.dial(level - previous)) == [levels[n] for n in range(previous + turn, level + turn, turn)]
        assert light(lambda: camera.key(100)) == []
        camera.advance(200)
        assert camera.kept()[4] == level + 2 and camera.field("returns") == returned
        previous = level
    for leave in (lambda: camera.key(650), lambda: camera.shutter(False)):
        camera.key(100)
        camera.key(400, 8)
        assert light(lambda: camera.dial(1)) == [levels[1]]
        assert light(leave) == [levels[0]]
    assert camera.kept()[4] == 2
    check_card(camera.media.medium())
    print("PASS  The LCD's light at all five levels while the dial turns, kept on the card, and undone")


def settings():
    """What Kaizen remembers, without Fuji: on the card, over a restart, and for the next photo."""
    camera = Camera()
    camera.launch()
    stills = Stills(camera)
    camera.speed("125")
    assert "KAIZEN.SET" not in camera.media.medium().tree()     # nothing has changed yet
    for row, turn in enumerate((4, 3, DRIVES[2])):
        camera.quick_menu(row)
        camera.dial(turn)
        camera.key(100)
        camera.advance(300)
    choice = tuple(camera.field(name) for name in ("committed", "iso_kept", "drive_kept"))
    assert choice[0] == 4 and choice[2] == DRIVES[2], choice
    camera.setup("both")
    assert camera.kept() == (*choice, 2, 2), camera.kept()
    # A choice that is undone is not kept.
    camera.quick_menu(1)
    camera.dial(-1)
    camera.key(650)
    camera.advance(300)
    assert camera.kept() == (*choice, 2, 2)
    # Right before the power goes, and with photos on their way.
    stills.taken()
    camera.setup("raw")
    power_off(camera)
    assert camera.kept() == (*choice, 1, 2) and not camera.field("returns") and not camera.field("crashes")
    camera.jpeg(1)
    stills.read(1)
    fresh = Camera(previous=camera)
    for address, value in ((0xcbf18c, 2), (0xcbf170, 0), (0xcbf268, 0)):    # Fuji's own do not matter: Auto, JPEG, no timer
        fresh.b.write_memory(address, struct.pack("<I", value))
    fresh.launch()
    assert tuple(fresh.field(name) for name in ("committed", "iso_kept", "drive_kept")) == choice
    again = Stills(fresh)
    start = fresh.b.virtual_ticks
    tags = Image.open(BytesIO(again.take(2))).getexif().get_ifd(34665)
    assert tags[34855] == 100 << choice[1] and fresh.b.virtual_ticks - start > 2 * 12_000_000
    assert "DSCF0002.JPG" not in fresh.media.medium().tree() and fresh.kept() == (*choice, 1, 2)
    check_card(fresh.media.medium())
    # The first Burst build and the older timer build both wrote 1. The
    # reader must not guess, and changing Drive must leave the old slot intact.
    old = bytearray(512)
    struct.pack_into("<8sI5B", old, 0, b"KAIZEN 1", 7, 4, 3, 1, 2, 2)
    checksum = 0x811c9dc5
    for byte in old[:-4]:
        checksum = ((checksum ^ byte) * 0x01000193) & 0xffffffff
    struct.pack_into("<I", old, 508, checksum)
    legacy = Camera(files={"KAIZEN.SET": bytes(512) + bytes(old)})
    legacy.launch()
    assert tuple(legacy.field(name) for name in ("committed", "iso_kept", "drive_kept")) == (4, 3, 0)
    choose_drive(legacy, "burst")
    records = legacy.media.medium().read("KAIZEN.SET")
    assert records[512:] == old and records[:8] == b"KAIZEN 2" and records[12:17] == bytes((4, 3, 1, 2, 2))
    upgraded = Camera(previous=legacy)
    upgraded.launch()
    assert upgraded.field("drive_kept") == DRIVES["burst"]
    print("PASS  Look, ISO, timer, files and brightness are on the card, survive the power switch and count for the next photo")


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
        if mode == "handoff":
            handoff()
        elif mode == "review":
            review()
        elif mode == "review-shapes":
            review_shapes()
        elif mode == "review-others":
            review_others()
        elif mode == "timers":
            timers()
        elif mode == "preview":
            preview()
        elif mode == "auto-iso":
            auto_iso()
        elif mode == "look-range":
            look_range()
        elif mode == "still-burst":
            still_burst()
        elif mode == "cold-halation":
            cold_halation()
        elif mode == "cold-burst":
            cold_burst()
        elif mode in ("burst-low", "burst-high"):
            burst(mode == "burst-high")
        elif mode == "electronic":
            electronic()
        elif mode == "still":
            still()
        elif mode == "still-shutter":
            still_shutter(("125", "4000", "250", "30"))
        elif mode == "still-shutter-slow":
            still_shutter(("60", "15", "4"))
        elif mode == "still-endless":
            still_endless()
        elif mode == "still-review":
            still_review()
        elif mode == "still-jpeg":
            still_jpeg()
        elif mode == "still-off":
            still_off()
        elif mode in ("still-hardware-low", "still-hardware-high"):
            still_hardware(mode == "still-hardware-high")
        elif mode == "still-repair":
            still_repair()
        elif mode == "still-long":
            still_long()
        elif mode == "still-leave":
            still_leave()
        elif mode == "off":
            off()
        elif mode == "cold":
            cold()
        elif mode == "cold-card":
            cold_card()
        elif mode == "cold-long":
            cold_long()
        elif mode == "cold-roundtrip":
            cold_roundtrip()
        elif mode == "cold-compression":
            cold_compression()
        elif mode == "cold-fast":
            cold_fast()
        elif mode == "cold-crash":
            cold_crash()
        elif mode == "cold-balance":
            cold_balance()
        elif mode == "cold-power":
            cold_power()
        elif mode == "cold-finder":
            cold_finder()
        elif mode == "cold-lens":
            cold_lens()
        elif mode == "cold-frames":
            cold_frames()
        elif mode == "cold-prism":
            cold_prism()
        elif mode == "cold-focus":
            cold_focus()
        elif mode in ("cold-focus-zoom", "cold-focus-steps"):
            cold_focus("xf18-55" if mode == "cold-focus-zoom" else "xf27")
        elif mode == "cold-retry":
            cold_retry()
        elif mode == "cold-exfat":
            cold_exfat()
        elif mode == "cold-prepare":
            cold_prepare()
        elif mode == "cold-erase":
            cold_erase()
        elif mode == "cold-flash":
            cold_flash()
        elif mode == "cold-swap":
            cold_swap()
        elif mode == "cold-contacts":
            cold_contacts()
        elif mode == "cold-safety":
            cold_safety()
        elif mode == "cold-faults":
            cold_faults()
        elif mode == "cold-broken":
            cold_broken()
        elif mode == "cold-ram":
            cold_ram()
        elif mode.startswith("cold-first"):
            cold_first((1, 2, 3) if mode == "cold-first" else (int(mode[-1]),))
        elif mode == "still-press":
            still_press()
        elif mode == "still-card":
            still_card()
        elif mode == "still-failure":
            still_failure()
        elif mode == "still-locked":
            still_locked()
        elif mode == "long":
            long_exposure()
        elif mode == "restart":
            restart()
        elif mode in ("metering", "metering-scenes"):
            metering(mode == "metering-scenes")
        elif mode == "light-changes":
            light_changes()
        elif mode == "brightness":
            brightness()
        elif mode == "settings":
            settings()
        elif mode == "sequence":
            sequence()
        else:
            run(mode)
