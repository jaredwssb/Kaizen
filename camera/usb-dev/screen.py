"""Show the Kaizen test card (screen.c) on a connected X-E2 on 4.11, then restore Fuji's screen.

screen.py SPINS [pause] [slot]   SPINS sets how long it stays up; pause stops Fuji's tasks meanwhile.
"""
import asyncio
import struct
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
FIELDS = 'result frame changed cpsr unrestored frame_after'.split()


async def main(spins, pause, slot):
    sys.path[:0] = [str(HERE), str(ROOT.parent / 'mod-source')]
    from fujimod import usb
    from tools.fujicam.session import open_diagnostic
    from run import CODE, REPORT, ALIAS, WRITE, Camera
    code = (ROOT / 'build/kaizen/screen.bin').read_bytes()
    limits = usb.FirmwareLimits(memory_read=256, memory_write=WRITE, configuration=256, console=256)
    async with asyncio.timeout(90), open_diagnostic(limits, timeout_ms=30000) as c:
        product = (await c.session.device_info(usb.InfoSelector.Product)).strip()
        version = (await c.session.device_info(usb.InfoSelector.InternalVersion)).strip()
        if (product, version) != ('X-E2', '3.05'):
            raise SystemExit(f'expected an X-E2 on 4.11, found {product} {version}')
        camera = Camera(c.session, usb)
        began = time.time()
        if await camera.read(CODE | ALIAS, len(code)) != code:      # already loaded on a repeat run
            await camera.write(CODE, code)
            await camera.sync()
        print(f'loaded {len(code)} bytes in {time.time() - began:.1f}s', flush=True)
        await camera.write(REPORT | ALIAS, struct.pack('<10I', 0x4B5A5343, pause, spins, slot, 9, 0, 0, 0, 9, 0))
        print(f'start {time.time():.2f}', flush=True)
        await camera.call(CODE, REPORT | ALIAS)
        print(f'end   {time.time():.2f}', flush=True)
        out = struct.unpack('<6I', (await camera.read(REPORT | ALIAS, 40))[16:])
    print({k: hex(v) for k, v in zip(FIELDS, out)})
    return 0 if out[0] == 0 and out[4] == 0 else 1


if __name__ == '__main__':
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    slot = int(sys.argv[-1]) if len(sys.argv) > 2 and sys.argv[-1].isdigit() else 1
    raise SystemExit(asyncio.run(main(int(sys.argv[1]), int('pause' in sys.argv), slot)))
