"""AI-2 / TST-1: .cnry round trip, CRC protection and C-vs-Python inference.

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
import subprocess
import sys
import unittest
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "host" / "train"))

from export_cnry import from_bytes, to_bytes  # noqa: E402
from mlp import MLP  # noqa: E402

C_BIN = REPO / "build" / "host" / "test_cnry"


def random_model(seed=0):
    rng = np.random.default_rng(seed)
    m = MLP.init([4, 32, 32, 1], rng.normal(size=4), rng.uniform(0.5, 2.0, size=4), 10.0, rng)
    m.b = [rng.normal(scale=0.1, size=b.shape) for b in m.b]
    return m.as_float32()


class TestCnry(unittest.TestCase):
    def setUp(self):
        self.tmp = REPO / "build" / "host" / "tmp_test.cnry"
        self.model = random_model()
        self.data = to_bytes(self.model)
        self.tmp.write_bytes(self.data)

    def tearDown(self):
        self.tmp.unlink(missing_ok=True)

    def test_round_trip_exact(self):
        back = from_bytes(self.data)
        self.assertEqual(to_bytes(back), self.data)
        for a, b in zip(back.W + back.b, self.model.W + self.model.b):
            np.testing.assert_array_equal(a, b)

    def test_c_accepts_valid_file(self):
        r = subprocess.run([str(C_BIN), "--check", str(self.tmp)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_every_flipped_byte_is_rejected(self):
        for pos in range(0, len(self.data), 97):
            bad = bytearray(self.data)
            bad[pos] ^= 0x40
            with self.subTest(pos=pos):
                with self.assertRaises(ValueError):
                    from_bytes(bytes(bad))
                self.tmp.write_bytes(bytes(bad))
                r = subprocess.run([str(C_BIN), "--check", str(self.tmp)], capture_output=True, text=True)
                self.assertEqual(r.returncode, 3)

    def test_c_inference_matches_python(self):
        rng = np.random.default_rng(42)
        X = rng.uniform([-2, -3, -0.6, -3], [2, 3, 0.6, 3], size=(1000, 4))
        inp = "\n".join(" ".join(repr(float(v)) for v in row) for row in X) + "\n"
        r = subprocess.run([str(C_BIN), "--eval", str(self.tmp)], input=inp, capture_output=True,
                           text=True, check=True)
        u_c = np.array([float(v) for v in r.stdout.split()])
        u_py = self.model.forward(X)
        self.assertEqual(u_c.shape, (1000,))
        self.assertLess(float(np.max(np.abs(u_c - u_py))), 1e-4)


if __name__ == "__main__":
    unittest.main()
