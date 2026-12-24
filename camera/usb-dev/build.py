#!/usr/bin/env python3
"""Compile one position-independent ARM source to raw code.

python3 camera/usb-dev/build.py camera/usb-dev/boot.S OUTPUT"""
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def text(elf: bytes) -> bytes:
    """The one executable section; relocations would mean it is not position independent."""
    off, = struct.unpack_from('<I', elf, 32)
    size, count, names = struct.unpack_from('<HHH', elf, 46)
    rows = [struct.unpack_from('<10I', elf, off + i * size) for i in range(count)]
    strings = rows[names][4]
    found = {elf[strings + r[0]:elf.index(b'\0', strings + r[0])].decode(): r for r in rows}
    if '.rel.text' in found or '.rela.text' in found:
        raise SystemExit('unresolved relocations')
    return elf[found['.text'][4]:found['.text'][4] + found['.text'][5]]


def compile_arm(source: Path) -> bytes:
    with tempfile.TemporaryDirectory() as d:
        obj = Path(d) / 'boot.o'
        subprocess.run(['clang', '-target', 'armv7a-none-eabi', '-marm', '-mfloat-abi=soft', '-Os',
                        '-ffreestanding', '-fropi', '-Wall', '-Werror', '-c', source, '-o', obj], check=True)
        return text(obj.read_bytes())


if __name__ == '__main__':
    Path(sys.argv[2]).write_bytes(compile_arm(Path(sys.argv[1])))
