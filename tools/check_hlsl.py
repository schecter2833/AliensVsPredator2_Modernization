#!/usr/bin/env python3
"""Compile-check the renderer's embedded HLSL offline.

The D3D11 renderer compiles its shaders at run time (D3DCompile), so a typo only
shows up in the game. This script pulls every `static const char k_hlsl*[]`
string out of avp2m_d3d11.c, finds each entry point the C code compiles from it,
and runs glslangValidator's HLSL front end on each (apt install glslang-tools).
glslang is not fxc: it accepts some things fxc rejects and the reverse, but it
catches syntax errors, unknown names and type mismatches.

Usage: tools/check_hlsl.py [path/to/avp2m_d3d11.c]
"""
import os
import re
import subprocess
import sys
import tempfile

src_path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    os.path.dirname(__file__), '..', 'src', 'renderer', 'd3d11', 'avp2m_d3d11.c')
s = open(src_path, encoding='utf-8', errors='replace').read()

blobs = {}
for m in re.finditer(r'static const char (k_hlsl\w*)\[\] =', s):
    end = s.index(';\n', m.end())
    parts = re.findall(r'"((?:[^"\\]|\\.)*)"', s[m.end():end])
    blobs[m.group(1)] = ''.join(parts).encode().decode('unicode_escape')

entries = set(re.findall(r'compile\((k_hlsl\w*),[^;]*?NULL, NULL, "(\w+)", "(\w+)"', s))
# entry points compiled from a table of names, e.g. the glow's { "ps_pre", "ps_down", "ps_up" }
for m in re.finditer(r'compile\((k_hlsl\w*),[^;]*?NULL, NULL, (\w+)\[k\], "(\w+)"', s):
    t = re.search(r'\b' + m.group(2) + r'\[\d*\] = \{([^}]*)\}', s[:m.start()][-2000:])
    if t:
        for name in re.findall(r'"(\w+)"', t.group(1)):
            entries.add((m.group(1), name, m.group(3)))
entries = sorted(entries)
if not entries:
    sys.exit('no compile() calls found')

failed = 0
with tempfile.TemporaryDirectory() as d:
    for blob, entry, profile in entries:
        f = os.path.join(d, blob + '.hlsl')
        with open(f, 'w') as fh:
            fh.write(blobs[blob])
        stage = 'vert' if profile.startswith('vs') else 'frag'
        r = subprocess.run(['glslangValidator', '-D', '-V', '-S', stage, '-e', entry, f,
                            '-o', os.path.join(d, 'out.spv')], capture_output=True, text=True)
        errs = [l for l in (r.stdout + r.stderr).splitlines() if 'ERROR' in l]
        print('%-10s %-8s %s' % (blob, entry, 'ok' if r.returncode == 0 else 'FAILED'))
        for l in errs:
            print('    ' + l)
        failed += r.returncode != 0
sys.exit(1 if failed else 0)
