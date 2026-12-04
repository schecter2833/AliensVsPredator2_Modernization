# Roadmap

The guiding rule: **never modify the original game modules or data** (`CShell.DLL`, `Object.LTO`, `.rez` content). Multiplayer servers verify them, and keeping them stock is what lets this project's players join existing 1.0.9.6 servers.

## Two tracks

The project runs on two tracks that share the renderer, launcher and tools:

- **Compatible** (Phases 0-9 below, with 5b): everything runs beside the stock game files, game code is only patched in memory, and multiplayer with stock 1.0.9.6 / Primal Hunt players and servers keeps working. This is what releases ship today.
- **Modern** (the "Modern track" section below): single player first, with our own game code, so new models, animations, mechanics and lighting are not limited by what stock clients must agree on. Multiplayer is left out at first; if the track gains a community, its multiplayer is worked out with that community.

Rendering features (textures, ray-traced lighting, upscaling) only change what each player sees, so they work on both tracks, multiplayer included.

**Long-term goal: a truly modern and modular version of AVP2 and Primal Hunt.** Every part (renderer, input, sound, launcher, server, content loaders) is a separate, replaceable module behind a documented interface, configured from one place, so features can be added, swapped or switched off without touching the others or the original game files.

## Phase 0: Baseline and research
- [x] Inventory the retail binaries (imports, exports, RTTI). See [FINDINGS.md](FINDINGS.md).
- [x] REZ archive reader (`tools/rez.py`)
- [x] Reference install: AVP2 1.0.9.6 + SP/MP map updates + Primal Hunt
- [x] Record SHA-256 hashes of every 1.0.9.6 and Primal Hunt binary ([hashes.md](hashes.md)), so contributors can confirm they're analyzing the same build
- [x] Reverse-engineering setup guide: REA + Ghidra 12.2 ([RE-SETUP.md](RE-SETUP.md))
- [ ] Shared symbol/type exports (names and types only, no decompiled code)
- [x] Identify that Primal Hunt uses its own engine build (see FINDINGS.md)
- [x] Capture the Primal Hunt launcher's `avp2cmds.txt` (exact `-rez` list); retest the Zeta Site load crash
- [x] Fix the Zeta Site load crash (bug in PH `object.lto`, fixed in memory by `src/compat/game_fixes.c`)
- [x] Run Primal Hunt with the D3D11 renderer (model pointer at +0x1FC)
- [x] PH menus: background images fill the screen; 3D character portrait
- [x] PH Zeta Site intro: stretched character heads (repeated vertex weights in the model data; normalised when skinning)
- [ ] Diff the AVP2 vs Primal Hunt engine interfaces (function tables, struct sizes)

