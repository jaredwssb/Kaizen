"""Kaizen's looks as words for the EXR II's live picture: edit LOOKS, then run `python3 looks.py`.

The hardware takes white-balanced light from the sensor through a 3x3 matrix, one tone curve and a
chroma scale. Every look puts the same mid gray in the same place, so the exposure can stay.

A look also has its film's speed and latitude. `iso` is how far Auto ISO goes, both ways. With a
dynamic range of 200 or 400 % the sensor gets one or two stops less light, so that much more fits
under its white, and LIFTS brings everything but the highlights back up before the matrix."""
import argparse
import json
from pathlib import Path

# Sensor color to sRGB. Rows add up to 1, which keeps gray gray.
CAMERA = [[1.29, -0.30, 0.01], [-0.03, 1.13, -0.10], [0.09, -0.29, 1.20]]
SAME = [[1, 0, 0], [0, 1, 0], [0, 0, 1]]
GRAY_IN, GRAY_OUT = 0.125, 0.44         # linear light and the picture's level for it
WIDTHS = [64, 64, 128, 256, 512, 512, 512, 1024, 1024]      # of the curve's nine segments
LIFT_WIDTHS = [64, 64, 128, 256, 512, 1024, 2048]
KNEE = 0.25             # light up to here, a stop above mid gray, is the same at each dynamic range
ISOS = [200, 400, 800, 1600, 3200, 6400]
RANGES = [100, 200, 400]

# contrast: slope around mid gray. color: saturation of reds and of blues. warm: red and blue light.
# low, high: the darkest and lightest levels. gray: how much each color counts in black and white.
# dr: dynamic range, 200 needs ISO 400 and 400 needs ISO 800. iso: lowest and highest of Auto.
LOOKS = [
    dict(name='Daylight', dr=100, iso=(200, 3200), contrast=1.18, color=(1.25, 1.35)),
    dict(name='Chrome', dr=200, iso=(400, 3200), contrast=1.32, color=(0.92, 0.88), low=0.012,
         mix=[[1, 0, 0], [0.03, 0.97, 0], [0, 0.16, 0.84]]),
    dict(name='Golden Hour', dr=200, iso=(400, 3200), contrast=1.12, color=(1.35, 1.25), warm=(1.12, 0.84), low=0.015),
    dict(name='Alpine', dr=100, iso=(200, 1600), contrast=1.34, color=(1.70, 1.85), warm=(0.98, 1.04)),
    dict(name='Pastel', dr=400, iso=(800, 3200), contrast=0.92, color=(0.95, 1.00), warm=(1.02, 0.98), low=0.05,
         high=0.97),
    dict(name='Silver', dr=100, iso=(200, 6400), contrast=1.38, gray=(0.34, 0.54, 0.12)),
    dict(name='Amber', dr=100, iso=(200, 6400), contrast=1.14, gray=(0.34, 0.54, 0.12), low=0.03, high=0.98,
         tone=(1.32, 1.0, 0.60)),
]


def times(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(len(a))]


def inverse(m):
    minor = lambda i, j: (m[(i + 1) % 3][(j + 1) % 3] * m[(i + 2) % 3][(j + 2) % 3]
                          - m[(i + 1) % 3][(j + 2) % 3] * m[(i + 2) % 3][(j + 1) % 3])
    whole = sum(m[0][j] * minor(0, j) for j in range(3))
    return [[minor(j, i) / whole for j in range(3)] for i in range(3)]


def curve(contrast, low, high):
    """Level 0..1 for linear light 0..1: a soft shoulder, sRGB, then contrast around mid gray."""
    def shape(x, k):
        x = (1 - 2.718281828 ** (-k * x)) / (1 - 2.718281828 ** -k)
        v = 12.92 * x if x <= 0.0031308 else 1.055 * x ** (1 / 2.4) - 0.055
        p = GRAY_OUT
        v = p * (v / p) ** contrast if v < p else 1 - (1 - p) * ((1 - min(v, 1)) / (1 - p)) ** contrast
        return low + (high - low) * v
    a, b = 0.01, 30
    for _ in range(60):
        k = (a + b) / 2
        a, b = (k, b) if shape(GRAY_IN, k) < GRAY_OUT else (a, k)
    assert abs(shape(GRAY_IN, k) - GRAY_OUT) < 0.001, "mid gray cannot get there"
    return lambda x: shape(x, k)


def points(f, widths):
    """Bezier control points through f, matching its slope where segments meet."""
    e, out, at = 1 / 4096, [f(0)], 0
    slope = lambda x: (f(min(x + e, 1)) - f(max(x - e, 0))) / (min(x + e, 1) - max(x - e, 0))
    for w in (w / 4096 for w in widths):
        a, b, end = f(at), f(at + w), at + w
        least, most = min(a, b), max(a, b)
        first, last = a + slope(at) * w / 3, b - slope(end) * w / 3
        out += [min(max(first, least), most), min(max(last, least), most), b]
        at = end
    return out


