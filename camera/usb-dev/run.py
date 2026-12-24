"""Run one program in X-E2 4.11 camera RAM over USB, then restore everything it borrowed.

The camera needs debug USB: a start with boot.S's FM_EXR2.BIN, or its stored debug setting. The program is called
once as `unsigned char kaizen_main(uint32_t *report)` on the USB command task,
so it must return promptly. Nothing here writes to internal flash.
"""
import struct

ALIAS = 0x40000000               # uncached view of RAM
CODE, REPORT = 0x391000, 0x393000  # RAM stock leaves unused
CODE_MAX, REPORT_MAX = 0x2000, 0x1000
TABLE = 0x41657F3C               # query callback table pointer; slot at +12
STOCK = 0x1106A00                # stock query callback
OUTPUTS = 0x17F77B8              # the callback's two output words
CLEAN, INVALIDATE, DSB, ISB = 0x4263C, 0x42720, 0x43B34, 0x42624
WRITE = 256                      # largest write the stock command accepts (checked on an X-E2)
VOID_STATUS = (1, 0xFFFF)        # reply when a void routine leaves r0 nonzero


def words(*values):
    return struct.pack(f'<{len(values)}I', *values)


class Camera:
    def __init__(self, session, usb):
        self.s, self.usb = session, usb

    async def read(self, at, size):
        out = b''
        while len(out) < size:
            out += bytes(await self.s.read_memory(at + len(out), min(256, size - len(out))))
        return out

    async def write(self, at, data):
        for i in range(0, len(data), WRITE):
            await self.s.write_memory(at + i, data[i:i + WRITE])
        if await self.read(at, len(data)) != data:
            raise RuntimeError(f'write at {at:#x} did not read back')

    async def slot(self):
        table, = struct.unpack('<I', await self.read(TABLE, 4))
        at = (table & ~ALIAS) + 12
        if await self.read(at, 4) != words(STOCK):
            raise RuntimeError('query callback is not stock')
        return at

    async def call(self, entry, argument, output=(0, 0), void=False):
        """Point the query callback at `entry`, trigger it once, and put it back."""
        slot = await self.slot()
        saved = await self.read(OUTPUTS, 8)
        await self.write(OUTPUTS, words(*output))
        await self.write(slot, words(entry))
        reply = await self.s.diagnostic_query(self.usb.DiagnosticTag.research(argument))
        # A lost reply raises above: completion is unknown, so nothing more is written.
        await self.write(slot, words(STOCK))
        await self.write(OUTPUTS, saved)
        status = (reply.primary, reply.secondary)
        if status != (0, 0) and not (void and status == VOID_STATUS):
            raise RuntimeError(f'call to {entry:#x} returned {status}')

    async def sync(self):
        barrier = (OUTPUTS + 4, 0)
        await self.call(CLEAN, 0, void=True)
        await self.call(DSB, OUTPUTS, barrier, void=True)
        await self.call(INVALIDATE, 0)
        await self.call(DSB, OUTPUTS, barrier, void=True)
        await self.call(ISB, 0)

    async def run(self, code, report):
        if len(code) > CODE_MAX or len(report) > REPORT_MAX:
            raise ValueError('program or report is too large')
        old_code = await self.read(CODE, len(code))
        old_report = await self.read(REPORT | ALIAS, len(report))
        await self.write(CODE, code)
        await self.write(REPORT | ALIAS, report)
        await self.sync()
        if await self.read(CODE | ALIAS, len(code)) != code:
            raise RuntimeError('uploaded code did not reach RAM')
        await self.call(CODE, REPORT | ALIAS)
        result = await self.read(REPORT | ALIAS, len(report))
        await self.write(REPORT | ALIAS, old_report)
        await self.write(CODE, old_code)
        await self.sync()
        return result


async def hello(camera, code, image):
    """Run hello.c and compare its checksum of stock code with the same bytes of `image`."""
    import time
    import zlib
    start, size = 0xF6AA00, 0x10000
    began = time.monotonic()
    out = await camera.run(code, words(0, 0x12345678, 0, start, size, 0))
    magic, echo, midr, _, _, crc = struct.unpack('<6I', out)
    want = zlib.crc32(image[start:start + size])
    print(f'ran in {time.monotonic() - began:.2f}s: magic {magic:#x}, input inverted {echo == 0xEDCBA987}, '
          f'CPU id {midr:#x}, CRC {crc:#010x} expected {want:#010x}')
    return magic == 0x5A49414B and echo == 0xEDCBA987 and crc == want


async def main():
    import asyncio
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'mod-source'))
    from fujimod import usb
    from tools.fujicam.session import open_diagnostic
    limits = usb.FirmwareLimits(memory_read=256, memory_write=WRITE, configuration=256, console=256)
    async with asyncio.timeout(40), open_diagnostic(limits, timeout_ms=5000) as c:
        product = (await c.session.device_info(usb.InfoSelector.Product)).strip()
        version = (await c.session.device_info(usb.InfoSelector.InternalVersion)).strip()
        if (product, version) != ('X-E2', '3.05'):
            raise SystemExit(f'expected an X-E2 on 4.11, found {product} {version}')
        ok = await hello(Camera(c.session, usb), Path(sys.argv[1]).read_bytes(), Path(sys.argv[2]).read_bytes())
    print('PASS' if ok else 'FAIL')
    return 0 if ok else 1


if __name__ == '__main__':
    import asyncio
    raise SystemExit(asyncio.run(main()))
