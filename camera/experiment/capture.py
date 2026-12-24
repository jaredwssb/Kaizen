# /// script
# requires-python = ">=3.10"
# dependencies = ["unicorn==2.1.4", "pyelftools==0.32", "pillow>=11"]
# ///
"""Drive the standalone ARM capture experiment with a simulated X-E2 mosaic sensor."""
from io import BytesIO
import json
from pathlib import Path
import struct
import sys

from PIL import Image, ImageChops, ImageOps, ImageStat
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_PROT_READ, UC_PROT_WRITE
from unicorn.arm_const import UC_CPU_ARM_CORTEX_R5F, UC_ARM_REG_PC

from run import DEVICES, ROOT, load

SIZE = 360, 240
FRAME, SENSOR = 0x220000, 0x400000
Q, RIGHT, OK, HALF, FULL = 49, 44, 1, 7, 8


def scene(flat=None):
    source = ROOT / "apps/web/public/features/playback/img/85.webp"
    rgb = ImageOps.fit(Image.open(source).convert("RGB"), SIZE)
    catalog = json.loads((ROOT / "catalog/bodies/xe2/body.json").read_text())
    imaging = catalog["hardware"]["board"]["imaging"]
    color = imaging["capture_color"]
    ox, oy = imaging["sensor_capture"]["cfa_origin"]
    gains, cfa = color["reference_white"], color["sensor_cfa"]
    assert color["black"] == 0 and color["full_scale"] == 16380
    linear = []
    for i in range(256):
        v = i / 255
        x = v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4
        linear.append([round(x * color["full_scale"] * gains[1] / gain) for gain in gains])
    width, height = SIZE
    data = bytearray()
    for y in range(-2, height + 2):
        for x in range(-2, width + 2):
            channel = cfa[((oy + y) % 6) * 6 + (ox + x) % 6]
            pixel = flat or rgb.getpixel((min(max(x, 0), width - 1), min(max(y, 0), height - 1)))
            data.extend(struct.pack("<H", linear[pixel[channel]][channel]))
    return bytes(data)