def lifted(light, more):
    """Where light goes that may be `more` times the usual white: the same up to KNEE, then up to 1."""
    if light <= KNEE:
        return light
    steep, part = (more - KNEE) / (1 - KNEE), (light - KNEE) / (more - KNEE)
    return KNEE + (1 - KNEE) * steep * part / (1 + (steep - 1) * part)


def lift(dr):
    """Words for the gain by level, 512 is 1. The level counts red, green and blue as 6, 14 and 12."""
    more = dr / 100
    gains = points(lambda x: lifted(x * more, more) / x if x else more, LIFT_WIDTHS)
    gains = [round(512 * v) for v in gains]
    return [a | b << 16 for a, b in zip(gains[::2], gains[1::2])]


def look(name, dr, iso, contrast, color=(1, 1), warm=(1, 1), mix=SAME, low=0, high=1, gray=None, tone=(1, 1, 1), halation=0):
    matrix = times(mix, CAMERA)
    if gray:
        matrix = [[t * v for v in times([gray], CAMERA)[0]] for t in tone]
    light = times(matrix, [[warm[0], 0, 0], [0, 1, 0], [0, 0, warm[1]]])
    flat = lambda m: [round(1024 * v) for row in m for v in row]
    q10 = [[round(1024 * v) for v in row] for row in matrix]
    pair = lambda a, b=0: (a & 0x1fff) | (b & 0x1fff) << 16
    p = [round(16383 * min(max(v, 0), 1)) for v in points(curve(contrast, low, high), WIDTHS)]
    assert iso[0] >= 2 * dr and iso[1] >= max(iso[0], ISOS[1]), "the dynamic range needs a higher ISO"
    return dict(name=name, halation=halation, stops=RANGES.index(dr), iso=[ISOS.index(v) for v in iso],
                words=[w for a, b, c in q10 for w in (pair(a, b), pair(c))] +
                      [p[i] | p[i + 1] << 16 for i in range(0, 28, 2)] + [pair(round(1024 * c)) for c in color],
                warm=[round(256 * v) for v in warm],
                light=flat(light), back=[0] * 9 if gray else flat(inverse(light)))


PROFILE = Path(__file__).resolve().parents[2] / 'apps/companion/kaizen/kaizen-looks.json'


def read_profile(path):
    values = json.loads(path.read_text())
    names = [item['name'] for item in LOOKS]
    if not isinstance(values, dict) or set(values) != set(names):
        raise ValueError('Expected exactly the seven Kaizen look names')
    if any(type(v) is not int or not 0 <= v <= 100 for v in values.values()):
        raise ValueError('Halation must be an integer from 0 to 100')
    return {name: values[name] for name in names}


def header(profile=PROFILE):
    amounts = read_profile(profile)
    rows = []
    for definition in LOOKS:
        item = look(**definition, halation=amounts[definition['name']])
        words = ''.join(('\n        ' if i % 8 == 0 else ' ') + f'0x{w:08x},' for i, w in enumerate(item['words']))
        nine = lambda v: '{ ' + ', '.join(map(str, v)) + ' }'
        rows.append(f"    {{   /* {item['name']} */\n        {nine(item['warm'])}, {item['stops']}, "
                    f"{nine(item['iso'])}, {item['halation']}, {nine(item['light'])},\n"
                    f"        {nine(item['back'])}, {{{words} }} }},\n")
    return ('/* Made by looks.py. Matrix, tone curve and chroma as the EXR II\'s registers hold them. */\n'
            'enum { LOOK_MATRIX = 6, LOOK_CURVE = 14, LOOK_CHROMA = 2, LOOK_WORDS = 22 };\n'
            'struct look {\n    uint16_t warm[2];           /* red and blue light, 256 as metered */\n'
            '    uint8_t stops;              /* of dynamic range beyond 100 % */\n'
            '    uint8_t iso[2];             /* the lowest and highest of Auto: 0 for 200 to 5 for 6400 */\n'
            '    uint8_t halation;           /* processed photos only, 0 to 100 */\n'
            '    int16_t light[9], back[9];  /* metered light to the curve and back, 1024 is 1; no way back is 0 */\n'
            '    uint32_t words[LOOK_WORDS];\n};\n'
            f'static const struct look looks[{len(rows)}] = {{\n' + ''.join(rows) + '};\n'
            '/* Gain by level for each number of stops: Bezier points, two in a word, 512 is 1. */\n'
            f'enum {{ LOOK_RANGES = {len(RANGES)}, LOOK_LIFT = 11 }};\n'
            'static const uint32_t look_lifts[LOOK_RANGES][LOOK_LIFT] = {\n' +
            ''.join('    { ' + ', '.join(f'0x{w:07x}' for w in lift(dr)) + ' },\n' for dr in RANGES) + '};\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--import-looks', type=Path, help='Apply a Kaizen looks JSON file exported by Companion')
    args = parser.parse_args()
    if args.import_looks:
        values = read_profile(args.import_looks)
        PROFILE.write_text(json.dumps(values, indent=2) + '\n')
    Path(__file__).with_name('looks.h').write_text(header())
