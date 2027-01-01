#!/usr/bin/env python3
"""usage: start-list.py APPLES JOB OUT : Apple's list of start jobs (/System/Library/xpc/launchd.plist, the only one launchd reads) with JOB added.
Every job of Apple's stays as it is. Apple's file: neither it nor the result goes into git. (As NamiOS's tools/launchd-add-job.py does it.)"""
import pathlib, plistlib, sys
apple, job, out = plistlib.loads(pathlib.Path(sys.argv[1]).read_bytes()), plistlib.loads(pathlib.Path(sys.argv[2]).read_bytes()), pathlib.Path(sys.argv[3])
jobs = apple['LaunchDaemons']; before = len(jobs); key = f"/System/Library/LaunchDaemons/{job['Label']}.plist"
assert before > 700 and key not in jobs and job['ProgramArguments'][0] == '/usr/libexec/pong-appinst'
new = dict(apple, LaunchDaemons=dict(jobs, **{key: job})); data = plistlib.dumps(new, fmt=plistlib.FMT_BINARY, sort_keys=False)
back = plistlib.loads(data); assert back['LaunchDaemons'].pop(key) == job and back == apple, 'only JOB may differ'
out.mkdir(parents=True, exist_ok=True); (out / 'launchd.plist').write_bytes(data); (out / 'pong').write_text('24B156\n')
print(before, 'jobs of Apple and', job['Label'])
