"""Check, install or remove automatic SD boot in the internal flash of an X-E2 on 4.11.

startblock.py check|install|remove   needs the user's yes for install and remove: they rewrite flash block 2.

The camera program checks blocks 2 and 3 before it erases anything, and reads the result back.
"""
import struct
import sys
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BUILD = ROOT / 'build/kaizen'
MAGIC, WRITE, CODE, ROOM = 0x4B5A5342, 0x57524954, 0x100, 0x1000
RESULTS = ('ok', 'bad request', 'no memory', 'flash driver did not start', 'unexpected flash shape',
           'bad block near the start-up code', 'flash read failed', 'block 3 is not the expected one',
           'block 2 is neither version', 'new contents mismatch', 'WRITE FAILED')
FIELDS = 'result found found3 erased tries erase_status write_status bad readback driver_started'.split()
ROUTINES = (0xBF9994, 0xBF99B4, 0x9C7310, 0x9C7404, 0x9C7504, 0x9C7330, 0x9C7374, 0x9C73BC, 0x9BDE20,
            0x9C754C, 0x9C7228, 0x9BD148, 0x9C7E58, 0x9C72E4, 0x9C72FC, 0x4263C)


def versions():
    read = lambda name: (BUILD / 'autostart/probe' / f'stage1-block-{name}.bin').read_bytes()
    stock, patched, block3 = read('2.stock'), read('2.patched'), read('3.stock')
    for block in (stock, patched):          # nothing outside the two known places may differ
        rebuilt = bytearray(stock)
        rebuilt[0x20:0x24], rebuilt[CODE:CODE + ROOM] = block[0x20:0x24], block[CODE:CODE + ROOM]
        if bytes(rebuilt) != block:
            raise SystemExit('the two versions differ in an unexpected place')
    return stock, patched, block3


def job(action, write):
    stock, patched, block3 = versions()
    before, after = (patched, stock) if action == 'remove' else (stock, patched)
    code = after[CODE:CODE + ROOM].rstrip(b'\xff')
    return struct.pack('<17I', MAGIC, WRITE if write else 0, zlib.crc32(before), zlib.crc32(after),
                       zlib.crc32(block3), struct.unpack_from('<I', after, 0x20)[0], len(code),
                       *([0] * 10)) + code


async def run(camera, program, action, image):
    """Check first; write only if the check finds exactly the version being replaced."""
    for at in ROUTINES:                     # every Fuji routine the program calls must be stock
        if await camera.read(at, 32) != image[at:at + 32]:
            raise SystemExit(f'routine at {at:#x} is not stock')
    before, after = struct.unpack_from('<2I', job(action, False), 8)

    async def once(write):
        out = await camera.run(program, job(action, write))
        r = dict(zip(FIELDS, struct.unpack_from('<10I', out, 28)))
        name = RESULTS[r['result']] if r['result'] < len(RESULTS) else 'unknown'
        print('WRITE' if write else 'CHECK', name, {k: hex(v) for k, v in r.items()}, flush=True)
        return r

    r = await once(False)
    if r['result'] != 0:
        return False
    holds = {before: 'the version to replace', after: 'the wanted version'}.get(r['found'])
    print('block 2 holds', holds, flush=True)
    if action == 'check' or r['found'] == after:
        return True
    if r['found'] != before or r['erased']:
        return False
    r = await once(True)
    if r['result'] != 0 or r['readback'] != after:
        return False
    r = await once(False)                   # a separate, fresh read
    return r['result'] == 0 and r['found'] == after


async def main(action):
    import asyncio
    sys.path[:0] = [str(HERE), str(ROOT.parent / 'mod-source')]
    from fujimod import usb
    from tools.fujicam.session import open_diagnostic
    from run import WRITE as STEP, Camera
    limits = usb.FirmwareLimits(memory_read=256, memory_write=STEP, configuration=256, console=256)
    async with asyncio.timeout(100), open_diagnostic(limits, timeout_ms=15000) as c:
        product = (await c.session.device_info(usb.InfoSelector.Product)).strip()
        version = (await c.session.device_info(usb.InfoSelector.InternalVersion)).strip()
        if (product, version) != ('X-E2', '3.05'):
            raise SystemExit(f'expected an X-E2 on 4.11, found {product} {version}')
        ok = await run(Camera(c.session, usb), (BUILD / 'startblock.bin').read_bytes(), action,
                       (BUILD / 'usb-card/ffboot.bin').read_bytes())
    print('PASS' if ok else 'FAIL')
    return 0 if ok else 1


if __name__ == '__main__':
    import asyncio
    if len(sys.argv) != 2 or sys.argv[1] not in ('check', 'install', 'remove'):
        raise SystemExit(__doc__)
    raise SystemExit(asyncio.run(main(sys.argv[1])))
