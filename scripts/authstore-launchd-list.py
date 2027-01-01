#!/usr/bin/env python3
"""Merge AuthStore (and optional AppSync) LaunchDaemon plists into Apple's binary launchd.plist.

usage:
  authstore-launchd-list.py APPLES_LAUNCHD_PLIST OUTDIR JOB.plist [JOB.plist ...]
  authstore-launchd-list.py --self-test

Writes OUTDIR/launchd.plist and OUTDIR/authstore (marker checked by pong-authstore-mount.patch).
Every existing Apple job stays unchanged. Apple's file and the merged result stay out of git.
"""
import argparse
import pathlib
import plistlib
import tempfile


def merge_jobs(apple_path: pathlib.Path, job_paths: list[pathlib.Path], out_dir: pathlib.Path) -> int:
    apple = plistlib.loads(apple_path.read_bytes())
    jobs = apple['LaunchDaemons']
    before = len(jobs)
    merged = dict(jobs)
    added = {}
    for jp in job_paths:
        job = plistlib.loads(jp.read_bytes())
        label = job['Label']
        key = f'/System/Library/LaunchDaemons/{label}.plist'
        merged[key] = job
        added[key] = job
    new_plist = dict(apple, LaunchDaemons=merged)
    data = plistlib.dumps(new_plist, fmt=plistlib.FMT_BINARY, sort_keys=False)
    back = plistlib.loads(data)
    for key, job in added.items():
        assert back['LaunchDaemons'].pop(key) == job, f'round-trip mismatch for {key}'
    # Restore any pre-existing Apple entries that were not replaced so equality holds strictly.
    for key in list(added):
        if key in jobs:
            back['LaunchDaemons'][key] = jobs[key]
    assert back == apple, 'non-added launchd.plist entries changed'
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / 'launchd.plist').write_bytes(data)
    (out_dir / 'authstore').write_text('24B156\n', encoding='utf-8')
    return before


def self_test() -> None:
    repo = pathlib.Path(__file__).resolve().parents[1]
    job_paths = sorted((repo / 'package/authstore').glob('org.unixnu.*.plist'))
    assert len(job_paths) == 3, f'expected 3 authstore plists, got {job_paths}'
    with tempfile.TemporaryDirectory() as td:
        root = pathlib.Path(td)
        apple_file = root / 'apple-launchd.plist'
        fake_jobs = {f'/System/Library/LaunchDaemons/com.apple.fake{i}.plist': {'Label': f'com.apple.fake{i}'}
                     for i in range(5)}
        apple_file.write_bytes(plistlib.dumps({'LaunchDaemons': fake_jobs}, fmt=plistlib.FMT_BINARY))
        out_dir = root / 'auth-xpc'
        before = merge_jobs(apple_file, job_paths, out_dir)
        assert before == 5
        merged = plistlib.loads((out_dir / 'launchd.plist').read_bytes())['LaunchDaemons']
        assert len(merged) == 8
        for name in ('org.unixnu.anisetted', 'org.unixnu.nacd', 'org.unixnu.sapd'):
            assert f'/System/Library/LaunchDaemons/{name}.plist' in merged
        assert (out_dir / 'authstore').is_file()
    print('authstore-launchd-list: ok (3 AuthStore jobs merged and round-trip verified)')


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--self-test', action='store_true')
    parser.add_argument('apple', nargs='?', type=pathlib.Path)
    parser.add_argument('out', nargs='?', type=pathlib.Path)
    parser.add_argument('jobs', nargs='*', type=pathlib.Path)
    args = parser.parse_args()
    if args.self_test:
        self_test()
        return
    if not args.apple or not args.out or not args.jobs:
        parser.error('usage: authstore-launchd-list.py APPLES_LAUNCHD_PLIST OUTDIR JOB.plist [...]')
    before = merge_jobs(args.apple, args.jobs, args.out)
    print(f'Merged {len(args.jobs)} job(s) into {before} Apple LaunchDaemons -> {args.out / "launchd.plist"}')


if __name__ == '__main__':
    main()
