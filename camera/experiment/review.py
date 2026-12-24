# /// script
# requires-python = ">=3.10"
# dependencies = ["unicorn==2.1.4", "pyelftools==0.32", "pillow>=11"]
# ///
"""Feed local pictures to Kaizen's ARM guest. No USB, firmware, or card access."""
import struct
import sys
from pathlib import Path

from PIL import Image, ImageOps
from unicorn import UC_ARCH_ARM, UC_MODE_ARM, UC_PROT_READ, UC_PROT_WRITE, Uc
from unicorn.arm_const import UC_CPU_ARM_CORTEX_R5F, UC_ARM_REG_PC

from run import DEVICES, END, FRAME, RAM, ROOT, load

LCD = 0x220000
SIZE = (720, 480)
BYTES = 720 * 480 * 4


def run(path: Path, captures: list[Path]) -> None:
    album = ROOT / "apps/web/public/features/playback/img"
    files = captures + sorted(album.glob("*.webp"))
    if len(files) < 13:
        raise ValueError("Use an album with at least 13 pictures")
    # Exercise the edge of a page with exactly one photo on the second.
    files = files[:13]
    cpu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    cpu.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_R5F)
    pc = load(cpu, path)
    cpu.mem_map(LCD, (BYTES + 4095) & ~4095, UC_PROT_READ | UC_PROT_WRITE)
    pictures = []
    for file in files:
        with Image.open(file) as image:
            pictures.append(ImageOps.exif_transpose(image).convert("RGBA"))
    steps = [
        (11, "photo"), (1, "detail"), (9, "photo"), (9, "grid"),
        (3, "row2"), (3, "row3"), (3, "last"), (1, "last_photo"),
        (7, "shoot"), (1, "setup"), (44, "trial"), (3, "brightness"),
        (44, "brighter"), (7, "shoot"), (1, "setup"), (9, "shoot"),
        (11, "empty"), (8, "shoot"),
    ]
    frames = {}
    tick = 0
    issued = False

    def read(_cpu, offset, size, _user):
        nonlocal issued
        assert size == 4
        if offset == 0:
            return tick
        if offset == 4:
            assert not issued
            issued = True
            return steps[len(results)][0]
        if offset == 12:
            return 0 if steps[len(results)][1] == "empty" else len(files)
        raise ValueError(offset)

    results = []

    def write(cpu, offset, size, value, _user):
        nonlocal issued
        assert size == 4 and issued
        name = steps[len(results)][1]
        if offset == 16:
            frame = Image.new("RGBA", SIZE, "black")
            for i in range(13):
                assert RAM <= value <= END - 12
                index, x, y, w, h, detail = struct.unpack("<6H", cpu.mem_read(value, 12))
                if not w:
                    break
                assert i < 12 and x + w <= 720 and y + h <= 480
                photo = pictures[index]
                tile = photo.crop(center(photo)) if detail else ImageOps.fit(photo, (w, h))
                frame.paste(tile, (x, y))
                value += 12
            cpu.mem_write(LCD, frame.tobytes())
            return
        if name == "shoot":
            assert offset == 8 and RAM <= value <= END - FRAME
            data = bytes(cpu.mem_read(value, FRAME))
        else:
            assert offset == 20 and value == LCD
            data = bytes(cpu.mem_read(value, BYTES))
            Image.frombytes("RGBA", SIZE, data).save(path.with_name(name + ".png"))
        if name in frames:
            assert data == frames[name], name
        frames[name] = data
        results.append(name)
        issued = False
        if len(results) == len(steps):
            cpu.emu_stop()

    cpu.mmio_map(DEVICES, 4096, read, None, write, None)
    for tick in range(1500):
        cpu.emu_start(pc, 0, count=20000)
        if len(results) == len(steps):
            break
        pc = cpu.reg_read(UC_ARM_REG_PC)
    assert len(results) == len(steps)
    assert frames["photo"] == ImageOps.fit(pictures[0], SIZE).tobytes()
    assert frames["detail"] == pictures[0].crop(center(pictures[0])).tobytes()
    assert frames["last_photo"] == ImageOps.fit(pictures[12], SIZE).tobytes()
    for name, row in [("grid", 0), ("row2", 1), ("row3", 2), ("last", 0)]:
        grid = Image.frombytes("RGBA", SIZE, frames[name])
        assert grid.getpixel((24, 135 + row * 122)) == (255,) * 4
        for slot in range(12):
            x, y = 24 + slot % 4 * 170, 24 + slot // 4 * 122
            index = slot + (12 if name == "last" else 0)
            expected = ImageOps.fit(pictures[index], (162, 108)) if index < 13 else Image.new("RGBA", (162, 108), "black")
            assert grid.crop((x, y, x + 162, y + 108)).tobytes() == expected.tobytes()
    assert len({frames[k] for k in ("setup", "trial", "brightness", "brighter", "empty")}) == 5
    print(f"PASS  ARM Review and Setup: {len(results)} frames, 13 photos, empty album, shutter exit")


def center(image):
    x, y = (image.width - 720) // 2, (image.height - 480) // 2
    return x, y, x + 720, y + 480


if __name__ == "__main__":
    run(Path(sys.argv[1]), [Path(name) for name in sys.argv[2:]])
