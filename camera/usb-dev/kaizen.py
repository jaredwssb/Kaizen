"""Give the running X-E2 (4.11) to Kaizen and work with it over the same USB connection.

kaizen.py start [SILENCE_SECONDS]   load kaizen.c and take over; it lets go by itself when the host says
                                    nothing for that long (default 30, 0: never). The shutter lets Fuji take a
                                    photo, then Kaizen comes back
kaizen.py status                    is Kaizen there, and how is it doing
kaizen.py read ADDRESS BYTES FILE   copy camera memory to a file
kaizen.py shot FILE.png             the screen's overlay (menus and icons, without the live picture)
kaizen.py press CONTROL ...         as if by hand: q left right up down dial ok back shutter
kaizen.py brightness AVERAGE        aim the live picture's average at 1 to 255; it starts at Fuji's
kaizen.py stop                      give the camera back to Fuji's software
"""
import asyncio
import struct
import sys
import time
import zlib
from contextlib import asynccontextmanager
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
HOME, STATE, ALIAS = 0x398000, 0x395000, 0x40000000
FRAME, WIDTH, HEIGHT = 0x40C7C1F4, 720, 480
COUNTS = 3000
HELLO, LEAVE, PRESS, BRIGHTNESS = 0x4B5A0000, 0x4B5A0001, 0x4B5A0100, 0x4B5A0200
CONTROLS = {'q': 1, 'ok': 2, 'back': 3, 'left': 4, 'right': 5, 'dial': 6, 'shutter': 7,
            'up': 9, 'down': 10}     # enum kz_control
PHASES = 'off', 'waiting', 'running', 'gone', 'refused', 'away'
REASONS = {0: '', 1: 'asked', 2: 'host silent', 3: 'USB reset or unplugged', 4: 'Fn2 button', 5: 'shutter'}
FIELDS = ('magic silence_ms per_ms go phase reason second ms commands crashes loops worst_loop_us core1_ms '
          'packets_in sent stalls').split()
UI = ('ui menu selected committed steps presses worst_draw_us unrestored luma target rest changes lines look '
      'row iso iso_kept timer timer_kept speed compensation given given_away stay returns trouble photos times').split()
STATE_BYTES = 0xC8 + 4 * len(UI)
CHUNK, COPIED = 1 << 20, 4096   # one bulk read: from aligned RAM, from anywhere else


class Kaizen:
    def __init__(self, session, usb):
        from run import Camera
        self.s, self.usb, self.camera = session, usb, Camera(session, usb)

    async def state(self):
        raw = await self.camera.read(STATE | ALIAS, STATE_BYTES)
        s = dict(zip(FIELDS, struct.unpack_from('<16I', raw)))
        s |= zip(UI, struct.unpack_from(f'<{len(UI)}I', raw, 0xC8))
        s['compensation'] -= s['compensation'] >> 31 << 32
        for name in 'worst_loop_us', 'worst_draw_us':
            s[name] = s[name] * 1000 // COUNTS
        s['usb_before'], s['usb_after'] = struct.unpack_from('<8I', raw, 64), struct.unpack_from('<8I', raw, 96)
        s['crash'] = dict(zip([f'r{i}' for i in range(13)] + 'pc cpsr status address kind'.split(),
                              struct.unpack_from('<18I', raw, 128))) if s['crashes'] else None
        return s

    async def hello(self):
        """Milliseconds since the takeover, or None when Fuji's software answers."""
        try:
            r = await self.s.diagnostic_query(self.usb.DiagnosticTag.research(HELLO))
        except Exception as error:
            if 'status' in str(error).lower():
                return None
            raise
        return r.fields[1] if r.fields[0] == HELLO else None

    async def start(self, code, silence=30.0, sleep=asyncio.sleep, stay=False):
        """With stay, Kaizen comes back by itself after a photo."""
        c = self.camera
        if await self.hello() is not None:
            raise RuntimeError('Kaizen is running already')
        await self.dismiss(sleep)
        await c.write(HOME, code)
        await c.sync()
        if await c.read(HOME | ALIAS, len(code)) != code:
            raise RuntimeError('Kaizen did not reach RAM')
        state = struct.pack('<4I', 0x4B5A4E52, int(silence * 1000), COUNTS, 0) + bytes(STATE_BYTES - 16)
        at = 0xC8 + 4 * UI.index('stay')
        state = state[:at] + struct.pack('<I', stay) + state[at + 4:]
        await c.write(STATE | ALIAS, state)
        await c.call(HOME, 0)
        await self.s.write_memory((STATE | ALIAS) + 12, struct.pack('<I', 1))
        await sleep(0.4)        # not a word meanwhile: Fuji must not be left with half an exchange
        ms = await self.hello()
        if ms is None:
            raise RuntimeError(f'Kaizen did not take over: {await self.state()}')
        return ms

    async def dismiss(self, sleep=asyncio.sleep):
        """Do not let Kaizen come back after the photo."""
        s = await self.state()
        if s['magic'] != 0x4B5A4E52 or s['phase'] != PHASES.index('away'):
            return
        await self.camera.write((STATE | ALIAS) + 0xC8 + 4 * UI.index('stay'), bytes(4))
        for _ in range(30):
            await sleep(0.1)
            if (await self.state())['phase'] != PHASES.index('away'):
                return
        raise RuntimeError('Kaizen still waits for the end of a photo')

    async def ask(self, what):
        r = await self.s.diagnostic_query(self.usb.DiagnosticTag.research(what))
        if r.fields[0] != what:
            raise RuntimeError(f'{what:#x} was not taken: {r}')

    async def press(self, control):
        await self.ask(PRESS + CONTROLS[control])

    async def brightness(self, average):
        await self.ask(BRIGHTNESS + average)

    async def stop(self, sleep=asyncio.sleep):
        if await self.hello() is None:
            await self.dismiss(sleep)
            return await self.state()
        await self.s.diagnostic_query(self.usb.DiagnosticTag.research(LEAVE))
        for _ in range(30):     # a changed ISO or timer goes to Fuji's settings first
            await sleep(0.1)
            s = await self.state()
            if PHASES[s['phase']] != 'running':
                break
        if PHASES[s['phase']] != 'gone' or s['second'] or s['core1_ms'] or s['unrestored'] or s['given'] not in (0, 3):
            raise RuntimeError(f'Kaizen did not leave cleanly: {s}')
        return s

    async def read(self, address, size):
        """Only while Kaizen runs."""
        out = b''
        limit = CHUNK if not address & 3 and address < 0x50000000 and address & ~ALIAS < 0x10000000 else COPIED
        while len(out) < size:
            out += bytes(await self.s.read_data(address + len(out), min(limit, size - len(out))))
        return out

    async def write(self, address, data):
        await self.s.write_data(struct.pack('<I', address) + data)

    async def shot(self):
        frame, = struct.unpack('<I', await self.camera.read(FRAME, 4))
        return await self.read(frame & ~ALIAS | ALIAS, WIDTH * HEIGHT * 4)


