import json
import sys
from tempfile import TemporaryDirectory
import unittest
from pathlib import Path

XE2 = Path(__file__).resolve().parents[1] / 'xe2'
sys.path.insert(0, str(XE2))
import looks


class Looks(unittest.TestCase):
    def test_header_is_current(self):
        self.assertEqual((XE2 / 'looks.h').read_text(), looks.header(), 'run python3 camera/xe2/looks.py')

    def test_companion_profile(self):
        with TemporaryDirectory() as folder:
            path = Path(folder) / 'looks.json'
            values = looks.read_profile(looks.PROFILE)
            values['Daylight'] = 87
            path.write_text(json.dumps(values))
            self.assertIn('{ 0, 4 }, 87,', looks.header(path))
            for invalid in [-1, 101, 1.5, True, '0', None]:
                path.write_text(json.dumps(dict(values, Daylight=invalid)))
                with self.assertRaises(ValueError):
                    looks.header(path)
            del values['Silver']
            path.write_text(json.dumps(values))
            with self.assertRaises(ValueError):
                looks.header(path)

    def test_gray_stays_gray_and_in_place(self):
        for item in looks.LOOKS:
            made = looks.look(**item)
            curve = [v >> s & 0x3fff for v in made['words'][6:20] for s in (0, 16)]
            with self.subTest(item['name']):
                self.assertEqual(curve, sorted(curve))      # never darker for more light
                self.assertAlmostEqual(curve[12] / 16383, looks.GRAY_OUT, delta=0.001)  # 512 of 4096
                if 'warm' not in item and 'tone' not in item:
                    for row in range(3):
                        self.assertAlmostEqual(sum(made['light'][3 * row:3 * row + 3]), 1024, delta=2)

    def test_dynamic_range(self):
        def gain(dr, level):
            points, at = [v >> s & 0x1fff for v in looks.lift(dr) for s in (0, 16)], 0
            for i, width in enumerate(looks.LIFT_WIDTHS):
                if level < at + width:
                    t = (level - at) / width
                    return sum(k * (1 - t) ** (3 - j) * t ** j * points[3 * i + j] for j, k in enumerate((1, 3, 3, 1))) / 512
                at += width
        for dr in looks.RANGES:
            more = dr / 100
            light = [level * gain(dr, level) / 4096 for level in range(4096)]
            with self.subTest(dr):
                self.assertEqual(light, sorted(light))      # never darker for more light
                self.assertLess(light[-1], 1.001)
                for level, got in enumerate(light):         # the same picture up to the knee, then close to the plan
                    self.assertAlmostEqual(got, looks.lifted(level * more / 4096, more), delta=0.006)
                self.assertAlmostEqual(light[int(4096 * looks.GRAY_IN / more)], looks.GRAY_IN, delta=1e-6)

    def test_iso_leaves_room_for_the_range(self):
        for item in looks.LOOKS:
            made = looks.look(**item)
            self.assertLessEqual(made['stops'], made['iso'][0])
            self.assertLessEqual(max(made['iso'][0], 1), made['iso'][1])
        with self.assertRaises(AssertionError):
            looks.look('Too low', dr=400, iso=(400, 3200), contrast=1)


if __name__ == '__main__':
    unittest.main()
