# /// script
# requires-python = ">=3.9"
# dependencies = ["unicorn==2.1.4", "pyelftools==0.32"]
# ///
"""Run Kaizen's ELF in an isolated CPU model. No camera or firmware is opened."""

from __future__ import annotations

import json
import struct
import subprocess
import sys
import zlib
from pathlib import Path

from elftools.elf.elffile import ELFFile
from unicorn import (
    UC_ARCH_ARM,
    UC_MODE_ARM,
    UC_PROT_EXEC,
    UC_PROT_READ,
    UC_PROT_WRITE,
    Uc,
)
from unicorn.arm_const import UC_ARM_REG_PC, UC_CPU_ARM_CORTEX_R5F

ROOT = Path(__file__).resolve().parents[2]
IMAGE, RAM, END = 0x100000, 0x110000, 0x210000
DEVICES = 0x30000000  # Experimental board only.
WIDTH, HEIGHT = 720, 160
FRAME = WIDTH * HEIGHT * 4
POISON = b"\xa5"

# External scanner events and the expected state: open, row, selected, confirmed.
STEPS = [
    (49, (1, 0, 0, 0)),  # Q
    (44, (1, 0, 1, 0)),  # clockwise
    (3, (1, 1, 0, 0)),  # down, to ISO
    (2, (1, 0, 1, 0)),  # and back up
    (1, (0, 0, 1, 1)),  # OK
    (49, (1, 0, 1, 1)),  # reopen
    (43, (1, 0, 0, 1)),  # reverse
    (9, (0, 0, 1, 1)),  # BACK
]


def check_mapping() -> None:
    soc = json.loads((ROOT / "catalog/soc/exr2/soc.json").read_text())
    body = json.loads((ROOT / "catalog/bodies/xe2/body.json").read_text())
    if not any(
        m["core"] == "core0"
        and m["address"] == m["physical"] <= IMAGE
        and m["size"]["kind"] == "body_dram_after"
        and m["address"] + body["dram_bytes"] - m["size"]["bytes"] >= END
        and m["permissions"] == 7
        for m in soc["mappings"]
    ):
        raise ValueError(
            "Experiment no longer fits the EXR II core 0 direct DRAM mapping"
        )


def load(cpu: Uc, path: Path) -> int:
    check_mapping()
    cpu.mem_map(IMAGE, RAM - IMAGE, UC_PROT_READ | UC_PROT_EXEC)
    cpu.mem_map(RAM, END - RAM, UC_PROT_READ | UC_PROT_WRITE)
    # Force the guest to initialize both .data and .bss. Load only the bytes
    # present in the image at their load addresses, never their RAM destinations.
    cpu.mem_write(RAM, POISON * (END - RAM))
    with path.open("rb") as stream:
        elf = ELFFile(stream)
        entry = elf["e_entry"]
        if elf["e_machine"] != "EM_ARM" or not IMAGE <= entry < RAM:
            raise ValueError("Expected a linked ARM program inside the image")
        for segment in elf.iter_segments(type="PT_LOAD"):
            if segment["p_filesz"]:
                start = segment["p_paddr"]
                if not IMAGE <= start < start + segment["p_filesz"] <= RAM:
                    raise ValueError("Segment outside image")
                cpu.mem_write(start, segment.data())
    return entry


def save_frame(path: Path, frame: bytes) -> None:
    """Save raw guest RGBA with PNG filter 0, without an imaging dependency."""

    def chunk(tag: bytes, data: bytes) -> bytes:
        return (
            struct.pack(">I", len(data))
            + tag
            + data
            + struct.pack(">I", zlib.crc32(tag + data))
        )

    stride = WIDTH * 4
    lines = b"".join(b"\0" + frame[i : i + stride] for i in range(0, FRAME, stride))
    header = struct.pack(">IIBBBBB", WIDTH, HEIGHT, 8, 6, 0, 0, 0)
    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", header)
        + chunk(b"IDAT", zlib.compress(lines))
        + chunk(b"IEND", b"")
    )


def run(path: Path, reference: Path) -> None:
    cpu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    cpu.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_R5F)
    pc = load(cpu, path)
    # Start with one empty poll to test the timer independently of drawing.
    events = iter([0] + [event for event, _ in STEPS])
    reads: list[int] = []
    frames: list[bytes] = []

    def read(_cpu: Uc, offset: int, size: int, _user: object) -> int:
        if size == 4 and offset == 0:
            return tick
        if size == 4 and offset == 4:
            reads.append(tick)
            return next(events, 0)
        raise ValueError(f"Unexpected device read at {offset}")

    def write(cpu: Uc, offset: int, size: int, value: int, _user: object) -> None:
        if size != 4 or offset != 8 or not RAM <= value <= END - FRAME:
            raise ValueError("Invalid display submission")
        frames.append(bytes(cpu.mem_read(value, FRAME)))
        if len(frames) == len(STEPS):
            cpu.emu_stop()

    cpu.mmio_map(DEVICES, 4096, read, None, write, None)
    # The timer advances one tick per bounded CPU slice. No instruction or
    # program state is recognized to drive an input or complete a frame.
    tick = 0
    while tick < 512:
        cpu.emu_start(pc, 0, count=20000)
        if len(frames) == len(STEPS):
            break
        pc = cpu.reg_read(UC_ARM_REG_PC)
        tick += 1
    else:
        raise RuntimeError(f"Instruction limit reached after {len(frames)} frames")

    if (
        len(reads) != len(STEPS) + 1
        or reads[1] - reads[0] != 2
        or any(reads[i] - reads[i - 1] < 2 for i in range(1, len(reads)))
    ):
        raise RuntimeError(f"Unexpected input timing: {reads}")
    for index, (event, slots) in enumerate(STEPS):
        frame = frames[index]
        expected = subprocess.check_output([reference, *map(str, slots)])
        if len(expected) != FRAME or frame != expected:
            raise RuntimeError(
                f"Frame {index} differs from native redraw after event {event}"
            )
    stack = bytes(cpu.mem_read(END - 16384, 16384))
    used = len(stack.lstrip(POISON))
    if not 0 < used < len(stack):
        raise RuntimeError("No distinct stack watermark")
    output = path.with_name("dial.png")
    save_frame(output, frames[1])
    print(f"PASS  Cortex-R5F: {len(frames)} matching frames, poll ticks {reads}")
    print(f"      Guest dial frame: {output}")
    print(f"      Observed stack watermark: {used} bytes (synthetic board)")


if __name__ == "__main__":
    run(Path(sys.argv[1]), Path(sys.argv[2]))
