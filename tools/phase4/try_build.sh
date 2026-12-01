#!/bin/bash
# Phase 4 probe: how far a modern compiler (zig's clang, pip install ziglang) gets with AVP2-Reconstructed's
# engine source, without Visual C++ 6. Not a game build: it compiles each engine unit to an object and lists
# the symbols nothing defines. See docs/phase4-build-notes.md.
#
#   try_build.sh <AVP2-Reconstructed checkout> <avp2src checkout> [work dir]
set -u
RECON=$(realpath "$1"); AVP2SRC=$(realpath "$2"); W=${3:-/tmp/avp2m_phase4}
HERE=$(dirname "$(realpath "$0")")
rm -rf "$W"; mkdir -p "$W/build/proj" "$W/build/jupiter" "$W/obj"
# The sources include the SDK as ../../build/proj/LT2 and DirectX as ../../jupiter/dx9inc, relative to an
# include path two levels below the source root (tools/vc6cl_wt.bat), so lay the tree out the same way.
cp -r "$RECON" "$W/repo"; rm -rf "$W/repo/progress"
cp -r "$AVP2SRC/src/LT2" "$W/build/proj/LT2"
ZIGLIB=$(python3 -c "import ziglang,os;print(os.path.dirname(ziglang.__file__))")/lib
ln -s "$ZIGLIB/libc/include/any-windows-any" "$W/build/jupiter/dx9inc"
python3 "$HERE/strip_fnptr_defaults.py" "$W/build/proj/LT2"
python3 "$HERE/fixups.py" "$W" || exit 1
COMPAT="$HERE/compat"
L="$W/build/proj/LT2"
cd "$W/repo"
find src -name '*.cpp' -not -path 'src/d3dren/*' | sort > "$W/units.txt"
compile() {
  f="$1"; o="$W/obj/$(echo "$f" | tr / _)"
  force=$(python3 -c "import sys; sys.path.insert(0,'$HERE'); import fixups; print(fixups.FORCE.get('$f',''))" 2>/dev/null)
  [ -n "$force" ] && force="-include $force"
  python3 -m ziglang c++ -target x86-windows-gnu -std=gnu++98 -fms-extensions -fdelayed-template-parsing -fasm-blocks \
    -w -O1 -c -o "$o.o" -DWIN32 -DNDEBUG -D_MT -I"$COMPAT" $force -Iinclude -I"$(dirname "$f")" -I"$L/sdk/inc" -I"$L" \
    -I"$L/lithshared/incs" -I"$L/lithshared/stdlith" -I"$L/lithshared/lith" -I"$L/lithshared/wonapi" \
    -I"$L/lithshared/controlfilemgr" "$f" > "$o.err" 2>&1 && echo "ok $f" || echo "FAIL $f"
}
export -f compile; export W L COMPAT HERE
xargs -P 4 -I{} bash -c 'compile {}' < "$W/units.txt" | sort > "$W/result.txt"
echo "compiled: $(grep -c '^ok' "$W/result.txt") of $(wc -l < "$W/units.txt") engine units"
grep '^FAIL' "$W/result.txt"
llvm-nm --defined-only -g "$W"/obj/*.o 2>/dev/null | awk '{print $3}' | sort -u > "$W/defined.txt"
llvm-nm -u "$W"/obj/*.o 2>/dev/null | awk '{print $2}' | sort -u | comm -13 "$W/defined.txt" - > "$W/undefined.txt"
echo "undefined symbols: $(wc -l < "$W/undefined.txt") ($(grep -c '^__imp_' "$W/undefined.txt") Windows imports), list in $W/undefined.txt"
python3 "$HERE/link.py" "$W" "$RECON"
