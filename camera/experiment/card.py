# /// script
# requires-python = ">=3.10"
# dependencies = ["unicorn==2.1.4", "pyelftools==0.32", "pillow>=11"]
# ///
"""Sector-only card rehearsal. The host never supplies filenames or pixels to ARM."""
import struct
import subprocess
from io import BytesIO
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

from PIL import Image, ImageChops, ImageStat
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_PROT_READ, UC_PROT_WRITE
from unicorn.arm_const import UC_CPU_ARM_CORTEX_R5F, UC_ARM_REG_PC

from run import DEVICES, END, FRAME, RAM, ROOT, load

LCD = 0x220000
SIZE = 720, 480
BYTES = 720 * 480 * 4


class Board:
    def __init__(self, elf, card, slots):
        self.cpu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.cpu.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_R5F)
        self.pc = load(self.cpu, elf)
        self.cpu.mem_map(LCD, (BYTES + 4095) & ~4095, UC_PROT_READ | UC_PROT_WRITE)
        self.cpu.mmio_map(DEVICES, 4096, self.read, None, self.write, None)
        self.card = card
        self.capacity = card.seek(0, 2) // 512
        self.slots = slots
        self.reads = self.tick = self.writes = 0
        self.cancel = self.fail = self.reject = None

    def read(self, cpu, offset, size, user):
        assert size == 4
        if offset == 0:
            if self.frame is not False:
                cpu.emu_stop()
            self.tick += 1
            return self.tick
        if offset == 4:
            assert self.event
            key, self.event = self.event, 0
            return key
        if offset == 24:
            return self.capacity
        if offset == 36:
            return int(self.ok)
        if offset == 40:
            return int(self.reads == self.cancel)
        if offset in (44, 48):
            return self.slots[(offset - 44) // 4]
        raise ValueError(f"Unexpected port read {offset}")

    def write(self, cpu, offset, size, value, user):
        assert size == 4
        if offset == 28:
            assert RAM <= value <= END - 512
            self.dst = value
        elif offset == 32:
            assert value < self.capacity
            self.reads += 1
            self.card.seek(value * 512)
            data = self.card.read(512)
            self.ok = len(data) == 512 and self.reads != self.fail
            if self.ok:
                cpu.mem_write(self.dst, data)
        elif offset in (44, 48):
            self.writes += 1
            if not self.reject:
                self.slots[(offset - 44) // 4] = value
        elif offset in (8, 20):
            if offset == 8:
                assert RAM <= value <= END - FRAME
                self.frame = None
            else:
                assert value == LCD
                self.frame = Image.frombytes("RGBA", SIZE, bytes(cpu.mem_read(value, BYTES)))
        else:
            raise ValueError(f"Unexpected port write {offset}")

    def press(self, event):
        self.event = event
        self.frame = False
        self.cpu.emu_start(self.pc, 0, timeout=90_000_000)
        self.pc = self.cpu.reg_read(UC_ARM_REG_PC)
        assert self.frame is not False and not self.event, f"Guest stalled at {self.pc:#x}"
        return self.frame


def compare(frame, source, detail=False):
    with Image.open(source) as image:
        image = image.convert("RGB")
        if detail:
            x, y = (image.width - 720) // 2, (image.height - 480) // 2
            expected = image.crop((x, y, x + 720, y + 480))
        else:
            expected = Image.new("RGB", frame.size)
            wide, high = frame.size
            size = min(wide, image.width * high // image.height), min(high, image.height * wide // image.width)
            expected.paste(image.resize(size, Image.Resampling.BOX), ((wide - size[0]) // 2, (high - size[1]) // 2))
        diff = ImageChops.difference(frame.convert("RGB"), expected)
        error = max(ImageStat.Stat(diff).mean)
        print(f"  {source.name} {frame.size} maximum channel mean error {error:.2f}", flush=True)
        assert error < 12


def capture(elf, image, jpeg):
    with image.open("rb") as card:
        board = Board(elf, card, [0, 0])
        for key, name in [(11, "photo"), (1, "detail")]:
            frame = board.press(key)
            frame.save(elf.with_name("card-" + name + ".png"))
            compare(frame, jpeg, name == "detail")
        assert board.press(7) is None
        board.press(11)
        before = board.reads
        grid = board.press(9)
        print(f"  grid reads: {board.reads - before} sectors")
        grid.save(elf.with_name("card-grid.png"))
        compare(grid.crop((24, 24, 186, 132)), jpeg)
        print(f"PASS  ARM capture card, {board.reads} sector reads")


def preferences(elf, card):
    slots = [0, 0]
    board = Board(elf, card, slots)
    initial = board.press(1).tobytes()
    board.press(44)
    board.press(3)
    board.press(43)
    assert board.press(1) is None and board.writes == 1
    board = Board(elf, card, slots)
    saved = board.press(1).tobytes()
    assert saved != initial
    board.press(44)
    assert board.press(9) is None and board.writes == 0
    assert board.press(1).tobytes() == saved
    board.press(44)
    assert board.press(7) is None and board.writes == 0
    board.press(1)
    board.press(44)
    board.reject = True
    assert board.press(1) is not None
    board = Board(elf, card, slots)
    assert board.press(1).tobytes() == saved
    board.press(44)
    assert board.press(1) is None
    board = Board(elf, card, slots)
    assert board.press(1).tobytes() != saved
    slots[0] ^= 1
    assert Board(elf, card, slots).press(1).tobytes() == saved
    slots[1] ^= 1
    assert Board(elf, card, slots).press(1).tobytes() == initial
    print("PASS  Setup restart, cancel, shutter, rejected write and damaged records")


def tagged(jpeg, broken):
    # Build a minimal little-endian IFD0 / IFD1 / Exif and a thumbnail with bars.
    with Image.open(jpeg) as photo:
        size = photo.size
        small = Image.new("RGB", (160, 120))
        inner = min(160, size[0] * 120 // size[1]), min(120, size[1] * 160 // size[0])
        small.paste(photo.resize(inner), ((160 - inner[0]) // 2, (120 - inner[1]) // 2))
    encoded = BytesIO()
    small.save(encoded, "JPEG", quality=92)
    payload = encoded.getvalue()
    tiff = bytearray(128)
    struct.pack_into("<2sHIH", tiff, 0, b"II", 42, 8, 1)
    struct.pack_into("<H", tiff, 8, 2)
    struct.pack_into("<HHII", tiff, 10, 0x110, 2, 5, 120)
    struct.pack_into("<HHIII", tiff, 22, 0x8769, 4, 1, 72, 40)
    for at, tags in ((40, ((0x201, 128), (0x202, len(payload)))), (72, ((0xa002, size[0]), (0xa003, size[1])))):
        struct.pack_into("<H", tiff, at, len(tags))
        for i, (tag, value) in enumerate(tags):
            struct.pack_into("<HHII", tiff, at + 2 + 12 * i, tag, 4, 1, value)
    tiff[120:125] = b"X-E2\0"
    if broken:
        payload = bytes(len(payload))
    data = (b"Exif\0\0" + tiff + payload).ljust(8192, b"\0")
    return b"\xff\xd8\xff\xe1" + struct.pack(">H", len(data) + 2) + data + jpeg.read_bytes()[2:]


def thumbnail_test(elf, card, tool, source):
    counts = []
    square = source.with_name("square.jpg")
    with Image.open(source) as photo:
        photo.crop((0, 0, photo.height, photo.height)).save(square, quality=95)
    for source, broken in ((source, False), (source, True), (square, False), (square, True)):
        tagged_file = source.with_name("tagged.jpg")
        tagged_file.write_bytes(tagged(source, broken))
        tool("mcopy", "-o", str(tagged_file), "::DCIM/101_FUJI/DSCF0013.JPG")
        with card.open("rb") as medium:
            board = Board(elf, medium, [0, 0])
            board.press(11)
            before = board.reads
            grid = board.press(9)
            counts.append(board.reads - before)
            compare(grid.crop((24, 24, 186, 132)), source)
    assert counts[0] < counts[1] and counts[2] < counts[3], counts
    print("PASS  Embedded thumbnail and damaged thumbnail fallback")


def fixture(elf, directory):
    # mtools works only on the temporary regular file created here.
    path = directory / "fixture.img"

    def tool(name, *args):
        subprocess.run([name, "-i", str(path), *args], check=True)

    tool("mformat", "-C", "-T", "131072", "-F", "::")
    tool("mmd", "::DCIM", "::DCIM/100_FUJI", "::DCIM/101_FUJI")
    with path.open("rb") as card:
        preferences(elf, card)
        empty = Board(elf, card, [0, 0]).press(11)
        assert empty.getpixel((0, 0)) == (0, 0, 0, 255)
    album = ROOT / "apps/web/public/features/playback/img"
    files = []
    # Every sampling the decoder knows, with and without restart marks.
    kinds = [{}, {"subsampling": 0}, {"subsampling": 1, "restart_marker_blocks": 4}, {"gray": True},
             {"restart_marker_rows": 1}, {"subsampling": 0, "restart_marker_blocks": 7, "optimize": True}]
    for i, src in enumerate(sorted(album.glob("*.webp"))[:13]):
        jpeg = directory / f"DSCF{i+1:04d}.JPG"
        with Image.open(src) as pic:
            kind = dict(kinds[i % len(kinds)])
            pic = pic.convert("L" if kind.pop("gray", False) else "RGB")
            pic.resize((1500, 1000) if i % 5 == 4 else (720, 480)).save(jpeg, quality=83, **kind)
        files.append(jpeg)
    assert len(files) == 13
    # Deliberately copy out of order and include files the scanner must skip.
    for i in [12, 1, 3, 0, 7, 6, 8, 9, 5, 4, 10, 11, 2]:
        tool("mcopy", str(files[i]), f"::DCIM/{101 if i == 12 else 100}_FUJI/")
    tool("mcopy", str(files[0]), "::DCIM/101_FUJI/DSCF9999.TXT")
    tool("mcopy", str(files[0]), "::DSCF9999.JPG")
    with path.open("rb") as card:
        board = Board(elf, card, [0, 0])
        compare(board.press(11), files[-1])
        grid = board.press(9)
        grid.save(elf.with_name("card-fixture.png"))
        for i in range(12):
            x, y = 24 + i % 4 * 170, 24 + i // 4 * 122
            compare(grid.crop((x, y, x + 162, y + 108)), files[12-i])
        before = board.reads
        row = board.press(3)
        assert row.getpixel((24, 135)) == (0, 0, 0, 255)
        assert row.getpixel((24, 257)) == (255,) * 4
        board.press(3)
        assert board.reads == before
        last = board.press(3)
        compare(last.crop((24, 24, 186, 132)), files[0])
        assert last.getpixel((200, 30)) == (0, 0, 0, 255)
        assert board.press(8) is None
        board.cancel = board.reads + 20
        assert board.press(11) is None and board.reads == board.cancel
        board.cancel = None
        board.fail = board.reads + 1
        failed = board.press(11)
        assert failed.tobytes() != empty.tobytes()
        board.press(7)
        board.fail = board.reads + 20
        missing = board.press(11)
        assert missing.getpixel((0, 0)) == (36, 36, 36, 255)
        board.press(7)
        compare(board.press(11), files[-1])
        print("PASS  FAT32 scan, JPEG playback, grid cache, shutter cancellation and I/O recovery")
    thumbnail_test(elf, path, tool, files[-1])
    # A synthetic RAF container exercises bounded preview reads, including a
    # JPEG starting beyond sector zero and a truncated span with valid trailing data.
    preview = files[0].read_bytes()
    for length in (len(preview), 17, 0xffffffff):
        header = bytearray(652)
        header[:16] = b"FUJIFILMCCD-RAW "
        struct.pack_into(">II", header, 84, len(header), length)
        raf = directory / "DSCF0014.RAF"
        raf.write_bytes(header + preview)
        tool("mcopy", "-o", str(raf), "::DCIM/101_FUJI/")
        with path.open("rb") as card:
            result = Board(elf, card, [0, 0]).press(11)
            if length == len(preview):
                compare(result, files[0])
            else:
                assert result.getpixel((0, 0)) == (36, 36, 36, 255)
    print("PASS  RAF preview and rejected invalid lengths")


if __name__ == "__main__":
    if len(sys.argv) == 4:
        capture(*map(Path, sys.argv[1:]))
    elif len(sys.argv) == 2:
        with TemporaryDirectory() as temp:
            fixture(Path(sys.argv[1]), Path(temp))
    else:
        raise SystemExit("card.py ELF [CARD_IMAGE EXPECTED_JPEG]")
