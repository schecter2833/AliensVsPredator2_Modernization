"""Link the objects of try_build.sh into lithtech.exe with zig (lld, mingw-w64, libc++).

Mirrors AVP2-Reconstructed's tools/source_link.py (its VC6 source-only link):
  * the units in the original's link order (config/units.csv; units without a row by file name), so data that the
    engine reads as one block stays adjacent;
  * config/icf_aliases.csv: methods the original linker folded into an identical one that the source defines once.
    Its names are MSVC-mangled; ours are Itanium (mingw), so each is matched by class and method name and becomes
    a --defsym alias;
  * an import library for mss32.dll made from the Miles functions our objects call;
  * the Win32 and DirectX 8 import libraries of mingw-w64 (dinput, dxguid).
  * compat/won_stubs.cpp in place of the prebuilt WONAPI objects (WON is gone), compat/tchar_imports.c.
Not yet: config/lithtech.rc (icon and console font).

The result uses the GNU C++ ABI (mingw), not Microsoft's: its engine interfaces don't match the stock game
modules' (see docs/phase4-build-notes.md), so it is a proof that the source is complete, not a game exe.

    link.py <work dir> <AVP2-Reconstructed checkout>
"""
import csv, os, re, subprocess, sys

W, RECON = sys.argv[1], sys.argv[2]
HERE = os.path.dirname(os.path.abspath(__file__))
OBJ = os.path.join(W, 'obj')
ZIG = [sys.executable, '-m', 'ziglang']


def run(cmd, **kw):
    p = subprocess.run(cmd, capture_output=True, text=True, **kw)
    return p.returncode, p.stdout + p.stderr


def nm(paths, flag):
    rc, out = run(['llvm-nm', flag, '--no-sort'] + paths)
    syms = set()
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 2 and not line.endswith(':'):
            syms.add(parts[-1])
    return syms


def demangle(names):
    rc, out = run(['llvm-cxxfilt', '--strip-underscore'], input='\n'.join(names))
    return dict(zip(names, out.splitlines()))


def ordered_objects():
    units = {}
    for o in os.listdir(OBJ):
        if o.endswith('.o') and o.startswith('src_'):
            units[o[4:-6].replace('_', '/')] = os.path.join(OBJ, o)   # src_a_b.cpp.o -> a/b (approximate)
    names = {os.path.relpath(p, OBJ)[4:-6]: p for p in units.values()}
    with open(os.path.join(RECON, 'config', 'units.csv'), newline='') as f:
        rank = [r['unit'] for r in csv.DictReader(f)]
    out, seen = [], set()
    for u in rank:
        key = u.replace('/', '_')
        if key in names and key not in seen:
            out.append(names[key]); seen.add(key)
    rest = sorted(k for k in names if k not in seen)
    for k in rest:   # units with no code row go before the first ranked unit whose base name sorts after theirs
        base = k.split('_')[-1].lower()
        at = next((i for i, p in enumerate(out) if os.path.basename(p)[4:-6].split('_')[-1].lower() > base), len(out))
        out.insert(at, names[k])
    return out


def icf_aliases(objs):
    defined = nm(objs, '--defined-only')
    undefined = nm(objs, '-u') - defined
    dd, du = demangle(sorted(defined)), demangle(sorted(undefined))
    def key(dem):   # "Class::Method(" -> ("Class", "Method")
        m = re.match(r'([\w:]+)::(\w+)\(', dem)
        return (m.group(1), m.group(2)) if m else None
    by_key = {}
    for s, d in dd.items():
        k = key(d)
        if k: by_key.setdefault(k, []).append(s)
    want = {}
    for s, d in du.items():
        k = key(d)
        if k: want.setdefault(k, []).append(s)
    defs = []
    with open(os.path.join(RECON, 'config', 'icf_aliases.csv'), newline='') as f:
        rows = [r for r in csv.reader(l for l in f if not l.startswith('#'))][1:]
    for name, into, _ in rows:
        a = re.match(r'\?(\w+)@(\w+)@@', name); b = re.match(r'\?(\w+)@(\w+)@@', into)
        if not a or not b: continue
        src = want.get((a.group(2), a.group(1)), [])
        dst = by_key.get((b.group(2), b.group(1)), [])
        if len(src) == 1 and len(dst) == 1:
            defs.append((src[0], dst[0]))
    return defs


