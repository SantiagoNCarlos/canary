"""BB-1/BB-3: the C hash chain (common/canary_bb.c) verified by host/bbverify.py,
which must also pinpoint a tampered, removed or reordered record.

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
import subprocess
import sys
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "host"))
import bbverify  # noqa: E402

C_BIN = REPO / "build" / "host" / "test_bb"
DUMP = REPO / "build" / "host" / "tmp_bb.bin"
HDR, REC = 112, 256


class TestBlackBox(unittest.TestCase):
    def setUp(self):
        subprocess.run([str(C_BIN), "--dump", str(DUMP), "300"], check=True)
        self.data = bytearray(DUMP.read_bytes())

    def write(self, data):
        p = DUMP.with_suffix(".mod.bin")
        p.write_bytes(bytes(data))
        return str(p)

    def test_intact_chain(self):
        info, err = bbverify.verify(str(DUMP))
        self.assertIsNone(err)
        self.assertEqual(info["count"], 300)
        self.assertEqual([r["seq"] for r in info["recs"]], list(range(300)))
        self.assertEqual(sum(r["type"] == 2 for r in info["recs"]), 6)

    def test_one_changed_byte_is_reported_exactly(self):
        for seq in (0, 123, 299):
            d = bytearray(self.data)
            d[HDR + seq * REC + 100] ^= 0x01  # inside x[] of record seq
            _, err = bbverify.verify(self.write(d))
            self.assertIsNotNone(err)
            self.assertIn(f"record seq {seq} ", err)
            self.assertIn("altered", err)

    def test_removed_record_is_detected(self):
        d = self.data[:HDR + 50 * REC] + self.data[HDR + 51 * REC:]
        d[12:16] = (299).to_bytes(4, "little")  # header count
        _, err = bbverify.verify(self.write(d))
        self.assertIsNotNone(err)
        self.assertIn("expected 50", err)

    def test_rehashed_forgery_breaks_the_link(self):
        """Changing a record and recomputing its own hash still breaks the chain."""
        import hashlib

        d = bytearray(self.data)
        off = HDR + 200 * REC
        d[off + 100] ^= 0x01
        d[off + 224:off + 256] = hashlib.sha256(bytes(d[off:off + 224])).digest()
        _, err = bbverify.verify(self.write(d))
        self.assertIsNotNone(err)
        self.assertIn("record seq 201", err)
        self.assertIn("prev_hash", err)


    def test_rechained_tail_is_caught_by_anchors(self):
        """A forger who changes record 150 and re-hashes the whole tail gets a
        consistent chain, but not the anchors published before the forgery."""
        import hashlib

        info, _ = bbverify.verify(str(DUMP))
        anchors = {r["seq"]: r["hash"] for r in info["recs"] if r["seq"] % 100 == 99}  # one per "second"
        ap = DUMP.with_suffix(".anchors.txt")
        ap.write_text("".join(f"Nov 25 blackbox: anchor seq {s} hash {h.hex()}\n" for s, h in anchors.items()))
        d = bytearray(self.data)
        prev = None
        for i in range(300):
            off = HDR + i * REC
            if i == 150:
                d[off + 100] ^= 0x01
            if i > 150:
                d[off + 192:off + 224] = prev
            if i >= 150:
                d[off + 224:off + 256] = hashlib.sha256(bytes(d[off:off + 224])).digest()
            prev = bytes(d[off + 224:off + 256])
        forged = self.write(d)
        info2, err = bbverify.verify(forged)
        self.assertIsNone(err)  # internally consistent
        matched, aerr = bbverify.check_anchors(info2, bbverify.load_anchors(str(ap)))
        self.assertIsNotNone(aerr)
        self.assertIn("record seq 199", aerr)          # first anchor after the forged record
        self.assertIn("last matching anchor is seq 99", aerr)
        self.assertEqual(matched, 1)
        # the untouched dump matches all of them, also given CNRYA lines
        ap.write_text("".join(f"CNRYA seq={s} tick={s} t_ns=0 hash={h.hex()}\n" for s, h in anchors.items()))
        m, e = bbverify.check_anchors(info, bbverify.load_anchors(str(ap)))
        self.assertIsNone(e)
        self.assertEqual(m, 3)


if __name__ == "__main__":
    unittest.main()