class Board:
    def __init__(self, path):
        self.cpu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.cpu.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_R5F)
        self.pc = load(self.cpu, path)
        self.cpu.mem_map(SENSOR, 0x80000, UC_PROT_READ)
        self.raw = scene()
        self.pending = self.completed = self.transferred = 0
        self.delay = 2
        self.short = False
        self.cpu.mem_map(FRAME, 0x55000, UC_PROT_READ | UC_PROT_WRITE)
        self.cpu.mmio_map(DEVICES, 4096, self.read, None, self.write, None)
        self.shots, self.images, self.requests = [], [], []
        self.rejected = []
        self.generation = 1
        self.files = []

    def read(self, cpu, offset, size, user):
        if offset == 52 and size == 4:
            if self.pending and self.countdown == 0:
                data = self.raw[:-2] if self.short else self.raw
                self.cpu.mem_write(self.destination, data)
                self.transferred = len(data) // 2
                self.completed, self.pending = self.pending, 0
            if self.pending:
                self.countdown -= 1
            return self.completed
        if offset == 56 and size == 4:
            return self.transferred
        if offset == 36 and size == 4:
            return self.generation
        assert size == 4 and offset in (0, 4, 8)
        if offset == 0 and self.state is not None:
            cpu.emu_stop()
            return 0
        return self.inputs[offset // 4]

    def write(self, cpu, offset, size, value, user):
        assert size == 4
        if offset == 40:
            assert value == SENSOR
            self.destination = value
        elif offset == 44:
            assert 2 * value == len(self.raw)
        elif offset == 48:
            assert value and not self.pending and value != self.completed
            self.pending, self.countdown = value, self.delay
        elif offset == 60:
            assert value == self.pending
            self.pending = 0
        elif offset == 12:
            self.requests.append((value, self.target))
        elif offset == 16:
            self.target = value
        elif offset == 20:
            self.state = value
        elif offset == 24:
            self.shots.append(value)
        elif offset == 28:
            assert 0 < value <= 0x55000
            data = bytes(cpu.mem_read(FRAME, value))
            image = Image.open(BytesIO(data))
            assert image.format == "TIFF" and image.mode == "RGB" and image.size == SIZE
            assert image.tag_v2[305] == "Kaizen" and image.n_frames == 1
            assert image.tag_v2[273][0] + image.tag_v2[279][0] == len(data)
            image.load()
            self.files.append(data)
            self.images.append(image)
        elif offset == 32:
            self.rejected.append(value)
        else:
            raise AssertionError(offset)

    def step(self, key=0, completion=0, success=True):
        self.inputs = key, completion, int(success)
        self.state = None
        self.cpu.emu_start(self.pc, 0, count=4_000_000)
        self.pc = self.cpu.reg_read(UC_ARM_REG_PC)
        assert self.state is not None, "guest missed its next input poll"
        return self.state

    def finish(self):
        for _ in range(SIZE[1] + 33):
            if len(self.images) == len(self.shots) - sum(v in (3, 5, 6) for v in self.rejected):
                return self.images[-1]
            self.step()
        raise AssertionError("frame did not finish")


def run(path):
    b = Board(path)
    b.step(FULL)
    assert b.shots == [0]
    # Confirm Chrome in the middle of a Daylight frame. The whole first
    # frame must remain Daylight. The next one must be Chrome.
    b.step(Q)
    b.step(RIGHT)
    assert b.requests == [(1, 1)]
    assert b.step(OK) == 2
    assert b.step(completion=1) == 1 << 8
    b.step(FULL)
    assert b.rejected == [1] and b.shots == [0]
    daylight = b.finish()
    b.step(FULL)
    chrome = b.finish()
    assert b.shots[-1] == 1 and ImageChops.difference(daylight, chrome).getbbox()

    # Half-press cancels a pending Golden Hour preview. The late result
    # starts a restore. Shoot before it finishes and fail that restore.
    b.step(Q)
    b.step(RIGHT)
    assert b.requests[-1] == (2, 2)
    assert b.step(HALF) == 1 << 8
    assert b.step(completion=2) == 2 << 8
    assert b.requests[-1] == (3, 1)
    b.step(FULL)
    assert b.step(completion=3, success=False) == (1 << 16 | 2 << 8)
    assert b.shots[-1] == 1 and b.finish().tobytes() == chrome.tobytes()

    # Retry the restore on reopening Q, then fail a confirmation.
    b.step(Q)
    assert b.requests[-1] == (4, 1)
    b.step(completion=4)
    b.step(RIGHT)
    b.step(OK)
    assert b.step(completion=5, success=False) == (1 << 16 | 1 << 8 | 1)
    b.step(FULL)
    assert b.shots[-1] == 1 and b.finish().tobytes() == chrome.tobytes()

    # Missing completion cannot stall the shutter. Ignore a stale reply,
    # then deliver the real completion on the very same poll as S2.
    b.step(Q)
    b.step(RIGHT)
    b.step(OK)
    b.step(completion=5)
    b.step(FULL)
    assert b.shots[-1] == 1 and b.finish().tobytes() == chrome.tobytes()
    b.step(Q)
    b.step(RIGHT)
    b.step(OK)
    b.step(FULL, completion=6)
    assert b.shots[-1] == 1 and b.finish().tobytes() == chrome.tobytes()
    assert b.requests[-1] == (7, 1)
    b.step(completion=7)

    # A successful OK now changes the next frame.
    b.step(Q)
    b.step(RIGHT)
    b.step(OK)
    b.step(completion=8)
    b.step(FULL)
    golden = b.finish()
    assert b.shots[-1] == 2 and ImageChops.difference(chrome, golden).getbbox()
    b.step(Q)
    for _ in range(3):
        b.step(RIGHT)
    b.step(OK)
    b.step(completion=9)
    assert b.requests[-1] == (10, 5)
    b.step(completion=10)
    b.step(FULL)
    silver = b.finish()
    r, g, blue = silver.split()
    assert b.shots[-1] == 5 and r.tobytes() == g.tobytes() == blue.tobytes()
    assert ImageStat.Stat(r).stddev[0] > 10

    b.step(Q)
    b.step(RIGHT)
    b.step(RIGHT)
    b.step(OK)
    b.step(completion=11)
    b.step(completion=12)
    b.step(FULL)
    assert b.shots[-1] == 0 and b.finish().tobytes() == daylight.tobytes()
    assert len(b.files) == 9

    # Drop an unavailable frame and a buffer that changed ownership before
    # its last row. Neither may publish even a partial TIFF.
    b.generation = 0
    b.step(FULL)
    b.generation = 2
    b.step(FULL)
    for _ in range(SIZE[1] - 2 + b.delay):
        b.step()
    b.generation = 3
    b.step()
    assert b.rejected == [1, 2, 3] and len(b.files) == 9
    b.step(FULL)
    assert b.finish().tobytes() == daylight.tobytes() and b.files[-1] == b.files[0]
    print("PASS  No partial files on missing or replaced sensor input, byte-identical recovery")
    print("PASS  Shutter priority, busy rejection, late, failed and missing previews")

    b.delay = 40
    b.step(FULL)
    for _ in range(31):
        b.step()
    assert b.rejected[-1] == 5 and not b.pending
    b.delay = 2
    b.short = True
    b.step(FULL)
    b.step()
    b.step()
    assert b.rejected[-1] == 6 and len(b.files) == 10
    b.short = False
    # Verify every CFA phase, including the edges, under uniform illumination.
    raw = b.raw
    for color in ((0, 0, 0), (255, 255, 255), (200, 90, 30), (20, 90, 220)):
        b.raw = scene(color)
        b.step(FULL)
        for _ in range(SIZE[1] + b.delay - 1):
            b.step()
        assert len(b.files) == len(b.shots) - 3
        extrema = b.images[-1].getextrema()
        assert all(high - low <= 1 for low, high in extrema), extrema
        if color[0] != color[2]:
            assert (extrema[0][0] > extrema[2][0]) == (color[0] > color[2])
    b.raw = raw
    print("PASS  X-Trans DMA timeout, short read, stale completion and all 36 filter phases")
    names = ("daylight", "chrome", "golden", "alpine", "pastel", "silver", "amber")
    outputs = []
    for slot, name in enumerate(names):
        if slot:
            b.step(Q)
            b.step(RIGHT)
            token, target = b.requests[-1]
            assert target == slot
            b.step(completion=token)
            b.step(OK)
        b.step(FULL)
        b.finish()
        assert b.shots[-1] == slot
        outputs.append(b.files[-1])
        path.with_name(f"capture-{name}.tif").write_bytes(outputs[-1])
    assert len(set(outputs)) == len(names)
    for slot, index in ((0, 0), (1, 1), (2, 6), (5, 7)):
        assert outputs[slot] == b.files[index]
    print("PASS  Seven distinct ARM TIFFs, repeated looks byte-identical")


if __name__ == "__main__":
    run(Path(sys.argv[1]))
