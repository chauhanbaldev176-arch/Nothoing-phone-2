"""Every in-memory change of the profile against iOS's own files: the original bytes are where the entry says, all fit the kernel's limits, and the
torch's kernel call is the one the kernel answers. Needs iOS's files on this PC; skips a file that is not there."""
import re
import struct
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HOME = Path.home() / 'hakios'
PLACES = [HOME / 'build/cache', HOME / 'work/gps', HOME / 'work/qc']
profile = tomllib.loads((ROOT / 'os-profiles/ios-27.2.1-24B156/profile.toml').read_text())
entries = [e for part in ('sound_clock', 'screen', 'flashlight', 'call_mute', 'location', 'bluetooth') for e in profile[part]['text_fixups']]
assert len(entries) <= 64, len(entries)
checked, skipped, seen = 0, set(), {}
for entry in entries:
    name, offset, old, new = entry.split(',')
    offset, old, new = int(offset, 16), bytes.fromhex(old), bytes.fromhex(new)
    assert 0 < len(old) == len(new) <= 16 and offset % 0x4000 + len(old) <= 0x4000 and len(entry) < 160, entry
    for start, end in seen.setdefault(name, []):
        assert offset >= end or offset + len(old) <= start, ('overlap', entry)
    seen[name].append((offset, offset + len(old)))
    file = next((p / name for p in PLACES if (p / name).exists()), None)
    if not file:
        skipped.add(name)
        continue
    with file.open('rb') as f:
        f.seek(offset)
        assert f.read(len(old)) == old, entry
    checked += 1
code = int(re.search(r'PONG_TORCH_CODE 0x([0-9a-f]+)u', (ROOT / 'patches/xnu-ios27/pong-torch.patch').read_text())[1], 16)
load = struct.pack('<I', 0x52a00000 | code >> 16 << 5)  # movz w0, #code, lsl 16
assert not code & 0xffff and sum(load in bytes.fromhex(e.split(',')[3]) for e in profile['flashlight']['text_fixups']) == 1
print('ok:', checked, 'of', len(entries), 'checked against iOS; not here:', *sorted(skipped))
