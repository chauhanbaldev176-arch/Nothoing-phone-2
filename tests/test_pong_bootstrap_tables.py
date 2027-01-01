"""The 4 KiB bootstrap page tables must map the whole XNU window. If they run out, start.s hangs with the MMU off and no log."""
import re
import tomllib
import unittest
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
BLOCK, L1 = 1 << 21, 1 << 30
VIRT = 0xfffffff007004000   # __mh_execute_header; DarwinBoot passes it as virtBase


def tables(base, size):
    """L2 pages that start.s create_bootstrap_mapping takes for size bytes mapped at base."""
    first = base % L1 // BLOCK
    return -(-(first + size // BLOCK) // 512)


class BootstrapTables(unittest.TestCase):
    def test_window_fits(self):
        board = tomllib.loads((DEVICE / 'board.toml').read_text())
        size = int(board['payload']['adt']['owned_memory_size'], 0)
        patch = (DEVICE / 'patches/xnu-ios27/sm8475-bootstrap-tables-8g.patch').read_text()
        pool = int(re.search(r'^\+#define BOOTSTRAP_TABLE_SIZE \(ARM_PGBYTES \* (\d+)\)', patch, re.M)[1])
        for window in (size, 8 << 30):                       # 8 GiB is DarwinWindowSizeValid's limit
            for phys in (0x840004000, 0x840204000):          # window at the start of the run, or 2 MiB later
                self.assertLessEqual(2 + tables(phys, window) + tables(VIRT, window), pool)

    def test_old_pool_fits_4g_not_7g(self):
        need = lambda size: 2 + tables(0x840004000, size) + tables(VIRT, size)
        self.assertEqual([need(4 << 30), need(6 << 30), need(7 << 30)], [11, 15, 17])


if __name__ == '__main__':
    unittest.main()