def mss32_implib(objs):
    """An import library for the Miles functions (stdcall, _AIL_x@n) our objects call."""
    names = sorted(set(re.sub(r'^__imp_', '', s) for s in nm(objs, '-u') if re.match(r'(__imp_)?_AIL_\w+@\d+$', s)))
    d = os.path.join(W, 'link'); os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, 'mss32.def'), 'w') as f:
        # mss32.dll exports the decorated names (_AIL_x@n), as retail lithtech.exe imports them
        f.write('LIBRARY mss32.dll\nEXPORTS\n' + ''.join('  %s == %s\n' % (n[1:], n) for n in names))
    lib = os.path.join(d, 'libmss32.a')
    rc, out = run(ZIG + ['dlltool', '-d', os.path.join(d, 'mss32.def'), '-l', lib, '-m', 'i386'])
    if rc: sys.exit('dlltool: ' + out)
    return lib


def main():
    objs = ordered_objects()
    stubs = os.path.join(W, 'link', 'won_stubs.o')
    os.makedirs(os.path.dirname(stubs), exist_ok=True)
    L = os.path.join(W, 'build', 'proj', 'LT2')
    rc, out = run(ZIG + ['c++', '-target', 'x86-windows-gnu', '-std=gnu++98', '-w', '-O1', '-c', '-o', stubs,
                         '-I' + os.path.join(HERE, 'compat'), '-include', 'avp2m_char_traits.h',
                         '-I' + os.path.join(L, 'lithshared', 'wonapi'), '-I' + os.path.join(L, 'lithshared', 'wonapi', 'WONAuth'),
                         os.path.join(HERE, 'compat', 'won_stubs.cpp')])
    if rc: sys.exit('won_stubs: ' + out)
    tchar = os.path.join(W, 'link', 'tchar_imports.o')
    rc, out = run(ZIG + ['cc', '-target', 'x86-windows-gnu', '-w', '-O1', '-c', '-o', tchar,
                         os.path.join(HERE, 'compat', 'tchar_imports.c')])
    if rc: sys.exit('tchar_imports: ' + out)
    aliases = icf_aliases(objs)
    # zig's lld driver takes no --defsym: each folded name becomes a jump to the function it was folded into
    # (same arguments, same calling convention)
    asm = os.path.join(W, 'link', 'icf_aliases.s')
    with open(asm, 'w') as f:
        f.write('.text\n' + ''.join('.globl %s\n%s:\n  jmp %s\n' % (a, a, b) for a, b in aliases))
    alias_obj = asm[:-2] + '.o'
    rc, out = run(ZIG + ['cc', '-target', 'x86-windows-gnu', '-c', '-o', alias_obj, asm])
    if rc: sys.exit('aliases: ' + out)
    mss = mss32_implib(objs)
    exe = os.path.join(W, 'lithtech.exe')
    cmd = ZIG + ['c++', '-target', 'x86-windows-gnu', '-mwindows', '-o', exe] + objs + [stubs, tchar, alias_obj, mss] + \
        ['-lkernel32', '-luser32', '-lgdi32', '-ladvapi32', '-lwinmm', '-lole32', '-luuid', '-lwsock32',
         '-ldinput', '-ldxguid', '-Wl,--image-base=0x400000']
    rc, out = run(cmd)
    print('ICF aliases:', len(aliases), ' Miles imports:', open(os.path.join(W, 'link', 'mss32.def')).read().count(' == '))
    errs = [l for l in out.splitlines() if 'undefined symbol' in l]
    if rc:
        print('link failed: %d undefined symbols' % len(errs))
        for l in errs[:60]: print('  ' + l.split('undefined symbol:')[-1].strip())
        other = [l for l in out.splitlines() if 'error' in l and 'undefined symbol' not in l]
        for l in other[:20]: print('  ' + l)
        sys.exit(1)
    print('linked', exe, os.path.getsize(exe), 'bytes')


main()
