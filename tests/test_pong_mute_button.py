"""The Mute button's changed instructions: the kernel call carries the code the kernel answers and only the lowest bit, the mute."""
import re, struct, tomllib
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
entries = tomllib.loads((ROOT / 'os-profiles/ios-27.2.1-24B156/profile.toml').read_text())['call_mute']['text_fixups']
code = b''.join(bytes.fromhex(e.split(',')[3]) for e in entries if e.startswith('dyld_shared_cache_arm64e.13,'))
load, low, top, call, svc = struct.unpack('<5I', code)
want = int(re.search(r'PONG_MUTE_CODE 0x([0-9a-f]+)u', (ROOT / 'patches/xnu-ios27/pong-torch.patch').read_text())[1], 16)
assert load == 0xb9400000 | 3472 // 4 << 10 | 22 << 5 | 8       # ldr w8, [x22, #3472]
assert low == 0x12000000 | 8 << 5 | 1                           # and w1, w8, #1
assert top == 0x52a00000 | (want >> 16) << 5 and not want & 0xffff
assert call == 0xd2800000 | 180 << 5 | 16 and svc == 0xd4001001  # kdebug_trace64
print('OK')
