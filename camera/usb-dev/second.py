"""Stop core 1 of a connected X-E2 on 4.11, pause core 0 with it, then let both go on.

second.py [HOLD_MS ...]   one trial per value, in order; stops at the first problem. Default: 10
"""
import asyncio
import struct
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
COUNTS = 3000       # tick timer counts per millisecond
TICKS = 0xFFF004C4, 0xFFF00AC4  # each core's own kernel time in ms
FIELDS = ('result stopped released park_us held_ms before0 before1 during0 during1 '
          'beats cpsr1 sp1 core1 midr1 nesting1 irq_lock cpsr0').split()
STATUS = {0: 'ok', 2: 'no free worker', 3: 'core 1 did not answer in time', 4: 'stuck'}
HEXES = ('cpsr1', 'sp1', 'core1', 'midr1', 'irq_lock', 'cpsr0')


async def ticks(camera):
    return [struct.unpack('<I', await camera.read(at, 4))[0] for at in TICKS]


async def trial(camera, code, hold, out=print):
    from run import ALIAS, CODE, REPORT
    if await camera.read(CODE | ALIAS, len(code)) != code:
        await camera.write(CODE, code)
        await camera.sync()
    await camera.write(REPORT | ALIAS, struct.pack('<3I', 0x4B5A3253, hold, COUNTS) + bytes(4 * len(FIELDS)))
    began = time.time()
    await camera.call(CODE, REPORT | ALIAS)
    took = time.time() - began
    r = dict(zip(FIELDS, struct.unpack_from(f'<{len(FIELDS)}I', await camera.read(REPORT | ALIAS, 12 + 4 * len(FIELDS)), 12)))
    r['park_us'] = r['park_us'] * 1000 // COUNTS
    first = await ticks(camera)
    for _ in range(100):        # does core 1 keep its own time again?
        after = [b - a for a, b in zip(first, await ticks(camera))]
        if after[1] >= 50:
            break
        await asyncio.sleep(0.02)
    out(f"hold {hold} ms: stop {STATUS.get(r['stopped'], r['stopped'])} in {r['park_us']} us, "
        f"release {STATUS.get(r['released'], r['released'])}, call took {took * 1000:.0f} ms")
    out(f"  core 1 time gained: {r['before1']} ms in 50 before, {r['during1']} ms in {r['held_ms']} stopped, "
        f"{after[1]} afterwards; core 0: {r['before0']}, {r['during0']}, {after[0]}")
    out('  ' + ' '.join(f'{k}={hex(v) if k in HEXES else v}' for k, v in r.items()))
    return (r['result'], r['stopped'], r['released'], r['during0'], r['during1']) == (0, 0, 0, 0, 0) and \
        r['before1'] > 0 and r['beats'] > 0 and after[1] >= 50


async def main(holds):
    sys.path[:0] = [str(HERE), str(ROOT.parent / 'mod-source')]
    from fujimod import usb
    from tools.fujicam.session import open_diagnostic
    from run import WRITE, Camera
    limits = usb.FirmwareLimits(memory_read=256, memory_write=WRITE, configuration=256, console=256)
    budget = sum(holds) / 1000
    async with asyncio.timeout(budget + 30), open_diagnostic(limits, timeout_ms=max(holds) + 10000) as c:
        product = (await c.session.device_info(usb.InfoSelector.Product)).strip()
        version = (await c.session.device_info(usb.InfoSelector.InternalVersion)).strip()
        if (product, version) != ('X-E2', '3.05'):
            raise SystemExit(f'expected an X-E2 on 4.11, found {product} {version}')
        code = (ROOT / 'build/kaizen/second.bin').read_bytes()
        for hold in holds:
            if not await trial(Camera(c.session, usb), code, hold, lambda *a: print(*a, flush=True)):
                print('FAIL')
                return 1
            await asyncio.sleep(0.5)
    print('PASS')
    return 0


if __name__ == '__main__':
    raise SystemExit(asyncio.run(main([int(x) for x in sys.argv[1:]] or [10])))
