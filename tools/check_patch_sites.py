#!/usr/bin/env python3
"""Check every in-memory patch site of the renderer against the game files, without running the game.

    python tools/check_patch_sites.py --avp2 <AVP2 folder> --ph <Primal Hunt folder>
    python tools/check_patch_sites.py --avp2 ...                (one game is fine)

Each folder needs lithtech.exe; cshell.dll is read from the folder or, if it is only inside a .rez, from a copy
next to the script's arguments (--avp2-cshell / --ph-cshell). The addresses and expected bytes are read from the C
sources in src/compat, so this checks what the renderer will look for. Exit code 0 when every site matches.

Needs: pip install pefile
"""
import argparse, os, re, struct, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
COMPAT = os.path.join(ROOT, 'src', 'compat')

try:
    import pefile
except ImportError:
    sys.exit('needs pefile: pip install pefile')


def src(name):
    return open(os.path.join(COMPAT, name), encoding='utf-8').read()


def c_bytes(text, name):
    m = re.search(r'%s\[[^\]]*\]\s*=\s*\{(.*?)\};' % re.escape(name), text, re.S)
    return bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})\b', m.group(1)))


def c_hex_rows(text, table):
    """The rows of a C table of structs, each a list of hex numbers in order."""
    m = re.search(r'%s\[[^\]]*\]\s*=\s*\{(.*?)\n\};' % re.escape(table), text, re.S)
    rows = []
    for row in re.findall(r'\{([^{}]*(?:\{[^{}]*\}[^{}]*)*)\}', m.group(1)):
        rows.append([int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]+)u?', row)])
    return rows


class Image:
    def __init__(self, path):
        self.path = path
        self.pe = pefile.PE(path, fast_load=True)
        self.base = self.pe.OPTIONAL_HEADER.ImageBase
        self.img = self.pe.get_memory_mapped_image()

    def at(self, va, n):
        o = va - self.base
        return self.img[o:o + n] if 0 <= o and o + n <= len(self.img) else b''

    def f32(self, va):
        b = self.at(va, 4)
        return struct.unpack('<f', b)[0] if len(b) == 4 else None

    def u32(self, va):
        b = self.at(va, 4)
        return struct.unpack('<I', b)[0] if len(b) == 4 else None


results = []


def report(game, what, ok, detail=''):
    results.append(ok)
    print('  %-4s %-58s %s' % ('ok' if ok else 'FAIL', what, detail))


def check_engine(game, ex, exe):
    t = src('timing_fixes.c')
    sig = c_bytes(t, 'k_srv_update_sig_' + ('avp2' if ex == 0 else 'ph'))
    targets = [r[0] for r in c_hex_rows(t, 'k_srv_targets')]
    report(game, 'T1 world tick: CServerMgr::Update signature', exe.at(targets[ex], len(sig)) == sig, hex(targets[ex]))
    sites = c_hex_rows(t, 'k_sites')[ex]
    ftol, calls, gettime, timebase, iat = sites[0], sites[1:7], sites[7], sites[8], sites[9]
    bad = [hex(c) for c in calls if exe.at(c, 1) != b'\xe8' or
           (c + 5 + struct.unpack('<i', exe.at(c + 1, 4))[0]) & 0xFFFFFFFF != ftol]
    report(game, 'T2 animation ms: 6 calls of __ftol', not bad, ', '.join(bad))
    f = exe.at(gettime, 15)
    ok = len(f) == 15 and f[:5] == b'\x83\xec\x08\xff\x15' and struct.unpack('<I', f[5:9])[0] == iat \
        and f[9:11] == b'\x8b\x0d' and struct.unpack('<I', f[11:15])[0] == timebase
    report(game, 'T3 clock: time_GetTime', ok, hex(gettime))
    m = src('mouse_fix.c')
    fadd, rate = c_hex_rows(m, 'k_mouse')[ex]
    c = exe.at(fadd - 14, 27)
    ok = len(c) == 27 and c[14:20] == b'\xd8\x87\xec\x00\x00\x00' and c[20:27] == b'\x75\x5c\xb8\xcd\xcc\xcc\xcc' \
        and c[0:2] == b'\xdb\x05' and struct.unpack('<I', c[2:6])[0] == rate
    report(game, 'mouse look: input_ReadActions smoothing add', ok, hex(fadd))


