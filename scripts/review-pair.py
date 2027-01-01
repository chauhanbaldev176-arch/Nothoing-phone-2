#!/usr/bin/env python3
"""Fix which of our functions stands for one of Apple's, when a patch of ours made the matcher unsure.
usage: review-pair.py KERNELCACHE PATCH ADDRESS SYMBOL EVIDENCE [ADDRESS SYMBOL EVIDENCE]...
Adds entries to fixtures/fileset-24B156-symbols.json inside PATCH (a new file there). Every entry already listed is checked first."""
import bisect, hashlib, json, re, struct, sys
d = open(sys.argv[1], 'rb').read()


def commands(at):
    o = at + 32
    for _ in range(struct.unpack_from('<I', d, at + 16)[0]):
        c, z = struct.unpack_from('<II', d, o)
        yield c, o
        o += z


for c, o in commands(0):   # LC_FILESET_ENTRY of the kernel itself
    if c == 0x80000035 and d[o + struct.unpack_from('<I', d, o + 24)[0]:].startswith(b'com.apple.kernel\0'):
        head = struct.unpack_from('<Q', d, o + 16)[0]
segments = {d[o + 8:o + 24].rstrip(b'\0').decode(): struct.unpack_from('<4Q', d, o + 24) for c, o in commands(head) if c == 0x19}
at, size = next(struct.unpack_from('<II', d, o + 8) for c, o in commands(head) if c == 0x26)   # LC_FUNCTION_STARTS
starts, here, value, shift = [], segments['__TEXT'][0], 0, 0
for b in d[at:at + size]:
    value |= (b & 127) << shift
    shift += 7
    if b < 128:
        if not value:
            break
        here += value
        starts.append(here)
        value = shift = 0


def body(a):
    i = bisect.bisect_left(starts, a)
    assert starts[i] == a, hex(a) + ' is not the start of a function'
    v, size, f, filed = next(s for s in segments.values() if s[0] <= a < s[0] + s[1])
    return d[f + a - v:f + min(starts[i + 1] - v, size, filed)]


text = open(sys.argv[2]).read()
found = re.search(r'(\+\+\+ b/\S*fixtures/fileset-24B156-symbols\.json\n@@ -0,0 \+1,)(\d+)( @@\n)((?:\+.*\n)+)', text)
table = json.loads(''.join(l[1:] for l in found[4].splitlines(True)))
for e in table['functions']:
    b = body(int(e['original'], 16))
    assert hashlib.sha256(b).hexdigest() == e['original_sha256'] and e.get('original_size', len(b)) == len(b), e['original']
print(len(table['functions']), 'listed pairs check out')
for a, symbol, why in zip(*[iter(sys.argv[3:])] * 3):
    b = body(int(a, 16))
    assert all(e['original'] != a and e['native_symbol'] != symbol for e in table['functions']), symbol + ' is listed already'
    table['functions'].append(dict(original=a, original_size=len(b), original_sha256=hashlib.sha256(b).hexdigest(), native_symbol=symbol, evidence=why))
    print('added', symbol, a, len(b), 'bytes')
new = json.dumps(table, indent=2, ensure_ascii='\\u' in found[4]) + '\n'
text = text[:found.start()] + found[1] + str(new.count('\n')) + found[3] + ''.join('+' + l for l in new.splitlines(True)) + text[found.end():]
if sys.argv[3:]:
    open(sys.argv[2], 'w').write(text)