## Phase 1: Replacement renderer (`d3d.ren`)
Client-side only, so no effect on multiplayer.
- [x] Map the `RenderDLLSetup` slot table: 38 slots at 0x70–0x104, identical layout in AVP2 and Primal Hunt ([renderer-interface.md](renderer-interface.md))
- [x] Name each slot from behavior; map the init contract (version `0xD5D`), mode record and engine-side fields
- [x] Clean-room header: `src/renderer/render_struct.h`
- [x] Logging proxy renderer (`src/trace/`, `avp2m_trace.ren`) for both games
- [x] Collect trace logs from AVP2 and Primal Hunt; confirm slots 2, 3, 5, 6, 33 ([runtime-findings.md](runtime-findings.md))
- [x] Survive focus loss / alt-tab in fullscreen: the engine's deactivate handling (renderer Term, then exit) is skipped for our borderless fullscreen (`avp2m_keepalive`); make alt-tab painless
- [x] Own window placement in windowed mode (stock engine puts the window mostly off-screen on wide displays); a game resolution larger than the desktop gets a window shrunk to fit
- [x] Reverse `GetSupportedModes` / `FreeModeList` and how the engine enumerates `*.ren`
- [x] **Milestone 1:** Direct3D 11 renderer drawing all 2D (menus, HUD, fonts, fades), with vsync and correct window placement (`src/renderer/d3d11`)
- [x] **Milestone 2:** 3D world in D3D11 (`RenderScene`: world geometry, lightmaps, models, sprites, particles, effects). Playable, including multiplayer; checked against the stock renderer (Steam screenshots, Windows HDR off) on the alien intro cutscene, the alien, marine and predator first levels, and in multiplayer. Done along the way:
  - [x] Brightness matches stock: lights obey FLAG_ONLYLIGHTOBJECTS / FLAG_ONLYLIGHTWORLD, Saturate doubling, stock fog colour curve, the VisBSP leaf polygon set (`avp2m_visbsp 5`)
  - [x] Alien Hunting vision: `InvertHack` and `LMFullBright`, the vignette overlay stretched to widescreen
  - [x] Models with more than 64 pieces (the intro's power loader)
  - [x] Sky as stock: list-order painting with no depth test, back faces culled, sky fog (`SkyFogNearZ`/`FarZ`), sky portals hide what lies behind them
  - [x] Launch: splash screen shown whole at 4:3, cursor free at launch (0.4.0), intro movies skipped (`+NoMovies 1` in the launchers), cursor hidden until the menus
  - Reference: [AVP2-Reconstructed](https://github.com/lemiur/AVP2-Reconstructed) (GPL-2.0) is a byte-matching decompilation of AVP2 1.0.9.6's lithtech.exe with its d3d.ren alongside: the authority for AVP2 engine structures and stock behaviour
  - Reference: [avp2src](https://github.com/nolffan/avp2src) reconstructs the Primal Hunt engine and d3d.ren from source (`src/engine/d3d/ph/`) and has a D3D9 port of the renderer (`src/modern/render/`); its findings are cross-checked against AVP2's d3d.ren before use
  - [ ] Play through more levels of all three campaigns and Primal Hunt looking for anything left (the burst key and its logs make each report quick to diagnose)
- [x] Video playback: DirectDraw stand-ins for the Bink player (`avp2m_video`), checked in game
- [x] **First-person view models with the wider FOV** (`avp2m_vmfov`, in 0.4.0; the launcher sets it). The weapon and hands are drawn with the level's Hor+ field of view, which was never meant for them: at 21:9 they look stretched, pushed outwards or cut off. Fix in the renderer: draw view models (the player-view model objects) with the game's own 4:3 vertical FOV, or a separate configurable view-model FOV, and their own depth range, the way modern engines do. Check the marine, alien and predator weapons, the predator's wrist blades and the alien's claws, at 16:9 and 21:9
- [x] **Aiming and hit registration unchanged.** Checked in game for 0.4.0 (crosshair on the bullet holes, Predator lock-on, markers in widescreen); a multiplayer test against a stock client is still worth doing. Desk check done (runtime-findings.md: "Aiming and target markers in widescreen"): shots are the game's own ray casts, the middle 4:3 of the Hor+ view is the original view, and target markers placed with cshell's `GetScreenPos` are now kept out of the HUD-edge anchoring (hooked in memory, AVP2 and Primal Hunt). Still to confirm in game. Where shots land is decided by the game code (ray casts from the camera in `cshell.dll`/`object.lto`, and by the server in multiplayer), not by the renderer; Hor+ only widens the edges and keeps the centre. To verify: the crosshair sits exactly on the camera's forward ray at 4:3, 16:9 and 21:9 (impact decals and tracers land on it); weapons that use screen-space targeting (predator plasma caster lock-on, smart gun tracking, alien auto-target brackets, zoom) still line up with their targets; the engine's world-to-screen conversions the game uses for those markers match our projection; a multiplayer test against a stock client and server
- [x] Decide how to serve `GetHook("LPDIRECTDRAW")` / `GetHook("BACKBUFFER")`: they are the Bink movie player's (see runtime-findings.md)
- [x] Native widescreen and Hor+ FOV, done in the renderer (`avp2m_widescreen`): the game still picks a 4:3 mode, the game target is made as wide as the window, full-screen 3D scenes fill it with a wider horizontal FOV, and menus/HUD stay 4:3 in the middle
- [x] HUD elements anchored to the screen edges in widescreen (`avp2m_hudedges`): 2D blits after a full-screen scene are grouped into elements (glyph runs from one surface on one line) and moved to the left/right edge when they sit in the outer part of the 4:3 screen; full-screen overlays stretch to the full width. Checked with the Primal Hunt corporate and predator HUDs
- [x] Primal Hunt predator `exp1s1` "white sky": it was 310 texture-less blocker surfaces (surface flags 0x01000160, texture handle 0) drawn white in front of the sky. They are now skipped (`avp2m_untextured 1` draws them). Other tested levels have 0-5 such surfaces
- [x] Arbitrary resolutions: native desktop resolution (tested 3440x1440), menus zoomed from their 640x480 page, Hor+ level FOV, square-pixel menu scenes
- [ ] High refresh rates
- [x] Draw only what's visible (the level's PVS), tested in both games for 0.4.0 (`avp2m_pvs 1`, still off by default): today every VisBSP leaf polygon is drawn every frame; stock's visibility would cut the GPU work and remove the need for special cases like the sky-portal depth pass. First version written (`avp2m_pvs 1`, off by default, AVP2 and Primal Hunt): calls the engine's own vis query from the camera each frame and draws the visible triangles indexed; to be tested in game
- [x] Correct HUD/menu scaling at 21:9 (3440x1440 with the AVP2 master server patch); 16:9 still to check
- [x] Borderless fullscreen with aspect-correct scaling; window centered correctly on wide displays
- [ ] Gamma that doesn't change the desktop; smoother alt-tab

## Phase 1b: Modern graphics and mod support
Our renderer owns every pixel, so graphics upgrades can live there without touching game files (multiplayer stays compatible).
- [x] Texture replacement: load high-res PNG/DDS overrides from a `mods/textures/` folder, keyed by the original texture name, with the stock texture as fallback
- [x] Menus drawn at screen resolution instead of a stretched 640x480 page (`avp2m_menuss`); menu fonts and other 2D art upscaled, matched by content (`mods\\surfaces`, `avp2m_surfdump`, `UPSCALE_MENUS.bat`)
- [x] Starfields (menu backdrops and level skies) rebuilt with sharp stars after upscaling (`avp2m_textures stars`, part of `pack`; reference `tools/textures/sharpen_stars.py`)
- [ ] Mod load order: several mod folders stacked, later folders win
- [ ] Shader-based lighting: per-pixel lightmap filtering, gamma-correct blending, optional bloom and tonemapping
- [ ] Anti-aliasing (MSAA, plus an optional post-process AA), anisotropic filtering, and supersampling
- [x] Normal and specular map support for replacement textures (generated normal maps, sheen; see M1)
- [ ] User shader hooks (a ReShade-style post-process chain, loaded from files)
- [ ] Model replacement (higher-poly models) once the model format is mapped
- [ ] Config file for all of the above, plus an in-game toggle

## HDR lighting
The renderer is set up so lighting can grow past the original 0–255 range without clipping.
- [x] HDR scene target: with `avp2m_hdr 1` the 3D scene renders into a 16-bit float target and is tone mapped (ACES or Reinhard, with exposure) before the HUD, which stays untouched.
- [ ] Linear-space lighting: convert textures and light values to linear before shading (the game's art is authored in display/gamma space).
- [ ] Overbright light sources: let lightmaps, the light grid and dynamic lights exceed 1.0 (muzzle flashes, flares, fires) instead of clamping.
- [ ] Bloom from the bright parts of the HDR image, and eye adaptation (auto exposure) for dark corridors versus bright outdoor areas.
- [ ] HDR display output (scRGB / HDR10 swap chain) on monitors that support it.
- [ ] Per-pixel dynamic lights with normal maps from texture packs.

## Rust
New components get written in Rust where it fits; the existing C renderer gets ported once its 3D contract is stable.
- Every engine boundary is a plain C ABI (`RenderDLLSetup`, cdecl slot tables), so a Rust `cdylib` built for `i686-pc-windows-gnu` or `-msvc` can replace any C component one at a time.
- Order:
  1. Tools that run outside the game (log/trace analysis, a protocol dissector helper, test harnesses): standalone, no 32-bit constraint. (A master server was planned here, but the community already runs one; see Phase 2.)
  2. Renderer: port `avp2m_d3d11.c` to Rust (`windows` crate for D3D11) after Milestone 2. Today it's one ~1,500-line file, so the port is cheap. Porting it now would mean doing the 3D reverse engineering twice.
  3. Hook layer and dedicated server: Rust from the start.
- The clean-room header (`render_struct.h`) becomes a `#[repr(C)]` module with the same size checks.
- Builds go through CI (GitHub Actions on Windows), since the 32-bit Windows toolchains are what the game needs.

## Phase 2: Engine hook layer
An injected DLL that patches `lithtech.exe` at runtime. The files on disk are never touched.
- [x] Frame limiter: the stock engine runs uncapped (2000+ fps in menus, ~900 fps in game). Done in the renderer: `avp2m_maxfps` (high-resolution waitable timer; holds 60 exactly with vsync off)
- [x] Frame-time / physics fix for high FPS (movement, jumping and wall-walking break above ~60 FPS), tested in both games for 0.4.0, including AVP2 with the community AVP2P5.REZ
  - [x] World runs fast above 100 FPS: server tick gate in memory (`avp2m_worldtick`), AVP2 1.0.9.6 and Primal Hunt (same function and fields in both builds; Primal Hunt's to be checked in game)
  - [x] Animation time truncated to whole milliseconds (M-11: the fraction carried at the 5 client sites and once per server tick, `avp2m_animms`) and the engine clock from the performance counter (M-12: `time_GetTime`, `avp2m_qpcclock`), in memory for AVP2 and Primal Hunt; to be checked in game. The game's own menu clock (`CWinUtil::GetTime`, GetTickCount) is still to do
  - [x] Per-frame amounts in the game code: movement stop threshold, minimum move, crouch/ladder damping (avp2src M-14), in memory in cshell.dll, AVP2 and PH (`avp2m_movefix`, off until tested)
  - [x] M-14 remainder: debris bounce stop, fire spark chance (same cvar)
- [x] Raw mouse input / acceleration: not needed. The engine already reads DirectInput deltas (no Windows pointer acceleration) and pins the Windows cursor to the window centre every frame, so menus and mouselook work in scaled fullscreen. Cursor calls are hooked and logged (`src/compat/cursor_hooks.c`); game-mode-sized `ClipCursor` rectangles would be mapped to the shown image
- [x] `avp2m_quitafter N`: closes the game N seconds after the first frame, and `avp2m_shotevery N` saves the game image every N seconds to `avp2m_shots\`, for unattended test runs (start a level directly with `+runworld worlds\exp\exh1s1`)
- [ ] Controller support (XInput / SDL)
- [ ] **Master server: use the community one.** AvP Unknown already runs a master server for both games through their Master Server Patch (v2.4 for AVP2, v1.1 for Primal Hunt), which swaps in a modified client shell and server. Writing a second master would split the small player base, so the goal here is compatibility: test our renderer and fixes with the patch installed, and document the setup. (The stock 1.0.9.6 server code still heartbeats `master%i.gamespy.com` and answers GameSpy status queries; the original browser used Sierra's WON directory servers.)
- [ ] NAT-friendly hosting notes and port documentation

## Phase 3: Networking documentation
- [ ] Document the LithTech Talon client/server protocol from packet captures against stock 1.0.9.6
- [ ] Document the file-verification handshake added in 1.0.9.6
- [ ] Wireshark dissector (Lua) for the protocol
- [ ] Compatibility test harness: a stock client against our server, and our client against a stock server

### Retail bugs (from avp2src's list, see [retail-bugs-triage.md](retail-bugs-triage.md))
- [x] Server browser: cut server names and texts to their buffers (a malicious server can run code on anyone who opens the list): `avp2m_browsersafety`, tested for 0.4.0 in both games and with AVP2P5.REZ
- [x] Listen-server safety: only the host runs console commands and triggers; kick clients the server refused; terminate client names (`avp2m_hostsafety`, tested for 0.4.0; dedicated servers still to do)
- [x] Predator vision with the sky off: our renderer always draws the sky (it doesn't read `DrawSky`), so the stale-frame bug can't happen. Check the look in the game
- [x] Primal Hunt one-instruction gameplay fixes: recoil offset, cloaked weapon alpha, fog volume colour, carried turrets (`avp2m_phfixes`, tested for 0.4.0). The tentacle bug is not in our PHObject.lto

## Phase 4: Open engine reimplementation
- [ ] **First step: a standalone engine build from AVP2-Reconstructed.** [lemiur/AVP2-Reconstructed](https://github.com/lemiur/AVP2-Reconstructed) (GPL-2.0-or-later, compatible with this project's GPL-3.0) has source for all of AVP2 1.0.9.6's `lithtech.exe`, code and data. Done offline (see [phase4-build-notes.md](phase4-build-notes.md), `tools/phase4`): all 146 units compile and link with zig's clang, no VC6, with the retail exe's imports. That build uses the GNU C++ ABI, whose vtables don't match the stock game modules' (virtual destructors), so it can't run the game. Next: the same build with Visual Studio 2022 Build Tools (Microsoft ABI) on the user's PC, then the menu, a level, saves and multiplayer against stock servers. Check whether multiplayer servers verify the engine executable (the 1.0.9.6 file check covers the game modules). A working build becomes the base for engine fixes in source (high-frame-rate physics, launcher integration, later 64-bit)
- [ ] Replacement `server.dll` (dedicated server) that hosts stock clients
- [ ] Replacement `lithtech.exe` that loads stock `CShell.DLL` / `Object.LTO` through the original interfaces
- [ ] Sound backend in place of Miles (`mss32.dll`), e.g. OpenAL Soft
- [ ] Linux dedicated server (the original 1.0.9.6 Linux server is a useful reference)
- [ ] 64-bit builds would need the game modules reimplemented too, so they're out of scope until much later

## Phase 5: Unified front end
One place to start everything, for both games.
- [x] **One main menu for both campaigns** (0.4.0, experimental). Primal Hunt's engine and game code turned out to run AVP2's levels, so one running game does hold both: Primal Hunt's single-player menu gets AVP2's Marine, Predator and Alien campaigns in a second column, with their menu models and chapter lists (`avp2m_unified`, patched in memory). The launcher builds `avp2m_merge` (merged mission list, AVP2's drone menu model) from the player's own installs at every start.
- [ ] Unified game, next: a full playthrough of each AVP2 campaign inside Primal Hunt (saves, chapter unlocks, the end of each campaign), AVP2's own difficulty and training options, and AVP2's multiplayer maps from the same menu.
- [ ] **Multiplayer for both games from one menu.** A server browser in the same launcher that reads the community master server for both games, shows AVP2 and Primal Hunt servers side by side, and starts the matching game to join (the two games' servers aren't cross-compatible). Hosting from the same menu.
- [ ] Shared settings (resolution, graphics, controls) applied to both games.

## Phase 5b: Linux and Steam Deck (through Proton / Wine)
The games are 32-bit Windows programs, so on Linux they run under Wine or Steam's Proton. Proton's DXVK turns Direct3D 11 into Vulkan and handles it well, so the renderer itself should mostly work; what is Windows-only is around it. Mid-roadmap, well before the Modern track's native build, because Steam Deck and Linux players can use it right away.
- [ ] Test both games with our renderer under Proton (Steam) and plain Wine + DXVK: menus, levels, video, multiplayer against stock servers; record what breaks
- [ ] Launcher: find the games in Wine prefixes / Steam's compatdata, paths without drive-letter assumptions, a working desktop shortcut
- [ ] Helper scripts in portable form (the `.bat` files as shell scripts too, or one cross-platform tool), Real-ESRGAN's Linux build for the texture and menu upscalers
- [ ] Steam Deck: controller layout (with the controller support of Phase 2), 1280x800 and 16:10 menus and HUD, performance presets
- [ ] A Linux / Steam Deck section in the player guide

## Phase 6: Level creation tools
- [ ] Document the original toolchain (the AVP2 SDK's DEdit and the level compile steps) and get it running on modern Windows.
- [ ] Modern pipeline: edit levels in Blender (or a dedicated editor) and compile to the game's `.DAT` format. Existing community tools to build on: DAT importers for Blender and the DAT to LTA converter (see [references.md](references.md)).
- [ ] Live preview of a level in our renderer while editing, with the same lighting as in game.
- [ ] Custom levels load as mods (Phase 1b mod folders), multiplayer maps included.

## Phase 7: Upscaling and modern image quality
Builds on the D3D11 renderer.
- [x] **AMD FSR 1** (spatial upscaling, EASU + RCAS sharpening): `avp2m_fsr`, `avp2m_sharpen`, in 0.4.0.
- [ ] **Temporal upscaling and anti-aliasing: FSR 2/3, DLSS, DLAA, XeSS.** These need depth, per-pixel motion vectors and camera jitter from the renderer. Our renderer owns every transform, so it can produce them. Constraints to check: NVIDIA's DLSS SDK ships 64-bit libraries only (AVP2 is a 32-bit game), so DLSS/DLAA likely needs either an out-of-process 64-bit presenter or the 64-bit engine of Phase 4. FSR 2/3 is open source and can be built for 32-bit.
- [ ] Frame generation, after temporal upscaling works.

## Phase 8: Path-traced relighting (RTX Remix style)
- [ ] **RTX Remix compatibility mode.** Remix only hooks Direct3D 9 fixed-function games (32-bit ones through its bridge), so a D3D11 renderer can't be remixed directly. Option: a second renderer module that draws through D3D9 fixed function for Remix to capture (avp2src's D3D9 port shows the shape), giving Remix's relighting, material replacement and path tracing with Remix's own tools.
- [ ] **Own ray-traced lighting** in our renderer as an alternative: ray-traced shadows, global illumination and reflections from the level geometry and its lights. Needs Direct3D 12 / DXR or Vulkan ray tracing, and possibly the 64-bit engine.
- [ ] Physically based materials (normal, roughness, emissive) from texture packs, shared with Phase 1b.

## Phase 9: Model swaps (e.g. Aliens vs. Predator 2010)
- [ ] Model replacement loader (Phase 1b) that accepts modern formats (glTF/FBX) with higher-poly meshes and PBR materials.
- [ ] Skeleton retargeting: map a replacement model's bones to the AVP2 skeleton so the game's own animations drive it (the AVP2 2010 characters use a different rig and animation set).
- [ ] Per-character swap profiles (marine, alien, predator, NPCs, weapons) as mods.
- [ ] Import straight from a player's own AVP 2010 install (Rebellion's Asura engine). Starting points: [Trololp/AVP2010ModelViewer](https://github.com/Trololp/AVP2010ModelViewer) and [Trololp/AVP2010MapViewer](https://github.com/Trololp/AVP2010MapViewer) read the game's files; community Asura extraction scripts exist (ModDB). Fan rips (e.g. The Models Resource) are fine for private prototyping but are not used or linked by the project.
- [ ] Legal note: AVP 2010 assets belong to Rebellion/SEGA. The project ships only the loader and conversion tools; players extract assets from a copy they own.

## Modern track: our own game code, single player first
A diverging edition for single player and modding, built on the same renderer and tools. It may change game code and data formats freely; it never ships the games' own files (players bring their installs, as for the Compatible track).

Reference for the later steps (suggested by the project owner): Monolith's own later LithTech generation,
Jupiter EX (F.E.A.R., Condemned: Criminal Origins, Condemned 2: Bloodshot), shows where the engine family
went: a Direct3D 9 renderer with per-pixel lighting, normal and specular maps and dynamic shadows. It is a
rebuilt engine rather than a later Talon (AVP2's engine is a branch of LithTech 2.2), so its value here is
as a design and look reference (materials, light, how characters sit in their scenes), and F.E.A.R.'s
public modding tools show its content formats; no code is taken from it.

### M0: Foundation
- [ ] Decide the code base for game logic: in-memory patches at first (as today), then the client shell and server objects rebuilt from source. Before shipping modified game code built from Monolith's AVP2 SDK, check what its licence allows next to GPL-3.0; the reconstruction projects (AVP2-Reconstructed, avp2src) are the other route.
- [ ] Its own launcher mode and save folder, so it never mixes with a stock install or the Compatible track.
- [ ] One mod format: a folder (or archive) with a manifest listing textures, models, animations, levels and code changes, loaded in a set order; a mod manager in the launcher.
- [ ] **Portability rule from the start:** new engine and game code talks to the operating system and the GPU only through thin layers (windowing/input/files/sound behind one platform interface, rendering behind one graphics interface with a Vulkan-capable path), so the native Linux build of M5 is a port of those layers, not a rewrite.

### M1: Content pipeline (textures, models, animations)
- [x] Texture replacement (`mods\textures`) and texture tools: extract the games' textures, AI-upscale them on the player's own GPU (`UPSCALE_TEXTURES.bat`, Real-ESRGAN x4plus) — shared with the Compatible track
- [x] Normal maps and sheen, generated from the upscaled textures by `avp2m_textures pack` (BC-compressed, per kind: human skin, creatures, level) or supplied by mods as `_n` files; per-pixel lighting from the models' real lights and the lightmap's slope; wet sheen for aliens, metal and skin split for predators; `avp2m_normals`, `avp2m_gloss`, End toggles
- [ ] Model extraction from `.abc` to glTF (Blender), with skeletons, weights, sockets and animations
- [ ] Model replacement loader: glTF meshes on the original skeletons, so every existing animation plays on a new model
- [ ] Animation replacement under the same names (better motion, same timing contract with the game code)
- [ ] New skeletons with retargeting (for example AVP 2010-style rigs), then brand-new animations, called from our game code
- [x] GPU smoothing of stock models (D3D11 tessellation, PN triangles, `avp2m_smooth`, Home), welded across a model's pieces, as a no-content improvement
- [x] Displacement on smoothed models from height maps made from the upscaled skins (`<skin>_h.dds`, `avp2m_displace`, Page Up), seam-aware so no cracks open

### M2: Ray-traced lighting
AVP2 levels are 10,000-40,000 triangles, so rays can be traced in D3D11 compute shaders on any modern GPU, in the current 32-bit game; hardware ray tracing (DXR) needs Direct3D 12 (to be confirmed for a 32-bit process) or the 64-bit engine.
- [ ] Ray-tracing core: a BVH of the level geometry (built at level load) and of the frame's models (refit each frame), traversed in compute shaders
- [ ] Ray-traced shadows from dynamic lights (muzzle flashes, flares, fires, the Predator's plasma)
- [ ] Ray-traced ambient occlusion
- [ ] One bounce of indirect light, with lightmaps and emissive textures as sources; the level's static light objects read from the world file
- [ ] Reflections on wet floors, metal and glass
- [ ] Denoising and temporal accumulation (needs motion vectors, shared with temporal upscaling in Phase 7)
- [ ] Direct3D 12 / DXR path for RTX-class GPUs

### M3: Gameplay and engine
- [ ] New moves, weapons and mechanics in our game code (with the new animations of M1)
- [ ] The rebuilt engine of Phase 4 as this track's base: frame-rate-independent physics in source, 64-bit later
- [ ] Level editing with the modern pipeline of Phase 6, levels as mods

### M4: Multiplayer, with the community
- [ ] Once the track has players: its own server list and master, mod sets downloaded by the launcher from the server, and netcode work on the rebuilt engine

### M5: Native Linux build (last)
- [ ] Linux versions of the platform and graphics layers (Vulkan renderer, SDL or similar for windows, input and sound), 64-bit, built and tested in CI next to Windows
- [ ] Native Linux packages (and a native Steam Deck build), reading the player's own game files as on Windows

## Non-goals (for now)
- Rewriting the game logic in `CShell` / `Object.LTO` on the Compatible track (it would break multiplayer verification); the Modern track may
- Redistributing or modifying any game assets
- Shipping texture packs ourselves (we provide the loader; packs come from the community)