def check_cshell(game, ex, cs):
    b = cs.base
    # GetScreenPos hook: first 48 bytes with two masked address fields, found anywhere in the module
    s = src('screenpos_hook.c')
    pat = c_bytes(s, 'k_gsp_pat')
    masked = set(range(8, 12)) | set(range(32, 36))
    rx = re.compile(b''.join(b'.' if i in masked else re.escape(bytes([pat[i]])) for i in range(len(pat))), re.S)
    hits = [b + mm.start() for mm in rx.finditer(cs.img)]
    report(game, 'markers: GetScreenPos (one match)', len(hits) == 1, ', '.join(hex(h) for h in hits))
    # GetTickCount import (T3b)
    cs.pe.parse_data_directories()
    imp = any(i.name == b'GetTickCount' for e in getattr(cs.pe, 'DIRECTORY_ENTRY_IMPORT', [])
              if e.dll.lower() == b'kernel32.dll' for i in e.imports)
    report(game, 'game clock: cshell imports GetTickCount', imp)
    # browser safety: the GameSpy SDK's ServerGetStringValue / ServerGetIntValue
    # rows per engine build: AVP2 tries its stock cshell.dll, then the one in the community AVP2P5.REZ
    alt = [0, 2] if ex == 0 else [1]
    def gs_ok(rva, key):
        f = cs.at(b + rva, 18)
        return len(f) == 18 and f[:8] == bytes.fromhex('5356578b7c2414be') and f[12:18] == bytes.fromhex('8bc78a108a1e') \
            and cs.at(struct.unpack('<I', f[8:12])[0], len(key) + 1) == key + b'\0'
    allrows = c_hex_rows(src('browser_safety.c'), 'k_browser')
    rows = next((allrows[i] for i in alt if gs_ok(allrows[i][0], b'hostaddr')), allrows[alt[0]])
    for rva, key in zip(rows, (b'hostaddr', b'ping')):
        report(game, 'browser safety: ServerGet%sValue' % ('String' if key == b'hostaddr' else 'Int'), gs_ok(rva, key), hex(b + rva))
    # M-14 movement and effects
    mvall = c_hex_rows(src('movement_fix.c'), 'k_move')
    def stop_ok(r):
        c = cs.at(b + r[0], 6)
        return len(c) == 6 and c[0] == 0xD8 and c[1] == 0x1D and cs.f32(struct.unpack('<I', c[2:6])[0]) == 9.0
    mv = next((mvall[i] for i in alt if stop_ok(mvall[i])), mvall[alt[0]])
    stop, move, crouch, ladder, ft, bounce, spark = mv
    def site(rva, modrm, want):
        c = cs.at(b + rva, 6)
        return len(c) == 6 and c[0] == 0xD8 and c[1] == modrm and cs.f32(struct.unpack('<I', c[2:6])[0]) == want
    def damp(rva, want):
        c = cs.at(b + rva - 15, 21)
        return site(rva, 0x0D, want) and c[10:15] in (b'\x6a\x00\x52\x8b\xce', b'\x6a\x00\x51\x8b\xce') and c[0:2] == b'\xd8\x2d' \
            and cs.f32(struct.unpack('<I', c[2:6])[0]) == 1.0
    f001 = struct.unpack('<f', struct.pack('<f', 0.01))[0]
    report(game, 'M-14 stop speed (fcomp 9.0)', site(stop, 0x1D, 9.0), hex(b + stop))
    report(game, 'M-14 minimum move (fcomp 0.01)', site(move, 0x1D, f001), hex(b + move))
    report(game, 'M-14 crouch damping (fmul 0.5)', damp(crouch, 0.5), hex(b + crouch))
    report(game, 'M-14 ladder damping (fmul 0.75)', damp(ladder, 0.75), hex(b + ladder))
    c = cs.at(b + bounce, 10)
    report(game, 'M-14 debris rest speed (fld 225 / fdiv)', len(c) == 10 and c[:2] == b'\xd9\x05' and c[6:10] == b'\xd8\xf5\xde\xd9'
           and cs.f32(struct.unpack('<I', c[2:6])[0]) == 225.0, hex(b + bounce))
    c = cs.at(b + spark, 18)
    report(game, 'M-14 fire sparks (rand % 10 + 1 == 1)', len(c) == 18 and c[0] == 0xE8 and
           c[5:18] == bytes.fromhex('99b90a000000f7f94283fa010f'), hex(b + spark))


