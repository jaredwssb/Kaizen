#!/usr/bin/env python3
"""Compile one ARM source to raw code.

python3 camera/usb-dev/build.py SOURCE OUTPUT          position independent, code only
python3 camera/usb-dev/build.py --linked[=ADDRESS] SOURCE OUTPUT
python3 camera/usb-dev/build.py --linked=ADDRESS -DNAME=VALUE SOURCE OUTPUT
    may use constant tables; runs at ADDRESS only, by default 0x391000. Zeroed data needs an ADDRESS and the
    program must clear __bss_start to __bss_end itself. Needs ld.lld."""
import os
import shutil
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


SCRIPT = '''SECTIONS {{ . = {at:#x};
.text : {{ *(.text.entry) *(.text*) *(.rodata*) *(.data*) }}
.bss : ALIGN(4) {{ __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end = .; }} {check}
/DISCARD/ : {{ *(.ARM.*) *(.comment*) }} }}'''
NO_BSS = 'ASSERT(SIZEOF(.bss) == 0, "zero-initialized data is not loaded")'


def link_arm(source: Path, at: int | None = None, defines: tuple[str, ...] = ()) -> bytes:
    mise = Path(os.environ.get('MISE_DATA_DIR', Path.home() / '.local/share/mise'))
    lld = shutil.which('ld.lld') or mise / 'installs/conda-lld/latest/bin/ld.lld'
    with tempfile.TemporaryDirectory() as d:
        obj, script, out = Path(d) / 'a.o', Path(d) / 'a.ld', Path(d) / 'a.bin'
        check = '' if at else NO_BSS
        if at == 0x398000:  # Reserve at least 16 KiB below STACK_TOP for core 0.
            check = 'ASSERT(__bss_end <= 0x3f4000, "Kaizen data overlaps the main stack")'
        script.write_text(SCRIPT.format(at=at or 0x391000, check=check))
        subprocess.run(['clang', '--target=armv7r-none-eabi', '-mcpu=cortex-r4', '-marm', '-mfloat-abi=soft', '-Os', '-fno-strict-aliasing',
                        '-std=c11', '-ffreestanding', '-fno-builtin', '-Wall', '-Werror', *defines, '-c', source, '-o', obj],
                       check=True)
        subprocess.run([lld, '--nmagic', '-e', 'kaizen_main', '-T', script, '--oformat', 'binary', '-o', out, obj],
                       check=True)
        return out.read_bytes()


if __name__ == '__main__':
    if sys.argv[1].startswith('--linked'):
        at = sys.argv[1].partition('=')[2]
        *defines, source, output = sys.argv[2:]
        assert all(one.startswith('-D') for one in defines), __doc__
        Path(output).write_bytes(link_arm(Path(source), int(at, 0) if at else None, tuple(defines)))
        raise SystemExit
    Path(sys.argv[2]).write_bytes(compile_arm(Path(sys.argv[1])))
