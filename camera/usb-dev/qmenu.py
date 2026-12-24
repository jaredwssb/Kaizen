"""Use the Kaizen Q menu on a connected X-E2 on 4.11 with its own dial and buttons.

qmenu.py [IDLE_SECONDS [TOTAL_SECONDS]]   Fuji's software is paused on both cores until it ends; then its screen returns.
Q opens and closes, the dial selects, pressing the dial confirms. The shutter or Fn2 (trash) button ends it.
"""
import asyncio
import struct
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
COUNTS = 3000       # tick timer counts per millisecond: it reloads 30000 every 10 ms
FIELDS = 'result end elapsed_ms steps presses selected committed open_ms worst_step_us unrestored events second core1_ms'.split()
HEAD, LOG = 4, 240  # words before the fields, and log words after them
ENDS = {1: 'no input', 2: 'time limit', 3: 'shutter button', 4: 'Fn2 button'}


def clean(r):
    """It ran, core 1 stayed stopped and was let go, and Fuji's pixels are back."""
    return r['result'] == r['second'] == r['core1_ms'] == r['unrestored'] == 0


async def session(camera, code, idle, total, out=print):
    from run import ALIAS, CODE, REPORT
    if await camera.read(CODE | ALIAS, len(code)) != code:
        await camera.write(CODE, code)
        await camera.sync()
    head = struct.pack('<4I', 0x4B5A514D, int(idle * 1000), int(total * 1000), COUNTS)
    await camera.write(REPORT | ALIAS, head + bytes(4 * (len(FIELDS) + LOG)))
    began = time.time()
    await camera.call(CODE, REPORT | ALIAS)
    took = time.time() - began
    count = HEAD + len(FIELDS) + LOG
    data = struct.unpack(f'<{count}I', await camera.read(REPORT | ALIAS, 4 * count))[HEAD:]
    r = dict(zip(FIELDS, data))
    r['worst_step_us'] = r['worst_step_us'] * 1000 // COUNTS
    out(f"ended: {ENDS.get(r['end'], r['end'])} after {r['elapsed_ms']} ms by its clock, {took * 1000:.0f} ms by ours")
    out(r)
    log = [(v >> 8, v >> 4 & 15, v & 15) for v in data[len(FIELDS):][:min(LOG, r['events'])]]
    names = {1: 'Q', 2: 'dial press', 4: 'shutter half', 8: 'shutter full'}
    for ms, kind, value in log:
        if kind == 1:
            out(f'  {ms:6} ms  dial {"right" if value else "left"}')
        elif kind == 2:
            out(f'  {ms:6} ms  buttons down: ' + (', '.join(n for b, n in names.items() if value & b) or 'none of the four'))
    out('  dial wires: ' + ' '.join(f'{v}@{ms}' for ms, kind, v in log if kind == 0))
    return r


async def main(idle, total):
    sys.path[:0] = [str(HERE), str(ROOT.parent / 'mod-source')]
    from fujimod import usb
    from tools.fujicam.session import open_diagnostic
    from run import WRITE, Camera
    limits = usb.FirmwareLimits(memory_read=256, memory_write=WRITE, configuration=256, console=256)
    async with asyncio.timeout(total + 30), open_diagnostic(limits, timeout_ms=int(total * 1000) + 15000) as c:
        product = (await c.session.device_info(usb.InfoSelector.Product)).strip()
        version = (await c.session.device_info(usb.InfoSelector.InternalVersion)).strip()
        if (product, version) != ('X-E2', '3.05'):
            raise SystemExit(f'expected an X-E2 on 4.11, found {product} {version}')
        r = await session(Camera(c.session, usb), (ROOT / 'build/kaizen/qmenu.bin').read_bytes(), idle, total,
                          lambda *a: print(*a, flush=True))
    return 0 if clean(r) else 1


if __name__ == '__main__':
    times = [float(x) for x in sys.argv[1:3]]
    idle = times[0] if times else 10
    raise SystemExit(asyncio.run(main(idle, times[1] if len(times) > 1 else max(60, idle))))
