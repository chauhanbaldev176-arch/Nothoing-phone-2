#!/usr/bin/env python3
"""Turn an SDK's .tbd files into empty Mach-O dylibs, because the Linux ld64 here reads no .tbd files.

  sdk-stubs.py SDK OUT --clang CLANG --ld LD NAME...     NAME: Metal (a framework) or libSystem (usr/lib)
  sdk-stubs.py --self-test

A stub only carries names for the linker (exports, install name); it is never copied to the phone. What a library
re-exports goes into its own stub: dyld follows the re-export at run time.
"""
import argparse
from pathlib import Path
import subprocess
import sys
import yaml

ARCH = 'arm64e-ios'


class Loader(getattr(yaml, 'CSafeLoader', yaml.SafeLoader)):
    pass


Loader.add_constructor('!tapi-tbd', lambda loader, node: loader.construct_mapping(node, deep=True))


def symbols(documents, find, seen):
    """(strong, weak) names of documents[0] and of all it re-exports; find(install name) gives another file's documents."""
    here = {d['install-name']: d for d in documents}
    strong, weak = set(), set()
    todo = [documents[0]]
    while todo:
        d = todo.pop()
        if d['install-name'] in seen:
            continue
        seen.add(d['install-name'])
        for part in d.get('exports', []) + d.get('reexports', []):
            if ARCH not in part.get('targets', []):
                continue
            strong.update(part.get('symbols', []) + part.get('thread-local-symbols', []))
            weak.update(part.get('weak-symbols', []))
            for c in part.get('objc-classes', []):
                strong.update(('_OBJC_CLASS_$_' + c, '_OBJC_METACLASS_$_' + c))
            strong.update('_OBJC_EHTYPE_$_' + c for c in part.get('objc-eh-types', []))
            strong.update('_OBJC_IVAR_$_' + i for i in part.get('objc-ivars', []))
        for part in d.get('reexported-libraries', []):
            if ARCH not in part.get('targets', []):
                continue
            for name in part['libraries']:
                if name in here:
                    todo.append(here[name])
                elif name not in seen:
                    more = find(name)
                    if more:
                        s, w = symbols(more, find, seen)
                        strong |= s
                        weak |= w
    return {s for s in strong - weak if not s.startswith('$ld$')}, weak


def load(path):
    return list(yaml.load_all(path.read_text(), Loader))


def assembly(strong, weak):
    out = ['.section __DATA,__data']
    for name in sorted(strong | weak):
        out += ['.globl "%s"' % name] + (['.weak_definition "%s"' % name] if name in weak else []) + ['"%s": .quad 0' % name]
    return '\n'.join(out) + '\n'


def self_test():
    text = """--- !tapi-tbd
install-name: /a
reexported-libraries: [{targets: [arm64e-ios], libraries: [/b]}]
exports:
  - {targets: [arm64e-ios], symbols: [_x, '$ld$hide$os9.0$_x'], weak-symbols: [_w], objc-classes: [C]}
  - {targets: [armv7-ios], symbols: [_old]}
--- !tapi-tbd
install-name: /b
exports: [{targets: [arm64e-ios], symbols: [_y]}]
"""
    strong, weak = symbols(list(yaml.load_all(text, Loader)), lambda name: None, set())
    assert strong == {'_x', '_y', '_OBJC_CLASS_$_C', '_OBJC_METACLASS_$_C'} and weak == {'_w'}, (strong, weak)
    print('ok')


def main():
    if sys.argv[1:] == ['--self-test']:
        return self_test()
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('sdk', type=Path)
    p.add_argument('out', type=Path)
    p.add_argument('names', nargs='+')
    p.add_argument('--clang', required=True)
    p.add_argument('--ld', required=True)
    p.add_argument('--ios', default='16.5')
    a = p.parse_args()

    def find(install_name):
        path = a.sdk / install_name.lstrip('/')
        for candidate in (path.with_suffix('.tbd'), Path(str(path) + '.tbd')):
            if candidate.is_file():
                return load(candidate)

    for name in a.names:
        framework = not name.startswith('lib')
        where = Path('System/Library/Frameworks/%s.framework/%s' % (name, name) if framework else 'usr/lib/' + name)
        documents = load(a.sdk / (str(where) + '.tbd'))
        strong, weak = symbols(documents, find, set())
        stub = a.out / (where if framework else Path(str(where) + '.dylib'))
        stub.parent.mkdir(parents=True, exist_ok=True)
        source, obj = Path(str(stub) + '.s'), Path(str(stub) + '.o')
        source.write_text(assembly(strong, weak))
        subprocess.run([a.clang, '-target', 'arm64e-apple-ios' + a.ios, '-c', str(source), '-o', str(obj)], check=True)
        # ld64 links a dylib without libSystem only under this name; the real one goes in afterwards.
        subprocess.run([a.ld, '-dylib', '-arch', 'arm64e', '-platform_version', 'ios', a.ios, a.ios, '-headerpad_max_install_names',
                        '-install_name', '/usr/lib/system/libsystem_kernel.dylib', str(obj), '-o', str(stub)], check=True)
        subprocess.run([str(Path(a.ld).with_name('install_name_tool')), '-id', documents[0]['install-name'], str(stub)], check=True)
        source.unlink()
        obj.unlink()
        print(stub, len(strong) + len(weak))


if __name__ == '__main__':
    main()
