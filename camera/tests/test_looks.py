import sys
import unittest
from pathlib import Path

XE2 = Path(__file__).resolve().parents[1] / 'xe2'
sys.path.insert(0, str(XE2))
import looks


class Looks(unittest.TestCase):
    def test_header_is_current(self):
        self.assertEqual((XE2 / 'looks.h').read_text(), looks.header(), 'run python3 camera/xe2/looks.py')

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


if __name__ == '__main__':
    unittest.main()