def check_object(game, ex, ob):
    h = src('host_safety.c')
    m = re.search(r'k_host\[2\]\s*=\s*\{(.*?)\n\};', h, re.S)
    rows = re.findall(r'\{\s*(0x[0-9A-Fa-f]+),.*?\{(.*?)\},\s*(0x[0-9A-Fa-f]+)\s*\}', m.group(1), re.S)
    vt, slots, lts = rows[ex]
    vt = int(vt, 16); slots = [int(x, 16) for x in re.findall(r'0x[0-9A-Fa-f]+', slots)]
    got = [ob.u32(ob.base + vt + 4 * i) for i in range(16)]
    report(game, 'host safety: CGameServerShell vtable (16 slots)', got == [ob.base + x for x in slots], hex(ob.base + vt))
    # g_pLTServer is what the console-command handler loads (mov ecx, [g_pLTServer])
    pat = b'\x8b\x54\x24\x08\x56\x57\x8b\xf9\x8b\x0d' + struct.pack('<I', ob.base + int(lts, 16))
    report(game, 'host safety: g_pLTServer (console-command handler)', ob.img.find(pat) >= 0, hex(ob.base + int(lts, 16)))


def check_ph_fixes(game, modname, img):
    rows = re.findall(r'\{\s*MOD_(CSHELL|OBJECT),\s*(0x[0-9A-Fa-f]+),\s*"([0-9a-f]+)",\s*(\d+),\s*"([0-9a-f]+)",\s*"(\w+)"\s*\}',
                      src('ph_fixes.c'))
    for mod, rva, window, at, patch, what in rows:
        if mod != modname:
            continue
        va = img.base + int(rva, 16)
        report(game, 'Primal Hunt fix: %s' % what, img.at(va, len(window) // 2) == bytes.fromhex(window), hex(va))


def find(folder, *names):
    for n in names:
        for f in os.listdir(folder):
            if f.lower() == n.lower():
                return os.path.join(folder, f)
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--avp2'); ap.add_argument('--ph')
    ap.add_argument('--avp2-cshell'); ap.add_argument('--ph-cshell')
    a = ap.parse_args()
    if not a.avp2 and not a.ph:
        ap.error('give --avp2 and/or --ph')
    for game, ex, folder, cshell in (('AVP2', 0, a.avp2, a.avp2_cshell), ('Primal Hunt', 1, a.ph, a.ph_cshell)):
        if not folder:
            continue
        print(game + ':')
        exe = find(folder, 'lithtech.exe')
        if exe:
            check_engine(game, ex, Image(exe))
        else:
            report(game, 'lithtech.exe found', False, folder)
        ob = find(folder, 'object.lto')
        if ob:
            ob = Image(ob)
            check_object(game, ex, ob)
            if ex == 1:
                check_ph_fixes(game, 'OBJECT', ob)
        else:
            print('  skip object.lto: not in the folder (it is inside AVP2DLL.REZ / the Primal Hunt .rez)')
        cs = cshell or find(folder, 'cshell.dll')
        if cs:
            cs = Image(cs)
            check_cshell(game, ex, cs)
            if ex == 1:
                check_ph_fixes(game, 'CSHELL', cs)
        else:
            print('  skip cshell.dll: not in the folder (it is inside AVP2DLL.REZ; extract it or pass --%s-cshell)'
                  % ('avp2' if ex == 0 else 'ph'))
    n_bad = results.count(False)
    print('%d checks, %d failed' % (len(results), n_bad))
    sys.exit(1 if n_bad else 0)


if __name__ == '__main__':
    main()
