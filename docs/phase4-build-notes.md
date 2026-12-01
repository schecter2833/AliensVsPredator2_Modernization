# Phase 4: building the engine from AVP2-Reconstructed

Goal: our own `lithtech.exe`, built from the AVP2-Reconstructed source, so engine fixes become source changes
instead of in-memory patches. This records how far we got without the user's PC (2026-12-01).

## What AVP2-Reconstructed is

- A byte-matching decompilation of AVP2 1.0.9.6's `lithtech.exe`. 4,558 of 4,774 functions match the original;
  the rest are 41 "stubs" (written, behave the same, not byte-identical), compiler-generated funclets and two
  inline copies. **Every real engine function has source, and so does the data:** its `tools/source_link.py`
  links the exe from source alone ("No byte of the retail image's code or data is read"), with VC6.
- It needs the LithTech 2.2 "Talon" SDK and lithshared headers, which are not in the repository. avp2src's
  `src/LT2` has them.
- The renderer (`d3d.ren`) is only 53% matched, but we replace it with ours anyway.

## Result: the whole engine compiles and links with a modern compiler

`tools/phase4/try_build.sh <AVP2-Reconstructed> <avp2src>` uses zig's clang (`pip install ziglang`; target
x86-windows-gnu, libc++, mingw-w64 headers and import libraries).

- **All 146 engine units compile** and **link into a `lithtech.exe`** (1.6 MB).
- Its imports are the retail exe's: the same 89 Miles functions by their decorated names, plus dinput, wsock32,
  winmm, ole32, user32, gdi32 and kernel32. The C runtime is the system's UCRT instead of a static LIBCMT.
- It follows `source_link.py`: link order from `config/units.csv`; the 31 functions the original linker folded
  together (`config/icf_aliases.csv`) become jumps to the function they were folded into; an import library for
  `mss32.dll` is made from the Miles calls.

Changes needed, all in copies made by the script (`fixups.py`, `compat/`):

- **VC6-era C++ that clang rejects (8 exact text fixes):**
  - a constructor called as a statement;
  - missing `typename` and `this->`;
  - `throw()` on two exception destructors;
  - a literal passed by non-const reference;
  - `fgets(...) > 0`;
  - a `const char *` passed to `WriteString`.
- **Default arguments in function-pointer members:** removed from 5 SDK headers (`strip_fnptr_defaults.py`).
- **Monolith's prebuilt libraries:** the SDK headers ask the linker for them by path (34 headers). Their code is
  in the engine source, so the requests are dropped.
- **Headers forced into single units:**
  - min/max macros;
  - `windows.h` for one unit;
  - `char_traits<unsigned char>` for WON's byte strings;
  - `__try`/`__except` turned off in the crash handler and WinMain. This changes behaviour: no crash report.
- **Stand-ins:**
  - WON authentication (WON shut down in 2004; its prebuilt objects aren't available) always fails;
  - three TCHAR imports that mingw's headers declare but no runtime exports.
- **Not yet:** the resources (`config/lithtech.rc`). They need the icon and console font from the retail exe.

VC6 is not needed for any of this.

## The blocker: the C++ ABI

This build can't run the game, and that's not a missing piece of source. The stock game modules (`cshell.dll`,
`object.lto`, both games) were built with Microsoft's compiler and call the engine through C++ interfaces with
virtual functions:

- `ILTClient`, `ILTServer` and `ILTCommon`;
- `ILTStream`;
- `IClientShell` and `IServerShell`;
- `BaseClass`.

All of them have a **virtual destructor**. Microsoft's ABI gives a virtual destructor one vtable slot; the GNU
(Itanium) ABI that mingw uses gives it two. Every function after the destructor sits one slot further down, so a
game module would call the wrong engine function. The `this` convention and struct layouts agree; the vtables
don't.

To run with the stock game modules, the engine must be compiled for the Microsoft ABI (`i686-pc-windows-msvc`).
That needs Microsoft's C/C++ runtime and the Windows SDK, which can't be downloaded here (the sandbox blocks
Microsoft's servers).

These two compilers can produce the Microsoft ABI:

- **Visual Studio 2022 Build Tools.** Free; it has `cl` and `clang-cl`. This is the practical route.
  - It installs with a UAC prompt, so the user does it.
  - The fixes above carry over: modern MSVC also rejects these VC6-isms. The forced headers become `/FI`.
  - The link is `source_link.py`'s, with the new toolset.
- **VC6 SP5 with the Processor Pack.** This is AVP2-Reconstructed's own toolchain, and it is the only one that
  gives a byte-identical exe. That only matters for their matching work.

## Next steps

1. On the user's PC: install Visual Studio 2022 Build Tools (C++ workload, x86). Port `try_build.sh` to a
   `build_msvc.bat` that uses `cl` or `clang-cl`.
2. Build, then run AVP2 with it in the test copy, as `lithtech_src.exe` next to the retail exe:
   - the menu;
   - a level;
   - a save and load;
   - multiplayer against a retail client.

   Compare against the retail exe with the measurements we already have: world speed, timings, and the renderer
   log. Our renderer's in-memory engine patches won't recognise this exe and stay off, as intended.
3. Then move the fixes from in-memory patches into the source: the world tick (M-10), animation milliseconds
   (M-11) and the clock (M-12).

Primal Hunt's engine is a different build (avp2src reconstructs it). AVP2-Reconstructed covers AVP2 1.0.9.6
only.
