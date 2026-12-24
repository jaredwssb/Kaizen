"""X-E2 4.11 stock boot, Kaizen Setup, capture, playback and return to shooting.

Run via make session-run. Requires the local reference emulator and private
firmware inputs. Only the emulated board is accessed.
"""
import asyncio
import json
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
    def __init__(self, previous=None, *, continuous=False):
        doc = firmware_document(registry.load(FID))
        recipe = emulator_target.RECIPES[FID]
        def restore(board):
            previous.b.retain_persistent_media(board)
            CardFiles.for_board(board).retain(previous.media.medium(), True, False)

        self.b = asyncio.run(strict_rec.boot(
            doc, prepare(FID), {}, stock_card=True, card_present=True,
            cold_observer=restore if previous else None,
            option_overlay_id=recipe.still_option_overlay_id, instruction_limit=1_200_000_000,
            # Continuous drive waits for a face result on every frame. A single
            # electronic shot stalls if the virtual detector gives one early.
            stock_face_results=continuous))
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

    def launch(self, *, electronic=False):
        assert self.word(0xf9ecf4) == 0xeaffff23
        self.b.write_memory(kaizen.HOME, (OUT / "resident.bin").read_bytes())
        self.b.write_memory(0x620000, bytes(0x2000))
        state = bytearray(kaizen.STATE_BYTES)
        struct.pack_into("<4I", state, 0, 0x4b5a4e52, 0, 3000, 1)
        struct.pack_into("<I", state, 0xc8 + 4 * kaizen.UI.index("stay"), 1)
        self.b.write_memory(kaizen.STATE, bytes(state))
        self.b.write_memory(TRACE, bytes(76))
        self.b.write_memory(0x391000, (OUT / "launch.bin").read_bytes())
        self.b.write_memory(0x393000, struct.pack("<2I", electronic, 0))
        branch = 0xea000000 | (((0x391000 - 0xf9ecf4 - 8) >> 2) & 0xffffff)
        self.b.write_memory(0xf9ecf4, struct.pack("<I", branch))
        self.pin(2, 0)
        self.advance(150)
        self.pin(2, 1)
        self.advance(1500)
        assert self.word(0x393004) == 100 and self.field("phase") == 2
        assert self.word(0xf9ecf4) == 0xeaffff23

    def quick_menu(self, row):
        self.pin(5, 0, 4)
        self.advance(60)
        self.pin(5, 1, 4)
        self.advance(500)
        for _ in range(row):
            self.key(400, 8)
        assert self.field("menu") == 1 and self.field("row") == row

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

    def shutter(self, capture, hold_ms=150, timeout_ms=8000):
        returned = self.field("returns")
        self.pin(2, 0)
        self.advance(350)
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
    print(f"PASS  {mode} capture, SD playback, grid and shutter return", flush=True)


def handoff():
    camera = Camera()
    camera.launch()
    camera.quick_menu(0)
    camera.dial(-2)  # Silver
    camera.key(100)
    assert camera.field("committed") == 5
    # During refresh, just before refresh, and after it has finished.
    for number, (speed, delay, phase) in enumerate((("125", 450, 5), ("60", 300, 2),
                                                   ("125", 850, 2)), 1):
        camera.b.session.set_position("shutter_speed_dial", speed)
        camera.advance(delay)
        assert camera.field("phase") == phase
        camera.shutter(True)
        assert camera.field("photos") == number and camera.field("committed") == 5
        picture = camera.jpeg(number)
        assert abs(float(picture.getexif().get_ifd(34665)[33434]) * int(speed) - 1) < 0.04
        red, green, blue = picture.split()
        assert not ImageChops.difference(red, green).getbbox()
        assert not ImageChops.difference(red, blue).getbbox()
        assert ImageStat.Stat(green).stddev[0] > 5
    print("PASS  Silver reaches every JPEG before, during and after preview handoff")


def timers():
    camera = Camera()
    camera.launch()
    durations = []
    for number, seconds in enumerate((2, 10, 0), 1):
        camera.quick_menu(2)
        slot = (0, 2, 10).index(seconds)
        camera.dial(slot - camera.field("timer"))
        camera.key(100)
        assert camera.field("timer_kept") == slot
        start = camera.b.virtual_ticks
        camera.shutter(True, timeout_ms=seconds * 1000 + 8000)
        durations.append((camera.b.virtual_ticks - start) / 12_000_000)
        assert camera.field("photos") == number and camera.field("timer_kept") == slot
        camera.jpeg(number)
    # Compare with an untimed shot on the same board, including card writes.
    assert abs(durations[1] - durations[0] - 8) < 0.3, durations
    added = [round(elapsed - durations[-1], 2) for elapsed in durations[:2]]
    assert abs(added[0] - 2) < 0.25 and abs(added[1] - 10) < 0.25, added
    print(f"PASS  Self-timer selection and return to normal shooting. Added seconds {added}")


