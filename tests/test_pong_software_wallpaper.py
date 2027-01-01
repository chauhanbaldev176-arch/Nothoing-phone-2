#!/usr/bin/env python3
"""Checks the wallpaper setting in pong-software-wallpaper.patch; with --print, prints its gradient as base64."""
import base64, plistlib, re, sys
from pathlib import Path

PATCH = Path(__file__).resolve().parent.parent / 'patches/xnu-ios27/pong-software-wallpaper.patch'
COLORS = [(0.05, 0.07, 0.20), (0.16, 0.22, 0.52), (0.55, 0.34, 0.62)]   # top to bottom; dark at the top for white text


def gradient():
    """What +[NSKeyedArchiver archivedDataWithRootObject:] makes of a PBUIWallpaperGradient (PaperBoardUI)."""
    U, objects = plistlib.UID, ['$null']

    def add(o):
        objects.append(o)
        return U(len(objects) - 1)

    def cls(*names):
        return add({'$classname': names[0], '$classes': list(names)})

    root = {}
    top = add(root)
    color, array = cls('UIColor', 'NSObject'), cls('NSArray', 'NSObject')
    colors = [add({'UIRed': r, 'UIGreen': g, 'UIBlue': b, 'UIAlpha': 1.0, 'UIColorComponentCount': 4, 'NSColorSpace': 2,
                   'NSRGB': f'{r} {g} {b}'.encode(), '$class': color}) for r, g, b in COLORS]
    stops = [add(i / (len(COLORS) - 1)) for i in range(len(COLORS))]
    root.update({'colors': add({'NS.objects': colors, '$class': array}), 'locations': add({'NS.objects': stops, '$class': array}),
                 'startPoint': add('{0.5, 0}'), 'endPoint': add('{0.5, 1}'), 'type': add('axial'),
                 '$class': cls('PBUIWallpaperGradient', 'NSObject')})
    return plistlib.dumps({'$version': 100000, '$archiver': 'NSKeyedArchiver', '$top': {'root': top}, '$objects': objects},
                          fmt=plistlib.FMT_BINARY)


if __name__ == '__main__':
    if '--print' in sys.argv:
        print(base64.b64encode(gradient()).decode())
        sys.exit()
    added = '\n'.join(l[1:] for l in PATCH.read_text().splitlines() if l.startswith('+') and not l.startswith('+++'))

    def text(c):
        return ''.join(re.findall(r'"((?:[^"\\]|\\.)*)"', c)).replace('\\n', '\n').replace('\\"', '"')

    picture = text(re.search(r'#define PONG_WALLPAPER(.*?)\n(?!\s*")', added, re.S)[1].replace('\\\n', '\n'))
    keys = re.search(r'static const char wallpaper\[\] =(.*?);\n', added, re.S)[1]
    keys = text(keys.replace('PONG_WALLPAPER', '"' + picture + '"'))
    for first in (False, True):
        flag = text(re.search(r'done \? "" : (".*?")', added)[1]) if first else ''
        whole = '<plist version="1.0"><dict>' + keys + flag + '</dict></plist>\n'
        size = int(re.search(r'char body\[(\d+)\]', added)[1])
        assert len(whole) + 60 < size, len(whole)
        d = plistlib.loads(whole.encode())
        for k in ('SBLockScreenWallpapers', 'SBHomeScreenWallpapers'):
            assert d[k]['none']['SBWallpaperGradientDataKey'] == gradient(), 'gradient differs: use --print'
        assert d.get('SBLegacyWallpaperMigrationNeeded', False) is first
    print('OK')
