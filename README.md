# AliensVsPredator2_Modernization

A community project to modernize **Aliens versus Predator 2** (Monolith, 2001) and its expansion **Primal Hunt** (Third Law, 2002) for current PCs. We do this by reverse-engineering and replacing the LithTech Talon engine one piece at a time, without breaking compatibility with the existing 1.0.9.6 multiplayer community.

> **Status: playable test builds.** Our own Direct3D 11 renderer (`avp2m_d3d11.ren`) runs the AVP2 and Primal Hunt campaigns. It draws levels with lightmaps and animated lights, characters and weapons, sprites, particles, dynamic lights and the sky. It has also been checked level by level against the original renderer with automated screenshot sweeps. It's still a test build: please report anything that looks different from the original. See [src/renderer/d3d11](src/renderer/d3d11/README.md), [runtime findings](docs/runtime-findings.md), [docs/ROADMAP.md](docs/ROADMAP.md) and [docs/FINDINGS.md](docs/FINDINGS.md).

### What you get today

- **Widescreen (Hor+):** on a 16:9 or 21:9 monitor the 3D view fills the screen with a wider field of view. Menus stay 4:3, and the HUD moves out to the screen edges.
- **Borderless fullscreen and windowed mode** at your desktop resolution, with smooth alt-tab.
- **Frame rate cap** (`avp2m_maxfps`) in addition to vsync.
- **Fixes:**
  - The Primal Hunt Zeta Site crash (a bug in the game code, patched in memory).
  - Stretched heads in Primal Hunt cutscenes (a bug in the model data).
  - Invisible helper brushes that the original engine never drew (water volumes, occluders).
  - See-through surfaces (grates, mist) drawn solid.
- **Nothing on disk is modified:** the game's own files stay stock, so multiplayer servers see an unmodified game.

## Trying it

1. Install AVP2 (patched to 1.0.9.6) and, if you want, Primal Hunt. Keep a copy of the folder if you like to experiment.
2. Copy `avp2m_d3d11.ren` next to `lithtech.exe` in the game folder.
3. Start the game with `+RenderDll avp2m_d3d11.ren` added to the command line, or set `"RENDERDLL" "avp2m_d3d11.ren"` in `autoexec.cfg`. Note that the engine writes command-line settings back to `autoexec.cfg` when it exits.
4. Settings are console variables (open the console in game, or add `+name value` to the command line). The full list is in [src/renderer/d3d11/README.md](src/renderer/d3d11/README.md). The ones most people want are `avp2m_widescreen`, `avp2m_hudedges`, `avp2m_maxfps` and `avp2m_vsync`.
5. To go back to the original renderer, remove the `RenderDll` setting (the engine falls back to `d3d.ren`).

For online play, install the community [Master Server Patch](https://www.avpunknown.com) from AvP Unknown first. It's what lists servers since the official master went offline.

## Goals

- Run well on Windows 10/11 with modern GPUs: native widescreen, high resolutions and refresh rates, stable alt-tab.
- Fix long-standing engine problems: physics that break at high frame rates, mouse look, and input.
- **Keep multiplayer working.** Stay wire-compatible with stock 1.0.9.6 clients and servers, and work with the community master server (AvP Unknown's Master Server Patch) that replaced the dead official one.
- Support both **AVP2** and **Primal Hunt**.
- Long term: an open replacement for the engine (`lithtech.exe` / `server.dll`) that loads the original game modules, plus a Linux dedicated server.

## How it works

AVP2 is modular. The game logic lives in `CShell.DLL` (client) and `Object.LTO` (server/gameplay), packed inside `AVP2DLL.REZ`. These talk to the engine through small function-table interfaces. The renderer is a separate DLL (`d3d.ren`, Direct3D 7) with only three exports.

That means we can replace the **engine side** a component at a time and leave the original game modules untouched. Multiplayer servers verify those modules and the game data, so leaving them alone is what keeps online play working.

## You need your own copy of the game

This repository contains **no game files**: no executables, DLLs, `.rez` archives, maps, textures or sounds. You need a legitimately owned copy of AVP2 (and Primal Hunt, if you want it), patched to **1.0.9.6**.

## Repository layout

| Path | Contents |
|---|---|
| `tools/` | Research utilities (REZ extractor, PE inventory, REA renderer-slot comparison) |
| `src/renderer/` | Renderer interface header (`render_struct.h`) |
| `src/renderer/d3d11/` | `avp2m_d3d11.ren`: the Direct3D 11 renderer |
| `src/trace/` | `avp2m_trace.ren`: logging proxy renderer for both games |
| `tests/` | Self-tests (fake engine + fake renderer) |
| `cmake/` | MinGW-w64 i686 toolchain file |
| `src/compat/` | In-memory game fixes and cursor hooks, used by the renderer |
| `src/hooks/` | Engine fix and hook layer (planned) |
| `docs/` | Roadmap, findings, file-format notes |

## Building

```sh
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-i686.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Everything builds as 32-bit Windows binaries, since the game is 32-bit. See [src/trace/README.md](src/trace/README.md) for testing the trace renderer.

## Tools

```sh
pip install pefile
python tools/rez.py "C:/Games/AVP2/AVP2DLL.REZ"            # list contents
python tools/rez.py "C:/Games/AVP2/AVP2DLL.REZ" extracted/  # extract (git-ignored)
python tools/pe_inventory.py lithtech.exe d3d.ren server.dll
```

## Reverse engineering

We use [REA](https://reverseengineeranything.org) with Ghidra 12.2. See [docs/RE-SETUP.md](docs/RE-SETUP.md).

## Contributing

Help is welcome, especially from people who know reverse engineering, Direct3D/Vulkan, the LithTech engine, or the AVP2 multiplayer protocol. Please read [CONTRIBUTING.md](CONTRIBUTING.md) first. It has rules about game files and decompiled code that protect the project.

## License

GPL-3.0. See [LICENSE](LICENSE).

*Aliens vs. Predator 2 is a trademark of its respective owners. This project is not affiliated with or endorsed by Monolith Productions, Fox Interactive, Sierra, Disney or Warner Bros.*