def preview():
    camera = Camera()
    camera.launch()

    def mean_y():
        # Read both Y samples in each YYCbCr pair. Sensor settings alone do
        # not establish that the displayed buffer has changed.
        address = camera.word(0xc7c180) & 0x3ffffff0
        frame = camera.b.read_memory(address, 720 * 480 * 2)
        mean = (sum(frame[::4]) + sum(frame[1::4])) / (720 * 480)
        assert abs(mean - camera.field("luma")) < 5
        return mean

    def refreshed(previous, label):
        camera.advance(4000, lambda: camera.field("phase") == 2 and camera.field("returns") > previous)
        camera.advance(250)
        assert camera.field("returns") == previous + 1 and not camera.field("trouble")
        assert not camera.field("crashes") and not camera.field("unrestored")
        mean = mean_y()
        print(f"{label}, mean Y {mean:.1f}", flush=True)
        return mean

    # Pass through 1/250 without stopping. Only the final detent should
    # cause a handoff. The shutter stays up until the final capture.
    returned = camera.field("returns")
    camera.b.session.set_position("shutter_speed_dial", "250")
    camera.advance(120)
    camera.b.session.set_position("shutter_speed_dial", "125")
    mid = refreshed(returned, "1/125 ISO 200")
    camera.b.session.set_position("shutter_speed_dial", "1000")
    dark = refreshed(returned + 1, "1/1000 ISO 200")
    camera.b.session.set_position("shutter_speed_dial", "60")
    light = refreshed(returned + 2, "1/60 ISO 200")
    assert dark + 10 < mid < light - 10

    for confirm in (False, True):
        camera.quick_menu(1)
        camera.dial(2)
        assert camera.field("iso") == 3 and camera.field("iso_kept") == 1
        camera.key(100 if confirm else 650)
        if not confirm:
            camera.advance(550)
            assert camera.field("returns") == returned + 3 and camera.field("iso") == 1
            assert abs(mean_y() - light) < 2
    bright = refreshed(returned + 3, "1/60 ISO 800")
    assert bright > light + 15 and camera.field("iso_kept") == 3
    assert "DSCF" not in camera.media.medium().tree()
    camera.shutter(True)
    tags = camera.jpeg(1).getexif().get_ifd(34665)
    assert tags[34855] == 800 and abs(float(tags[33434]) - 1 / 60) < 0.001
    print("PASS  Live pixels follow shutter and confirmed ISO, cancel leaves ISO alone, capture agrees")


def native_burst():
    camera = Camera()
    camera.launch()

    def trace(index):
        return camera.word(TRACE + index * 4)

    def send(index, value):
        camera.b.write_memory(TRACE + index * 4, struct.pack("<I", value))

    def receive(name):
        assert trace(13) == trace(14) + 1
        assert trace(17) == 0x400000 + 384 * 244 * 2 and trace(18) == 259404
        data = camera.b.read_memory(trace(17), trace(18))
        image = Image.open(BytesIO(data))
        assert image.format == "TIFF" and image.size == (360, 240)
        image.load()
        assert ImageStat.Stat(image.convert("L")).stddev[0] > 2
        (OUT / f"native-{name}.tif").write_bytes(data)
        send(14, trace(13))

    for rate in (3, 7):
        send(12, rate)
        for cycle in range(2):
            camera.pin(2, 0)
            camera.advance(100)
            camera.pin(3, 0)
            start = camera.b.virtual_ticks
            count = 0
            # Use short CPU slices at the release edge. A 5 ms polling
            # interval can overshoot the start of the next exposure.
            end = start + 12_000_000
            while camera.b.virtual_ticks < end:
                camera.b.run(40000 if end - camera.b.virtual_ticks > 12000 else 1000)
                assert not camera.b.failure, camera.b.failure
                assert not trace(16), trace(16)
                if trace(13) != trace(14):
                    count += 1
                    receive(f"{rate}-{cycle}-{count}")
            camera.pin(3, 1)
            camera.pin(2, 1)
            camera.advance(400, lambda: not trace(15) or trace(13) != trace(14))
            if trace(13) != trace(14):
                count += 1
                receive(f"{rate}-{cycle}-{count}")
            camera.advance(200)
            assert count == rate, (count, rate)
            assert not trace(15) and not trace(16) and trace(13) == trace(14)
            assert camera.field("phase") == 2 and not camera.field("crashes")
            assert not camera.word(0xcd3e78) and not camera.field("returns")
        print(f"PASS  Two one-second holds at {rate} fps", flush=True)

    # Release with a transfer in flight. Lose the first acknowledgment,
    # then verify that a fresh press publishes exactly one new frame.
    for dropped in (True, False):
        before = trace(13)
        camera.pin(2, 0)
        camera.pin(3, 0)
        camera.advance(200, lambda: trace(15) == 1)
        camera.pin(3, 1)
        camera.pin(2, 1)
        camera.advance(400, lambda: trace(13) != before)
        if not dropped:
            receive("release")
        camera.advance(600)
        assert trace(16) == (3 if dropped else 0)
        assert not trace(15) and trace(14) == trace(13) == before + 1
    send(12, 0)
    camera.shutter(True)
    camera.jpeg(1)
    print("PASS  Native bursts, release and full-resolution JPEG on the same board")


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
        if mode == "handoff":
            handoff()
        elif mode == "timers":
            timers()
        elif mode == "preview":
            preview()
        elif mode == "native-burst":
            native_burst()
        elif mode in ("burst-low", "burst-high"):
            burst(mode == "burst-high")
        elif mode == "electronic":
            electronic()
        elif mode == "long":
            long_exposure()
        elif mode == "restart":
            restart()
        elif mode == "brightness":
            brightness()
        elif mode == "sequence":
            sequence()
        else:
            run(mode)
