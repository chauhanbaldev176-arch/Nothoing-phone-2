#!/usr/bin/env python3
"""patches/xnu-ios27/series: every file is there, is a readable patch, and no fix is in twice (needs git)."""
import pathlib
import subprocess
import unittest

DIR = pathlib.Path(__file__).resolve().parents[1] / 'patches/xnu-ios27'
SERIES = [l.strip() for l in (DIR / 'series').read_text().splitlines() if l.strip() and not l.startswith('#')]


class Series(unittest.TestCase):
    def test_binding_leaves_run_counts_alone(self):
        # all87 panicked at the first bound wakeup: run_count_decr asserts that the thread sleeps (calls-94)
        self.assertNotIn('run_count_', (DIR / 'pong-fast-core.patch').read_text())

    def test_patches_parse(self):
        self.assertEqual(len(SERIES), len(set(SERIES)))
        for name in SERIES:
            subprocess.run(['git', 'apply', '--numstat', DIR / name], check=True, capture_output=True)

    def test_one_fix_per_fault(self):
        # Two upstream fixes for one missing reference, and two for one NECP test: both together undo or repeat the fix.
        text = ''.join((DIR / name).read_text() for name in SERIES)
        self.assertEqual(text.count('+\t\t\tfdp->fd_cdir = newdp;'), 1)
        self.assertNotIn('rootvnode-union-refcount', ' '.join(SERIES))
        self.assertNotIn('necp-signing-id-without-appid', ' '.join(SERIES))


if __name__ == '__main__':
    unittest.main()
