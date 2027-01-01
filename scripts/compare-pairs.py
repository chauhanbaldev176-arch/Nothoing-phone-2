#!/usr/bin/env python3
"""usage: compare-pairs.py GOOD.map.json NEW.map.json : Apple's functions that now stand for another one of ours than in a build that ran; exit 1 if any"""
import json, sys
good, new = (json.load(open(p))['functions'] for p in sys.argv[1:3])
name = lambda e: e.get('name') if isinstance(e, dict) else e
changed = [(a, name(e), name(new.get(a))) for a, e in good.items() if name(e) != name(new.get(a))]
print(len(good), 'pairs before,', len(new), 'now,', len(changed), 'changed')
for c in changed[:40]: print(*c)
sys.exit(bool(changed))
