import shutil
import tempfile
import unittest
from pathlib import Path

import krypton_kv


class KryptonBindingsTest(unittest.TestCase):
    def setUp(self):
        self.db_dir = Path(tempfile.mkdtemp(prefix="krypton-py-test-"))

    def tearDown(self):
        shutil.rmtree(self.db_dir, ignore_errors=True)

    def test_put_get_batch_binary_and_reopen(self):
        db = krypton_kv.Engine(self.db_dir)
        db.put("txn-0001", "USD 42.50")
        db.put_batch([
            ("k1", "v1"),
            ("k2", "v2"),
            (b"bin\x00key", b"val\x00\xff"),
        ])

        self.assertEqual(db.get("txn-0001"), "USD 42.50")
        self.assertEqual(db.get("k2"), "v2")
        self.assertEqual(db.get(b"bin\x00key", decode=False), b"val\x00\xff")
        self.assertEqual(db.get_bytes(b"bin\x00key"), b"val\x00\xff")
        self.assertIsNone(db.get("missing"))

        with self.assertRaises(OSError):
            krypton_kv.Engine(self.db_dir)
        db.close()

        with krypton_kv.Engine(self.db_dir) as reopened:
            self.assertEqual(reopened.replayed, 4)
            self.assertEqual(reopened.get("txn-0001"), "USD 42.50")
            self.assertEqual(reopened.get_bytes(b"bin\x00key"), b"val\x00\xff")


if __name__ == "__main__":
    unittest.main(verbosity=2)