def png(pixels):
    """The overlay's 0xRRGGBBAA words as a PNG over mid gray."""
    rows = bytearray()
    for y in range(HEIGHT):
        rows.append(0)
        for x in range(WIDTH):
            a, b, g, r = pixels[(y * WIDTH + x) * 4:][:4]
            rows += bytes((v * a + 96 * (255 - a)) // 255 for v in (r, g, b))

    def part(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    return (b'\x89PNG\r\n\x1a\n' + part(b'IHDR', struct.pack('>2I5B', WIDTH, HEIGHT, 8, 2, 0, 0, 0)) +
            part(b'IDAT', zlib.compress(bytes(rows))) + part(b'IEND', b''))


@asynccontextmanager
async def connect(timeout=20):
    sys.path[:0] = [str(HERE), str(ROOT.parent / 'mod-source')]
    from fujimod import usb
    from tools.fujicam.session import open_diagnostic
    from run import WRITE
    limits = usb.FirmwareLimits(memory_read=256, memory_write=WRITE, configuration=256, console=256)
    async with asyncio.timeout(timeout), open_diagnostic(limits, timeout_ms=5000, reclaim_stale_session=True) as c:
        yield Kaizen(c.session, usb), usb


async def main(what, *rest):
    async with connect() as (k, usb):
        if what == 'start':
            product = (await k.s.device_info(usb.InfoSelector.Product)).strip()
            version = (await k.s.device_info(usb.InfoSelector.InternalVersion)).strip()
            if (product, version) != ('X-E2', '3.05'):
                raise SystemExit(f'expected an X-E2 on 4.11, found {product} {version}')
            code = (ROOT / 'build/kaizen/kaizen.bin').read_bytes()
            print(f'Kaizen has the camera, {await k.start(code, float(rest[0]) if rest else 30, stay=True)} ms so far')
            return
        ms = await k.hello()
        print('Fuji has the camera' if ms is None else f'Kaizen has had the camera for {ms / 1000:.1f} s')
        if what == 'status' or ms is None and what != 'stop':
            s = await k.state()
            print(dict(s, phase=PHASES[s['phase']] if s['phase'] < len(PHASES) else s['phase'], reason=REASONS.get(s['reason'])))
        elif what == 'read':
            size, began = int(rest[1], 0), time.time()
            data = await k.read(int(rest[0], 0), size)
            print(f'{size} bytes at {size / (time.time() - began) / 1e6:.1f} MB/s')
            Path(rest[2]).write_bytes(data)
        elif what == 'shot':
            Path(rest[0]).write_bytes(png(await k.shot()))
        elif what == 'press':
            for control in rest:
                await k.press(control)
            s = await k.state()
            print({name: s[name] for name in UI})
        elif what == 'brightness':
            await k.brightness(int(rest[0]))
        elif what == 'stop':
            print(await k.stop())


if __name__ == '__main__':
    if len(sys.argv) < 2 or sys.argv[1] not in ('start', 'status', 'read', 'shot', 'press', 'brightness', 'stop'):
        raise SystemExit(__doc__)
    asyncio.run(main(*sys.argv[1:]))
