#!/usr/bin/env python3
"""C/C++ linkage of the production executable's own sources.

Compiles the sources of the `sons_of_sparta` target with the production flags and links the objects (the libraries stay
unresolved, the result is never run). No reference may be lost because the two sides disagree about linkage: a C++ unit that
declares a C function without `extern "C"` asks for `_Z...name...`, which a C object never defines, and the other way round.

--self-test proves the check itself: a header without its `extern "C"` guard is rejected, the real one accepted.
"""
import argparse
import concurrent.futures
import os
import re
import subprocess
import sys

parser = argparse.ArgumentParser()
parser.add_argument('--root', required=True)
parser.add_argument('--work', required=True)
parser.add_argument('--cc', required=True)
parser.add_argument('--cxx', required=True)
parser.add_argument('--nm', required=True)
parser.add_argument('--platform', choices=('windows', 'posix'), required=True)
parser.add_argument('--target', default='')
parser.add_argument('--cxx-std', default='gnu++20')
parser.add_argument('--werror', action='store_true', help='compile C with the production -Werror')
parser.add_argument('--include', action='append', default=[], help='extra include directory')
parser.add_argument('--only', nargs='*', default=[], help='sources to check instead of the executable target')
parser.add_argument('--self-test', action='store_true')
args = parser.parse_args()

root = os.path.abspath(args.root)
work = os.path.abspath(args.work)
failures = 0


def fail(text):
    global failures
    failures += 1
    print(f'  [fail] {text}')


def ok(text):
    print(f'  [ok]   {text}')


def run(command):
    result = subprocess.run(command, capture_output=True, text=True, errors='replace')
    return result.returncode, (result.stdout + result.stderr)


def target_sources():
    text = open(os.path.join(root, 'CMakeLists.txt'), encoding='utf-8').read()
    block = re.search(r'set\(SOS_RUNTIME_SOURCES\s+(.*?)\)', text, re.S)
    if not block:
        sys.exit('SOS_RUNTIME_SOURCES not found in CMakeLists.txt')
    files = block.group(1).split()
    if args.platform == 'windows':
        platform = re.search(r'if \(WIN32\).*?set\(SOS_PLATFORM_SOURCES\s+(.*?)\)', text, re.S)
    else:
        platform = re.search(r'else\(\)\s*set\(SOS_PLATFORM_SOURCES\s+(.*?)\)', text, re.S)
    if not platform:
        sys.exit('SOS_PLATFORM_SOURCES not found in CMakeLists.txt')
    files += [f for f in platform.group(1).split() if not f.endswith('.rc')]
    return ['src/loader.c'] + files


def library_sources():
    """The static libraries the executable links: the online client and the launcher (launcher/CMakeLists.txt)."""
    text = open(os.path.join(root, 'launcher', 'CMakeLists.txt'), encoding='utf-8').read()
    files = []
    for library in ('sos_launcher_core', 'sos_launcher'):
        block = re.search(r'add_library\(' + library + r' STATIC\s+(.*?)\)', text, re.S)
        if not block:
            sys.exit(f'{library} not found in launcher/CMakeLists.txt')
        files += [os.path.join(root, 'launcher', f.replace('${PROJECT_SOURCE_DIR}/', '../').replace('${CMAKE_CURRENT_SOURCE_DIR}/', ''))
                  for f in block.group(1).split()[0:] if f.endswith(('.c', '.cpp')) and 'third_party/miniz' not in f]
    extra = ['crypto_win.cpp', '../src/net/websocket_win.cpp'] if args.platform == 'windows' else \
            ['crypto_openssl.cpp', '../src/net/websocket_posix.cpp']
    files += [os.path.join(root, 'launcher', f) for f in extra]
    online = os.path.join(root, 'src', 'online')
    skipped = 'websocket_posix.cpp' if args.platform == 'windows' else 'websocket_win.cpp'
    files += [os.path.join(online, f) for f in sorted(os.listdir(online)) if f.endswith('.cpp') and f != skipped]
    return list(dict.fromkeys(os.path.normpath(f) for f in files))


def flags(language, includes):
    common = ['-O0', '-DSOS_PORT_VERSION="0.0.0"']
    if args.target:
        common += [f'--target={args.target}']
    if args.platform == 'windows':
        common += ['-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN', '-D_WIN32_WINNT=0x0A00', '-DNTDDI_VERSION=0x0A000007']
    else:
        common += ['-pthread']
    fonts = os.path.join(root, 'third_party', 'fonts').replace(os.sep, '/')
    common += [f'-DSOS_NOTO_SANS_PATH="{fonts}/NotoSans-Regular.ttf"',
               f'-DSOS_NOTO_SANS_TC_PATH="{fonts}/NotoSansTC-Regular.otf"']
    common += [f'-I{path}' for path in includes]
    if language == 'c':
        return common + ['-std=c11' if args.platform == 'windows' else '-std=gnu11', '-Wall', '-Wextra'] + (['-Werror'] if args.werror else [])
    return common + [f'-std={args.cxx_std}']


def compile_all(sources, includes, out_dir):
    os.makedirs(out_dir, exist_ok=True)

    def one(source):
        language = 'c' if source.endswith('.c') else 'c++'
        compiler = args.cc if language == 'c' else args.cxx
        stem = re.sub(r'[\\/]', '_', os.path.relpath(source, root) if source.startswith(root) else source)
        obj = os.path.join(out_dir, stem + '.o')
        code, text = run([compiler] + flags(language, includes) + ['-c', source, '-o', obj])
        return source, obj, code, text

    with concurrent.futures.ThreadPoolExecutor(max_workers=min(4, os.cpu_count() or 4)) as pool:
        results = list(pool.map(one, sources))
    objects = []
    for source, obj, code, text in results:
        if code != 0:
            fail(f'{os.path.relpath(source, root) if source.startswith(root) else source} does not compile as the production target compiles it\n{text.strip()}')
        else:
            objects.append(obj)
    return objects


