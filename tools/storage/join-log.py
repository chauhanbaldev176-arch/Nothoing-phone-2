#!/usr/bin/env python3
"""Append what is new in one `log` reply to the recorded log. usage: join-log.py REPLY LOG   self-check: join-log.py"""
import os
import sys


def new(old, part):
    for size in (400, 120):  # the last bytes recorded, found again in the newer copy
        mark = old[-size:]
        at = part.rfind(mark) if len(mark) == size else -1
        if at >= 0:
            return part[at + size:]
    return (b'\n[recorder: a part of the log is missing here]\n' if old else b'') + part


if len(sys.argv) == 3:
    text = open(sys.argv[1], 'rb').read()
    text = text[text.index(b'\n', text.index(b'LOG from=')) + 1:text.rindex(b'\nLOG next=')]
    with open(sys.argv[2], 'a+b') as f:
        f.seek(max(0, f.seek(0, os.SEEK_END) - 400))
        f.write(new(f.read(), text))
else:
    whole = b''.join(b'[%d] line\n' % i for i in range(500))
    assert new(b'', whole) == whole and new(whole[:3000], whole[1000:]) == whole[3000:] and new(whole, whole[1000:]) == b''
    assert b'missing' in new(whole[:1000], whole[3000:])
    print('OK')
