# Phase 4: building the engine from AVP2-Reconstructed (first probe)

Goal: our own `lithtech.exe`, built from the AVP2-Reconstructed source, so engine fixes become source changes
instead of in-memory patches. This note records how far we got without Visual C++ 6 (2026-12-01).

## What AVP2-Reconstructed is today

- A byte-matching decompilation: 4,558 of 4,774 engine functions match the original. The rest are 41 "stubs"
  (written, behave the same, but don't match byte for byte), compiler-generated funclets, and two inline copies.
  So **every real engine function has source**.
- Its build is not a standalone game. The relink check (`tools/build.py gate`) takes the matched objects and
  fills everything else, **including all the data sections** (initialised globals, vtables, string tables),
  from the original exe's bytes. Its README says a standalone link of the source alone exists only as an
  unpublished experiment, which found layout bugs (globals that must be adjacent, members that were wrongly
  separate globals).
- It needs the LithTech 2.2 "Talon" SDK and lithshared headers, which are not in the repository. avp2src's
  `src/LT2` has them.
- The renderer (`d3d.ren`) is only 53% matched, but we replace it with ours anyway.

## Probe: modern clang (zig) instead of VC6

`tools/phase4/try_build.sh <AVP2-Reconstructed> <avp2src>` compiles every engine unit with zig's clang
(`pip install ziglang`; target x86-windows-gnu, libc++ and the mingw-w64 headers, which include DirectX 8
headers) and lists the symbols that nothing defines. The only source change is in a copy of the SDK:
`strip_fnptr_defaults.py` removes default arguments from function-pointer members (5 headers), a VC6 extension
clang rejects.

Result:

- **130 of 146 engine units compile** to objects unchanged.
- 16 fail. The causes are ordinary VC6-era C++, each a small fix:
  - `min`/`max` taken from `windows.h` macros;
  - missing `typename`; old two-phase lookup (`CBaseList::CBaseList` used as a type, members of a dependent
    base used unqualified);
  - looser exception specifications on overrides;
  - `char_traits<unsigned char>` (VC6's library had it);
  - two units with `__try`/`__except` (the crash handler), which mingw targets compile only with care. They
    could be dropped or replaced by a vectored handler.
- **413 undefined symbols** across the 130 objects:
  - 171 Windows imports (resolved by the import libraries);
  - the C runtime;
  - DirectX GUIDs (`dxguid`);
  - Miles (`AIL_*`; our OpenMiles replacement provides them), WON;
  - the `df_*` file-tree functions, from the lithshared rez code in the failing units;
  - functions of the 16 failing units (`sm_*`, `cm_*`, `CClientMgr::*`, `CServerMgr::*`);
  - **engine globals** (`g_ClientGlob`, `g_DLinkBank`, counters, ...). These are the data the repository
    has not reconstructed. Their definitions, initial values and adjacency must be written. This is the real work.

## Conclusion and next steps

VC6 is **not** required for a working (non-byte-matching) build. A modern compiler takes nearly all of the
source as it is. VC6 matters only to keep matching the original byte for byte, which we don't need. Since
2026-12-01 zig is enough here.

The large task is the data: defining every global the code uses, with the original's initial values and the
layout constraints the README lists. Then link, run under the game's data, and compare behaviour against the
retail exe (the world-speed and timing measurements we already have are a good regression check).

Order:
1. Fix the 16 units (a fork or patch set kept in our repo; nothing pushed upstream without asking).
2. Link and turn the undefined list into a definitions file: import libs, CRT, our OpenMiles, stubs for WON
   (GameSpy/OpenSpy replaces it), then the globals.
3. Fill the globals' initial values from the original exe's data sections (addresses are in the repository's
   `// GLOBAL:` annotations and symbol tables).
4. First boot to the menu; then a level; then multiplayer against a retail client.

Primal Hunt's engine is a different build (avp2src is its source). Reconstructed covers AVP2 1.0.9.6 only.
