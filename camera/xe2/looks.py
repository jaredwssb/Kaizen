"""Kaizen's looks as words for the EXR II's live picture: edit LOOKS, then run `python3 looks.py`.

The hardware takes white-balanced light from the sensor through a 3x3 matrix, one tone curve and a
chroma scale. Every look puts the same mid gray in the same place, so the exposure can stay."""
from pathlib import Path

# Sensor color to sRGB. Rows add up to 1, which keeps gray gray.
CAMERA = [[1.29, -0.30, 0.01], [-0.03, 1.13, -0.10], [0.09, -0.29, 1.20]]
SAME = [[1, 0, 0], [0, 1, 0], [0, 0, 1]]
GRAY_IN, GRAY_OUT = 0.125, 0.44         # linear light and the picture's level for it
WIDTHS = [64, 64, 128, 256, 512, 512, 512, 1024, 1024]      # of the curve's nine segments

# contrast: slope around mid gray. color: saturation of reds and of blues. warm: red and blue light.
# low, high: the darkest and lightest levels. gray: how much each color counts in black and white.
LOOKS = [
    dict(name='Daylight', contrast=1.18, color=(1.25, 1.35)),
    dict(name='Chrome', contrast=1.32, color=(0.92, 0.88), mix=[[1, 0, 0], [0.03, 0.97, 0], [0, 0.16, 0.84]], low=0.012),
    dict(name='Golden Hour', contrast=1.12, color=(1.35, 1.25), warm=(1.12, 0.84), low=0.015),
    dict(name='Alpine', contrast=1.34, color=(1.70, 1.85), warm=(0.98, 1.04)),
    dict(name='Pastel', contrast=0.92, color=(0.95, 1.00), warm=(1.02, 0.98), low=0.05, high=0.97),
    dict(name='Silver', contrast=1.38, gray=(0.34, 0.54, 0.12)),
    dict(name='Amber', contrast=1.14, gray=(0.34, 0.54, 0.12), tone=(1.32, 1.0, 0.60), low=0.03, high=0.98),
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


def points(f):
    """Bezier control points through f, matching its slope where segments meet."""
    e, out, at = 1 / 4096, [f(0)], 0
    slope = lambda x: (f(min(x + e, 1)) - f(max(x - e, 0))) / (min(x + e, 1) - max(x - e, 0))
    for w in (w / 4096 for w in WIDTHS):
        a, b, end = f(at), f(at + w), at + w
        first, last = a + slope(at) * w / 3, b - slope(end) * w / 3
        out += [min(max(first, a), b), min(max(last, a), b), b]
        at = end
    return [round(16383 * min(max(v, 0), 1)) for v in out]


def look(name, contrast, color=(1, 1), warm=(1, 1), mix=SAME, low=0, high=1, gray=None, tone=(1, 1, 1)):
    matrix = times(mix, CAMERA)
    if gray:
        matrix = [[t * v for v in times([gray], CAMERA)[0]] for t in tone]
    light = times(matrix, [[warm[0], 0, 0], [0, 1, 0], [0, 0, warm[1]]])
    flat = lambda m: [round(1024 * v) for row in m for v in row]
    q10 = [[round(1024 * v) for v in row] for row in matrix]
    pair = lambda a, b=0: (a & 0x1fff) | (b & 0x1fff) << 16
    p = points(curve(contrast, low, high))
    return dict(name=name, words=[w for a, b, c in q10 for w in (pair(a, b), pair(c))] +
                [p[i] | p[i + 1] << 16 for i in range(0, 28, 2)] + [pair(round(1024 * c)) for c in color],
                warm=[round(256 * v) for v in warm],
                light=flat(light), back=[0] * 9 if gray else flat(inverse(light)))


def header():
    rows = []
    for item in map(lambda l: look(**l), LOOKS):
        words = ''.join(('\n        ' if i % 8 == 0 else ' ') + f'0x{w:08x},' for i, w in enumerate(item['words']))
        nine = lambda v: '{ ' + ', '.join(map(str, v)) + ' }'
        rows.append(f"    {{   /* {item['name']} */\n        {nine(item['warm'])}, {nine(item['light'])},\n"
                    f"        {nine(item['back'])}, {{{words} }} }},\n")
    return ('/* Made by looks.py. Matrix, tone curve and chroma as the EXR II\'s registers hold them. */\n'
            'enum { LOOK_MATRIX = 6, LOOK_CURVE = 14, LOOK_CHROMA = 2, LOOK_WORDS = 22 };\n'
            'struct look {\n    uint16_t warm[2];           /* red and blue light, 256 as metered */\n'
            '    int16_t light[9], back[9];  /* metered light to the curve and back, 1024 is 1; no way back is 0 */\n'
            '    uint32_t words[LOOK_WORDS];\n};\n'
            f'static const struct look looks[{len(rows)}] = {{\n' + ''.join(rows) + '};\n')


if __name__ == '__main__':
    Path(__file__).with_name('looks.h').write_text(header())