SYMBOL_LINE = re.compile(r'^\s*(?:[0-9a-fA-F]{8,16}\s+)?([A-Za-z])\s+(.*)$')


def symbols(path):
    """(raw name, demangled name, type letter) of every symbol of an object; both listings keep the object's order."""
    _, raw = run([args.nm, '-p', path])
    _, nice = run([args.nm, '-p', '-C', path])
    out = []
    for r, d in zip(raw.splitlines(), nice.splitlines()):
        a, b = SYMBOL_LINE.match(r), SYMBOL_LINE.match(d)
        if a and b:
            out.append((a.group(2), b.group(2), a.group(1)))
    return out


def base_name(demangled):
    """The name of a global function or variable: no namespace, class or template."""
    match = re.match(r'^([A-Za-z_]\w*)(\(|$)', demangled)
    return match.group(1) if match else None


def linkage_problems(objects, label):
    linked = os.path.join(work, label.replace(' ', '_') + ('.exe' if args.platform == 'windows' else '.out'))
    lenient = '-Wl,/force:unresolved' if args.platform == 'windows' else '-Wl,--unresolved-symbols=ignore-all'
    code, text = run([args.cxx] + (['--target=' + args.target] if args.target else []) +
                     (['-pthread'] if args.platform == 'posix' else []) + [lenient, '-o', linked] + objects)
    if code != 0:
        return [f'the objects do not link\n{text.strip()}']
    c_defined, cxx_defined, referenced = set(), set(), set()
    for obj in objects:
        for raw, demangled, kind in symbols(obj):
            if kind == 'U':
                referenced.add((raw, demangled))
            elif kind in 'TDBRSVWC':
                if not raw.startswith('_Z'):
                    c_defined.add(raw)
                elif base_name(demangled):
                    cxx_defined.add(base_name(demangled))
    mismatched = set()
    for raw, demangled in referenced:
        if raw.startswith('_Z'):
            name = base_name(demangled)
            if name and name in c_defined:
                mismatched.add(f'{demangled} is declared with C++ linkage, but the definition `{name}` is a C function')
        elif raw in cxx_defined and raw not in c_defined:
            mismatched.add(f'{raw} is declared as a C function, but its only definition has C++ linkage')
    return sorted(mismatched)


def check_objects(objects, label):
    problems = linkage_problems(objects, label)
    for line in problems:
        fail(f'{label}: {line}')
    if not problems:
        ok(f'{label}: {len(objects)} objects link and no reference is lost to a C/C++ linkage mismatch')


def production():
    includes = [os.path.join(root, d) for d in ('src', 'launcher')]
    for extra in ('gpu/shim', 'third_party/trg-launcher/include', 'gpu/third_party/imgui', 'gpu/third_party/miniz',
                  'third_party/LibAtrac9/C/src', 'gpu/third_party/magic_enum/include'):
        if os.path.isdir(os.path.join(root, extra)):
            includes.append(os.path.join(root, extra))
    includes += args.include
    sources = [os.path.join(root, s) for s in args.only] if args.only else \
        list(dict.fromkeys(os.path.normpath(os.path.join(root, s)) for s in target_sources() + library_sources()))
    objects = compile_all(sources, includes, os.path.join(work, 'objects'))
    if failures == 0:
        check_objects(objects, 'executable sources')


def self_test():
    shipped = os.path.join(root, 'src', 'sos_skip_dialogue.h')
    text = open(shipped, encoding='utf-8').read()
    unguarded = re.sub(r'#ifdef __cplusplus\s*extern "C" \{\s*#endif', '', text)
    unguarded = re.sub(r'#ifdef __cplusplus\s*\}\s*#endif', '', unguarded)
    if unguarded == text:
        fail('self-test: sos_skip_dialogue.h has no extern "C" guard to remove')
        return
    consumer = '#include "sos_skip_dialogue.h"\nunsigned consume() { return sos_skip_dialogue_uses(); }\n'
    for name, header, expect_problem in (('guarded', text, False), ('unguarded', unguarded, True)):
        folder = os.path.join(work, 'self_' + name)
        os.makedirs(folder, exist_ok=True)
        open(os.path.join(folder, 'sos_skip_dialogue.h'), 'w', encoding='utf-8').write(header)
        open(os.path.join(folder, 'consumer.cpp'), 'w', encoding='utf-8').write(consumer)
        src = os.path.join(root, 'src')
        c_obj = compile_all([os.path.join(src, 'sos_skip_dialogue.c')], [src], os.path.join(folder, 'c'))
        cpp_obj = compile_all([os.path.join(folder, 'consumer.cpp')], [folder, src], os.path.join(folder, 'cpp'))
        if len(c_obj) != 1 or len(cpp_obj) != 1:
            return
        problems = linkage_problems(c_obj + cpp_obj, name)
        if bool(problems) == expect_problem:
            ok(f'self-test: the {name} header is ' + ('rejected: ' + problems[0] if expect_problem else 'accepted'))
        else:
            fail(f'self-test: the {name} header was not ' + ('rejected' if expect_problem else 'accepted'))


os.makedirs(work, exist_ok=True)
(self_test if args.self_test else production)()
if failures:
    print(f'linkage: {failures} failure(s)')
    sys.exit(1)
print('linkage: ok')
