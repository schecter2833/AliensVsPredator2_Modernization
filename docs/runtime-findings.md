# Runtime findings (trace renderer)

First live runs of `avp2m_trace.ren` on Windows 11 (2560×1080 display), 2026-11-26. Builds as in [hashes.md](hashes.md). Trimmed logs are in [traces/](traces/).

## Test setup

- **AVP2 1.0.9.6:** test copy of the install, started with
  `lithtech.exe -rez AVP2.REZ -rez SOUNDS.REZ -rez ALIEN.REZ -rez MARINE.REZ -rez PREDATOR.REZ -rez MULTI.REZ -rez AVP2L.REZ -rez AVP2DLL.REZ -rez AVP2P.REZ -rez AVP2P1.REZ -rez AVP2SP.REZ +windowed 1`
  and `"RENDERDLL" "avp2m_trace.ren"` in `autoexec.cfg`.
- **Primal Hunt:** engine files copied; data from both installs via absolute `-rez` paths (AVP2's `AVP2/SOUNDS/ALIEN/MARINE/PREDATOR.REZ`, then PH's `AVP2X/MULTI/AVP2P/AVP2P1/AVP2L/AVP2DLL/DIALOGUE.REZ`). The official PH launcher instead writes an `avp2cmds.txt` and runs `lithtech.exe -cmdfile avp2cmds.txt`. Its exact contents still need capturing (see the crash below).
- Self-test (`tests/trace`) passes on the same machine: all 38 slots pass arguments and return values through unchanged, including 64-bit returns.

## Results

| | AVP2 1.0.9.6 | Primal Hunt |
|---|---|---|
| Proxy loads, stock renderer chained | ✅ | ✅ |
| Init accepted (version `0xD5D`) | ✅ | ✅ |
| Render struct address | `0x004E4888` (matches static analysis) | `0x004F5A48` |
| Menus render | ✅ | ✅ |
| In-game 3D (cutscene + gameplay) | ✅ Marine "Unwelcome Guests" | ❌ crashed on level load, **same crash with the stock renderer** |
| Clean quit (Term + unload) | ✅ | n/a |

## What the traces confirmed

**Per-frame sequence** (both games):

```
Clear(rect*, flags, color)
Start3D
  RenderScene(SceneDesc*)            (in-game; PH also in its 3D menus)
  StartOptimized2D
    BlitToScreen(BlitRequest*) ...   (HUD, menus, text)
  EndOptimized2D
End3D
SwapBuffers(flags = 1)
```

`IsIn3D` is checked roughly 5 times per frame.

**Slots confirmed by runtime behavior:**
- **2/3 BindTexture/UnbindTexture:** always paired (e.g. 972/972).
- **5/6 CreateContext/DeleteContext:** called at level start and end. The handle returned by Create is the one passed to Delete.
- **33 BlitToScreen:** carries all 2D drawing. It was called **24 million times in one AVP2 session** and 230 million times while PH idled in its menu for about 55 minutes.
- **23 GetScreenFormat, 36 ReadConsoleVariables:** once, right after Init.
- **24–29 surface functions:** surfaces are created at load time. Lock/Unlock happen per frame during cutscenes, about 395k times, which points to software-drawn surfaces such as video or subtitles.

**Not called in normal play so far:** 4, 13, 15, 17, 19, 22, 30–32, 34, 35. These need the console, the screenshot key, or special paths.

## Important behaviors for a replacement renderer

1. **The game asks the renderer for raw DirectDraw objects.** `GetHook("LPDIRECTDRAW")` and `GetHook("BACKBUFFER")` are called from `lithtech.exe` at `0x401E73`/`0x401EA7`/`0x402366`. In one AVP2 session that happened about 240k times, so per frame during some phase. A D3D11 renderer has to either provide a DirectDraw-compatible object, or find out which feature uses these (probably video playback) and handle it another way.
2. **Every focus loss fully unloads the renderer.** On alt-tab or a click elsewhere, the engine calls `Term`, does `FreeLibrary` on the `.ren`, then reloads it with `RenderDLLSetup` + `Init` when focus returns. This happened 5 times in one session. A new renderer must survive repeated load/unload cycles, and this is where the classic AVP2 alt-tab problems come from.
3. **No frame limiter.** Menus ran at about 2,000+ fps and gameplay at about 900 fps. A frame limiter, or a fix for the physics at high frame rates, belongs in the hook layer (Phase 2).
4. **Windowed placement bug.** In windowed mode on a 2560×1080 display, the engine centers the window horizontally but places it at y≈929, mostly off-screen, and moves it back there every time it regains focus. A replacement renderer, or the hook layer, should own window placement.

## Fixed: Primal Hunt crash on "Zeta Site" load

**Not a test-setup problem.** The official launcher's command file (captured from
`%LOCALAPPDATA%\VirtualStore\Program Files (x86)\Aliens versus Predator 2 - Primal Hunt\avp2cmds.txt`,
since Windows redirects the launcher's write there) uses this order:

```
-rez <AVP2>\AVP2.rez -rez <AVP2>\sounds.rez -rez <AVP2>\Alien.rez -rez <AVP2>\Marine.rez
-rez <AVP2>\Predator.rez -rez <AVP2>\Multi.rez -rez multi.rez -rez AVP2dll.rez -rez AVP2l.rez
-rez dialogue.rez -rez avp2p.rez -rez avp2p1.rez -rez avp2x.rez -rez custom
+DisableMusic 0 +DisableSound 0 +EnableTripBuf 1 +DisableHardwareCursor 0 ++PerformanceConfig .DefaultLow
```

With exactly that order (`test-ph/run_official_order.bat`) Zeta Site still crashed the same way, with the
stock renderer.

**Cause:** a bug in Primal Hunt's `object.lto` (function at RVA `0xD5620`, a damage-effect update). It reads
a flag from the character attribute table (entries of `0x7D8` bytes) using the object's character index.
For objects that are neither `CCharacter` nor `BodyProp` that index is **-1**, so it reads `0x2B0` bytes
*before* the table. The faulting instruction is `mov ecx, [eax + ecx*8 + 0x528]` with the index already
multiplied by 251, hence `ECX = 0xFFFFFF05`. The table is a large allocation that starts 8 bytes into a
page (`EAX = ...F008`); on current Windows the page in front of it isn't mapped, so the stray read faults.
On the heap of the time there was readable memory there and the bug went unnoticed.

**Fix:** `src/compat/game_fixes.c`, applied in memory by both of our renderer DLLs (files on disk stay
stock, so multiplayer file checks are unaffected). A background watcher finds the loaded module by its
exact original bytes and rewrites the 49 bytes at RVA `0xD56F3` to treat a negative index as "flag not
set". Confirmed: with the trace renderer (stock rendering) the fix is logged as applied and Zeta Site loads
and plays. Lessons from getting there: the watcher must not use Toolhelp snapshots (deadlocked during
renderer Init), must not start before the first frame, and must check memory is readable before comparing
bytes (a fault on its thread silently ends the process).

Side note: the official launcher starts the real game fullscreen at 640×480, which works on this machine.

## Primal Hunt: stretched heads in the Zeta Site intro (fixed in the D3D11 renderer)

In the Zeta Site intro cutscene several characters show long thin spikes from the head, and Dunya's
hair is pulled up into a spike. The stock renderer shows exactly the same thing, so it is not something
we introduced, but the cause turned out to be in the model data, and the renderer is where it can be fixed.

A vertex-weight dump of the loaded models found that some Primal Hunt models list the same bone weight
several times. In `dunya.abc`, piece 23 (the head and hair) has 149 vertices whose weights are the head
node (6) repeated five or six times at 1.0 each, and one vertex has eleven copies. `merc4.abc` and the
other mercenaries have a few vertices with doubled pairs (node 3 at 0.5 + 0.5 + node 24 at 0.5 + 0.5).
Skinning is a plain weighted sum of each weight's node-space position, so a vertex with six copies ends up
six times as far from its bone: the spike. The menu shows the same model at a pose where this is hidden.

The D3D11 renderer now divides by the weight total when it is not 1 (cvar `avp2m_skinnorm`, default 1),
and accepts up to 32 weights per vertex instead of 8. With that, Dunya and the others look normal in the
same cutscene frames. The stock renderer keeps the spikes.

Elsewhere at the start of Zeta Site (menus, mission screen, cutscene rooms, the bunker entrance) the
D3D11 renderer matches the stock one.

## Widescreen (Hor+) and the frame limiter

The game's video menu only lists 4:3 modes, so in borderless fullscreen on a wide monitor the picture
used to be pillarboxed. The D3D11 renderer now makes its game target as wide as the window
(`avp2m_widescreen`, default on). For example, 640×480 on a 2560×1080 monitor becomes a 1138×480 target.
- **3D:** scenes that cover the whole game screen are drawn across the full width. The game's horizontal FOV is widened so the vertical FOV is unchanged (Hor+), sky pass included.
- **2D:** everything 2D (menus, HUD, subtitles, LockScreen, partial clears) and scenes in a sub-rectangle (menu portraits) keep the game's 4:3 coordinates, shifted into the middle.
- **Results:** tested in the Primal Hunt Zeta Site intro and first area. Characters and the level look correctly proportioned, and objects at the far edges (the dropship, crates) are drawn, so the engine doesn't cull to a 4:3 view.
- **Known limits:**
  - The HUD stays in the middle 4:3 area.
  - Full-screen 2D overlays (fades, tints) cover only that area.
  - In borderless fullscreen, mouse clicks from the remote test tool didn't reach the menus (keyboard works). This needs a check with a real mouse.

The frame limiter (`avp2m_maxfps`) waits on a high-resolution waitable timer before Present and spins the last
half millisecond. With `avp2m_vsync 0` and `avp2m_maxfps 60`, the logged average was 60 fps in every 10-second window.

## Multiplayer master server and mouse input (static findings)

- **Master server:** `object.lto` (the game server code) contains a GameSpy query responder (`\status\`, `\players\`, `\rules\`, `\secure\`/`\validate\`) and heartbeats to `master%i.gamespy.com`. It also carries WONAPI with a `DirectoryServer` client, Sierra's own server directory. Both services are long gone. The AvP Unknown community's Master Server Patch replaces the client shell and server to use their master, and we aim to stay compatible with it rather than run another one.
- **Mouse:** neither `lithtech.exe` nor `cshell.dll` imports `GetCursorPos`, and the engine's window procedure (0x4034D0 in AVP2 `lithtech.exe`) handles no mouse messages. The device setup at 0x43F2D4 uses cooperative level 5 (exclusive | foreground) for one device type and 6 (non-exclusive | foreground) for the others.
- **Cursor hook run (Primal Hunt, borderless 2560×1080):** the renderer now hooks the game modules' `ClipCursor`, `SetCursorPos`, `ShowCursor` and `SetCursor` imports (`src/compat/cursor_hooks.c`) and logs them. The engine calls `SetCursorPos` to the window centre (1280,540) **every frame** and never calls `ClipCursor`.
  - The Windows cursor is pinned in the middle. The menu cursor is the game's own, moved only by DirectInput deltas and drawn by the game.
  - With a real mouse, clicks land where the drawn cursor is, whatever the window size.
  - Remote-control tools that "click at x,y" can't work, because they move the Windows cursor to an absolute spot. Test automation has to drive the menus with the keyboard, or with relative moves away from the window centre.
  - DirectInput deltas aren't affected by Windows pointer acceleration, so no separate raw-input layer is needed for that.

## Widescreen HUD and unattended test runs

- **Level IDs:** Primal Hunt levels live in `Worlds\exp\`: `exh*` corporate (Dunya, `exh1s1` is Zeta Site), `exa*` alien, `exp*` predator. `+runworld worlds\exp\exh1s1` on the command line starts straight into a level, so a test can run without touching the menus. Combine it with `avp2m_shotevery` and `avp2m_quitafter`.
- **How the HUD reaches the screen:** all HUD drawing arrives as `BlitToScreen` calls from surfaces, text as one blit per glyph. In a widescreen frame, the renderer queues the blits that come after the full-screen scene and draws them at the next point where order matters: a clear, another scene, LockScreen, a surface upload or delete, or Present.
- **Grouping into elements:** neighbouring blits of one surface on one line form an element. Elements entirely in the left 42% of the 4:3 screen move to the left edge, elements entirely in the right 42% move to the right edge, and the rest stay centred, so subtitles and centred text keep their place. Full-screen blits are stretched across the whole width.
- **Results:** checked on the corporate HUD (health/armour, ammo, motion tracker), the predator HUD (energy and health columns, mask icons) and the cutscene subtitles.
- **Remote-control note:** the test copy's `lithtech.exe` can be granted to the remote-control tool only while it is running (it is matched by its process name).

## Primal Hunt predator level: the "white sky"

In `exp1s1` the sky looked solid white. These tests ruled things out:
- the sky pass was off and the sky was still white
- every screen clear was black (logged)
- the 15 sky world models are all textured

A vertex-colour debug view showed the sky geometry drawn normally. The white came from 310 level surfaces with no texture at all (texture handle 0, surface flags `0x01000160`). These are large blocker brushes that our renderer drew as plain white, in front of the sky and the distant rock arches. They are now skipped, and the green sky and the arches show. The other levels tested have 0-5 such surfaces. Compared with the stock renderer at the same spot: same green sky and arches.

## Level sweep: world models that should stay hidden

A screenshot sweep over all Primal Hunt levels (`+runworld`, `avp2m_shotevery`, `avp2m_quitafter`, 17 levels) found three problems:
- **HUD-to-edges in menus:** the HUD pass also moved menu text once a level ended and the game returned to a menu, because the menu draws its own full-screen scene. It now only runs over level scenes (draw mode 1).
- **"OCCLUDER" walls in `exh3s2`:** green "OCCLUDER" surfaces filled the view, and the night sky showed as flat green.
  - **Where they come from:** the per-BSP names show they are the brushes of `Water0`..`Water50` volumes. The same kind of world model is used for `AIVolume*` and other volumes.
  - **Info flags:** `WorldBsp +0x48` holds the world-info flags: `0x14` for the main level (PhysicsBSP), `0x08` for terrain (`MAXTerrain`), `0x20` for `VisBSP`, and `0x02` for world models. The name string is at `+0x04`.
  - **Fix:** world-model BSPs are now drawn only while a visible object (the engine's visible list) or the sky list uses them, and `VisBSP` is never drawn (`avp2m_wmvis 0` restores the old behaviour).
  - **Result:** this also cleared large blue/white blobs in `exp2s2`, whose gameplay view now matches the stock renderer.
- **Levels that end early:** `exa3s3` ends after about 2 seconds and the campaign finales return to the menu. This is expected when a level is started on its own.

## Base AVP2 sweep: blotchy white patches (transparent surfaces)

A screenshot sweep of all 43 base AVP2 campaign levels (`Worlds\SinglePlayer\m*`, `p*`, `a*`) showed white, blotchy patches on floors and walls in several marine levels (`m1s2`..`m1s4`, `m3s3`, `m3s4`). The stock renderer at the same spot in `m1s3` has none.
- **Hiding by surface flag:** the `avp2m_hidemask`/`avp2m_hidematch` switches hide level surfaces by their flags. Hiding every surface with flag `0x08` removed the patches, along with the chain-link ceiling grates.
- **Cause:** these surfaces are drawn with partial alpha (mist and grime overlays, grates, glass). We drew them solid, with an alpha cut-off at 0.5.
- **Fix:** they now get their own pass after the solid world, alpha-blended, depth-tested, and without depth writes.

Two side findings from the same investigation:
- **Shadow-mask light animations** (anim `+0x20` = 1, for example `newcl01__LA`): their frame entries are not 32-bit RLE colour. They are byte run lengths of alternating lit/shadowed states (a 15x15 lightmap is 30 bytes summing to 225). The light's position, colour and radius are at anim `+0x44`/`+0x50`/`+0x5C`. They are now decoded and added as colour x mask x (1 - d/r) x N.L. In `m1s3` these lights are small and far from the start, so they don't affect the view above.
- **The engine saves console variables to `autoexec.cfg` on exit, including ones set on the command line.**
  - Starting a test with `+RenderDll stock_d3d.ren` left the next runs on the stock renderer.
  - An `avp2m_lmdebug` debug value also stuck.
  - Test scripts should pass `+RenderDll avp2m_d3d11.ren` explicitly, and the config should be checked after debug runs.

## HUD-to-edges: panels stay together

- **Panels:** in-game training messages and the intro date/location box are built from several 2D pieces (end caps, borders, text). The edge pass used to move the side pieces to the screen edges and leave the middle in place. Now any piece that touches or overlaps a centred element stays centred too (repeated so chains of pieces follow).
- **Text that changes every frame:** the date/location text surface is re-uploaded every frame as it types out. That used to force the queued HUD to draw mid-frame, so the box's pieces were grouped separately. Queued blits now hold a reference to their texture instead, so an upload no longer flushes the queue.
- **Results:** checked with AVP2 `m1s1` and `p1s1`.

## Second AVP2 sweep (after the transparency and HUD fixes)

All 43 base levels were run again in three batches (Marine, Predator, Alien).
- **Fixed:**
  - The white blotches are gone.
  - Water in `a7s2` now draws as a translucent green surface instead of flat cyan.
  - HUD panels stay together.
- **Open items:**
  - Four level runs ended early with a normal `Term`, no crash log and no `avp2m_quitafter` line: `m1s1` (30 s), `p1s1` (34 s), `a1s2` (20 s), and `exa3s3` in the PH sweep. In the first sweep `m1s1`, `p1s1` and `a1s2` ran their full 70 s. Two of them coincided with the remote-control tool hiding windows, so the suspicion is that the game quits when it is minimised or loses focus in borderless fullscreen. To be reproduced on purpose.
  - `m6s1` still shows a few white floor patches; not yet compared with the stock renderer.
  - The `p1s1` "Time:" box can still split while it animates open.

## Alt-tab: the game no longer quits when it loses focus

Reproduced on purpose in AVP2 `m2s1`, borderless fullscreen: with the game running, bringing File Explorer to the front made the engine shut down the renderer (`Term`) on `WM_ACTIVATEAPP(FALSE)`, and then the process exited. That is the early exits seen in the screenshot sweeps (the remote-control tool hides windows), and very likely AVP2's long-standing "dies on alt-tab" behaviour.

The renderer now subclasses the game window, logging only. It doesn't pass `WM_ACTIVATEAPP(FALSE)` on to the engine when the game is fullscreen; our fullscreen is a borderless window, so there is no display mode to restore (`avp2m_keepalive`, default 1). Test result:
- focus lost at 28.8 s: the game keeps running behind Explorer (frame rate logged every 10 s)
- clicked back at 58.4 s: `WM_ACTIVATEAPP(TRUE)` reaches the engine and the keyboard works again (Escape opens the pause menu)
- the game closed normally at 75 s

Window messages (activate, focus, size, close) are logged as `window:` lines (`avp2m_winlog`).

## m6s1's missing start room and PH exh3s2's OCCLUDER sky

- **AVP2 m6s1:** the start room was missing because the renderer never drew the `VisBSP`. In this level that BSP (info `0x20`) holds 3,151 polygons of real geometry, including the start room. The `VisBSP` is now drawn like the main world. In PH exh3s2 it has only 6 polygons.
- **PH exh3s2:** the sky and some close-up cutscene views were filled with the green OCCLUDER texture.
  - **What it wasn't:** the culprit was not the unlit Water/AI volumes, which were already hidden.
  - **Culprit:** `music1trigger` (bsp 459), a trigger brush. It is a world model the engine never reports as visible, and its 150 faces carry a "lit" surface flag.
  - **Why it showed:** an interim rule drew lit world models that no invisible object owns. The rule was added while chasing m6s1, and it let this brush through.
  - **Fix:** the rule is back to strict: a world model the engine does not report visible is not drawn. `avp2m_wmstrict 0` brings the relaxed rule back for diagnostics.
- **Tool brushes:** surfaces with no shading bit at all (`0x20`, `0x40`, `0x80` lightmap, `0x800` terrain, `0x1000`) are tool brushes and are skipped, sky included. Any surface that uses the same texture as a tool brush is skipped too.
  - The terrain bit `0x800` counts as lit; without it, PH terrain (`0x901`) was dropped.
- **Stale textures:** world batches now also store the SharedTexture. Each frame they check its renderer slot (`+0x0C`) and look the texture up again if the engine re-created it (BindTexture with `changed`, UnbindTexture). Before, the batch kept a pointer to freed memory.

## Menu mouse clicks in scaled fullscreen

The game's display mode, for example 800×600, is shown scaled inside a desktop-sized window, for example 2560×1080. The engine itself reads the mouse through DirectInput. The menus in `cshell.dll` work differently: they read Windows mouse messages and `GetCursorPos` in window pixels, so clicks landed in the wrong place and hovering highlighted the wrong items.

The fix has three parts:
- **Window procedure:** the renderer puts a small procedure on top of the window chain. This is needed because cshell subclasses the window after the renderer starts. The procedure maps client coordinates from the shown image back to game pixels, and nested copies pass messages through unchanged.
- **`GetCursorPos`:** this is mapped the same way, but only for `cshell.dll`. The engine centres the cursor in real window pixels.
- **Renderer restarts:** the module is pinned, and a `Term` that finds its log procedure buried no longer lets the next `Init` hook a second time. Hooking twice made the window procedures call each other in a loop.

`avp2m_mousemap 0` disables the mapping.

## Missing model pieces (heads, the Predator's shoulder cannon)

Solid model pieces were drawn with the world pixel shader, which discards pixels with alpha below 0.5 (`clip`). Many character skins keep other data in alpha, so whole pieces disappeared: in a1s1 Eisenberg had no head and the doctor no hands, and players reported the Predator's missing shoulder cannon.

The stock renderer never alpha-tests models. It sets `ALPHATESTENABLE` only around its world-surface pass, in `FUN_10028660`: `FUN_10013e00` turns it on and `FUN_10013e40` turns it off. Solid model pieces now use `ps_ms`, the same shading without the clip. The per-piece log ("pieces of <model>: verts, tris, skin, lods, box") stays, limited to 12 character models.

## Animated vertex lighting (flicker)

The stock renderer relights vertex-lit polygons in `FUN_1002f780`. For each light animation on the polygon whose frame isn't -1 and whose intensity is at least 0.02, it blends the colour arrays of frames A (`+0x34`) and B (`+0x38`) by the blend byte (`+0x3C`). It then adds the result to the vertex colour with a saturating add (tables `DAT_10082168`: multiply, `DAT_10092168`: clamped add). Intensity only switches an animation on or off.

Our version used frame A only and scaled every animation after the first by its intensity. On levels where most geometry is lit by light animations (a1s1: 15,900 of 21,900 polygons), fading and flickering lights popped instead of blending smoothly. It now matches the stock renderer. The lightmap path (`FUN_10033210`) does copy the first animation unscaled and scale the rest, and ours already matched that.

## Shadow-mask lights (dithered shadows)

The stock decoder `FUN_10032503` alternates byte run lengths starting with the shadow state: its two-byte table is `{0x00, 0xFF}` and its index starts at 0. We started lit (`avp2m_shadowfirst 1`), so every shadow-mask light was inverted, giving dithered-looking, wrong lighting in places like the a1s1 facehugger start.

`FUN_100338d0` blends the decoded masks of frames A and B by the blend byte. It then lights each texel with colour × mask × `table[63 × (1 − d²/r²)]`, where texels beyond the radius get nothing. The table, built by `FUN_100329d0`, holds min(1, i/63 × `LightSaturate`) × 65536, and `LightSaturate` is a console variable with default 1.0. There is no N·L term.

These are now the defaults: `avp2m_shadowfirst 0` and `avp2m_shadowlm 3`. `LightSaturate` is read from the engine.

## VisBSP duplicates (a1s1 flicker)

Burst screenshots from a1s1, taken while the facehugger moves, showed large warm-lit wedges popping in and out over grey, unlit-looking floors and walls. That is z-fighting.

Since the m6s1 fix, the renderer draws the level VisBSP. That BSP mostly repeats main-world (PhysicsBSP) surfaces without lightmaps (lightmap size 0×0), and only sometimes holds surfaces found nowhere else (m6s1's start room). The build now indexes main-world corners by rounded position and plane normal, and skips any VisBSP polygon with at least half its corners on main-world corners of the same plane. The log line "VisBSP mode 2: N drawn, M skipped" reports the result, and `avp2m_visbsp` 0/1/2 switches the behaviour.

The original's screenshots of a1s1 show the VisBSP's textures (grooved floor plates) lit like the main world, not the main world's own textures. In 598 of a1s1's overlaps the two use different textures.

Mode 3 is now the default:
- A main-world polygon whose corners are mostly VisBSP corners on the same plane is not drawn. Its lightmap is still placed in the atlas.
- The VisBSP polygon over it uses that lightmap: it takes the main polygon's lightmap frame and projects its own corners into it, clamped to the rectangle.
- VisBSP-only geometry (m6s1) draws as before.
- If the matching main polygon is vertex-lit (no lightmap to lend), the main polygon is kept and the VisBSP copy is skipped.
- Mode 3 falls back to mode 2 if a VisBSP comes before the main world in the BSP list.

## Model alpha test

The stock renderer sets `ALPHAREF` per texture when binding it (render state 0x18 from texture `+0x16`, `FUN_10007a89`) and uses `ALPHAFUNC GREATER`. With the usual reference of 0, only fully transparent texels are cut. That is why the alien's teeth have gaps while skins with low but non-zero alpha stay visible. Solid model pieces now clip at alpha 0.002 instead of 0.5 (which lost heads) or not at all (which drew the teeth gaps as solid triangles).

The swap log showed that in a1s1's facehugger room the VisBSP copy has the same texture as the main polygon; the improvement there comes from the copy's texture mapping. In the a1s1 intro cutscene, the landing pad's sloped walls swap to a different texture (VisBSP 256×256 over main 64×64), and the stock look is the main world's. So mode 3 now pairs polygons only when the textures are equal. Where they differ, the main polygon draws and the VisBSP copy is skipped.

DTX command strings seen so far: "rkey 0 0 0;alpharef 128;". These are colour-keyed textures cut at 128, which is what the alien's teeth need.

32-bit textures that arrive with a short mip chain get the remaining levels built with a box filter (`avp2m_genmips`). The menu alien head shimmered as it moved.

## Render resolution (menu teeth)

The test copies ran the game at 800×600 (AVP2) and 640×480 (PH), scaled up to a 3440×1440 window. The reference screenshots from the patched stock game are 1920×1440. At 800×600 the alien menu head's small alpha-tested teeth (AlphaRef 128) are a few pixels wide, so their edges crawl from frame to frame as the head animates.

The mode list now always includes the 4:3 sizes 1280×960, 1440×1080, 1600×1200, 1920×1440 and 2880×2160, since the image is scaled into the window and the monitor mode never changes. The test copies use 1920×1440.

## Environment-mapped models (menu alien teeth)

At the same resolution, the stock menu alien's teeth are bright silver and ours are dark and patchy. Stock `FUN_10024589` binds a second texture stage when the model draw state `+0x30` is set and the skin's SharedTexture `+0x28` (a linked environment texture) is non-zero. `+0x30` is set in `FUN_1000d3a7` as `(object flags >> 3) & 1`, which is `FLAG_ENVIRONMENTMAP`. The stage's colour op is `DAT_10067be8 = 8` (`D3DTOP_ADDSIGNED`).

We now do the same with a sphere map from the view-space normal (`ps_mse`: lit skin + environment − 0.5). The log reports the first models with a linked environment texture or the flag set.

The menu alien (`SP_DRONE.ABC`) has no environment map: there's no flag 0x08 and no linked texture. Its pieces 10 and 11 repeat pieces 6 and 7 with identical positions, reversed winding and texture coordinates 0.34 apart. They are the inside faces of the teeth.

Drawn double-sided, the inside copy lands on the same depth, wins as the later draw, and rounding makes the two trade pixels: dark, flickering teeth. The stock renderer culls back faces (`D3DCULL_CCW`) on that path. Pieces with such a twin now get back-face culling (`avp2m_twincull`).

## Any resolution / aspect ratio

The master-server-patched games handle widescreen themselves at native resolution: FOV and HUD layout. At the window's own size, the renderer's Hor+ and HUD-edge code does nothing (`g_tw == g_w`, `g_xoff == 0`). What the game doesn't do is scale its menus: they are a 640×480 page in the middle of any larger resolution (see the 1920×1440 stock screenshots).

On frames with no level scene (draw mode 1), and at 960×720 and up, the renderer presents that centred page scaled to the window height. The cursor mapping uses the same transform (`g_disp_*`), so menu clicks land. This is `avp2m_menuzoom`.

## Stretched menu characters at wide resolutions

At 3440x1440 the game (with the AVP2 master server patch) renders the menu
character scenes with xfov 90 degrees and yfov 0.730 rad (41.8 degrees). For a
3440x1440 viewport, square pixels need 2·atan(tan(45°)·1440/3440) = 0.664 rad,
so the stock projection (cot(xfov/2), cot(yfov/2), the same as
`FUN_1000f551`) stretches the Marine about 9% vertically: a narrow, "smashed
in" face compared with stock at 4:3. The renderer now derives the vertical FOV
from the horizontal one and the viewport shape for menu scenes
(`avp2m_squarepx 1`). Level scenes are only logged unless `avp2m_squarepx 2`.

## Models are drawn with back faces culled

Stock sets `D3DRS_CULLMODE` CCW around the piece loop on the hardware T&L path
(`0x1000436e`, flag `+0x8B0` from `ModelUseTnL` / rigid caching at
`0x1000d6c6`), and its default software path culls too (it hides the inside
of the menu alien's teeth). Drawing models double-sided showed the inward
faces of the menu Marine's eyelid and eye-socket pieces over his face (a
hard-edged patch around the eyes and a "pushed in" look). The renderer now
culls back faces of every model piece (`avp2m_mdlcull 1`), and the other side
when the object matrix is mirrored.

## Vertex weight offsets are stored pre-multiplied by their weight

ABC v12 `Pieces` vertices: `u16 nweights, u16 replacement`, then weights
`{u32 node, float offset[3], float weight}`, then bind position and normal.
For vertices with one weight of 1.0 the offset is the node-space position.
For split vertices (the menu Marine's eyelids are 0.5 head + 0.5 eyelid; one
cheek vertex has a single weight of 0.8), the stored offset is the node-space
position *times the weight*. The bind position is reproduced exactly
(max error 1e-6 over all 573 vertices of `sp_marine.abc`) by

    pos = sum(R_i * offset_i + w_i * T_i) / sum(w_i)

with `R_i`, `T_i` the rotation and translation of node i. The renderer had
used `sum(w_i * (M_i * offset_i))`, which pulled split vertices toward their
nodes (the eyelids stuck out of the face as a band, and the cheek was dented).
The engine's in-memory weights keep the same layout. `tools/abc_pieces.py`
parses the section.

## Head skins with alpha 0 everywhere

Many character head skins in AVP2.REZ (`guard_head`, `eisenberg_head`,
`Smuggler_head`, `mccain_head`, `Officer_Head`, ...) are DXT3 with alpha 0 in
every texel; others (`Guard2_Head`, `merc*_head`) are alpha 15 everywhere.
Stock draws all of them, so the model alpha test (`ALPHAFUNC GREATER`,
enabled around the model pass at `0x10028742`) cannot be cutting these. The
renderer measures what share of mip 0 the alpha test would remove and skips
the test for textures where that is 99% or more (`avp2m_atestskip 1`), which
brings back the missing heads. Real cut-out skins keep the test.

The alien intro's dropship (`dropshipanim.abc`, four 512x512 DXT5 skins) was
missing for the same reason: its skins as loaded have alpha 0 in every texel
(the renderer's measure of mip 0 reports 100% cut), so the alpha test erased
the whole ship. With DXT5 included in the measure the ship draws again.

## Moved world models: position and rotation, not +0x1F8

The alien intro's landing pad is a lift (`final_pad`) that the game lowers
into its pit. Its object's +0x1F8 transform stays identity, so the renderer
drew it where it was built, at ground level, covering the pit (low walls and
a grated ring instead of the stock's tall pit walls). The WorldBsp keeps its
build pose: bounding box at +0xC4 / +0xD0 and original position at +0xE8
(Door53: +0xE8 = -8368,11856,23038 = its unmoved object position). The
renderer now builds `v' = pos + R(rot) * (v - orig)` from the object's
position (+0x194 region, OBJ_POS) and rotation (+0x9C) when +0x1F8 is
identity (`avp2m_wmpose 1`).

## a_open: the landing pad is one big TranslucentWorldModel

The alien intro (`Worlds/SinglePlayer/a_open.DAT` in ALIEN.REZ) has a
TranslucentWorldModel `final_pad`: Pos -6920,12500,23552 (unchanged at
runtime), Visible 1, Alpha 1.0. Its WorldBsp header in the .dat gives about
459 polygons, 7 textures (`dk_Wall36`, `c_conc1a`, `hazard9`, `dk_Wall32`,
`dk_Wall30`, ...), bounding box -9728,12240,21713 .. -4112,12760,25390 and
translation = Pos. So the pit walls seen in stock (up to y 12760) belong to
`final_pad`; the renderer drew only its low rim. `avp2m_probebsp <name>` logs
every polygon of a named BSP with its flags and texture.

## Level scenes get a 4:3 FOV on a wide viewport

The renderer log at 3440x1440 shows the level scene FOVs the game passes:
a_open's intro camera 1308 x 1047 mrad (75 x 60 degrees, a 4:3 shape),
another cutscene camera 1570 x 1308, gameplay 1658 x 1483. All are drawn into
the full 3440x1440 viewport, so with the stock projection (cot(x/2), cot(y/2))
every level was stretched sideways (about 1.8x for the intro camera): the
landing pad's 520-unit-deep pit looked like a flat slab and the mountains
looked low. The pad's geometry, textures and lightmap coordinates were all
correct (probe: 459 polygons, seven textures matching the .dat, every
lightmap coordinate inside its rectangle). Level scenes now use Hor+: keep
the game's vertical FOV and set xfov = 2·atan(tan(yfov/2)·W/H).

## World polygons: two vertex counts

Each world polygon stores two vertex counts. In the .dat (a_open
`final_pad`) they are a byte pair per polygon: the low count (summing to the
header's 1563) and a high count (0 when equal; 3->4, 4->5, 4->6, 5->7 ...).
In memory, +0x54 is the low count, for the inline vertex list at +0x58, and
+0x56 is the high count, for the list at +0x50 (stock `0x100147b0`,
`0x10007b41`, and the vertex lighting in `0x1002f780` pick the pair by
`DAT_1005811c`). The renderer used the +0x50 list with the +0x54 count, so
every polygon with added (T-junction fix) vertices lost corners: 180 of the
landing pad's 459 polygons, which left triangular holes through which the
lift shaft's grating showed. An offline rebuild from the logged corners had
the same holes. The renderer now uses +0x56 with +0x50 (`avp2m_hiverts 1`).

## Scene global light (stock 0x100103c2) and lightmap ramp tables

Stock copies SceneDesc +0x38..+0x70 each frame: three floats at +0x50
(scaled to 0-255), three at +0x5C (to 0-255; LithTech's global light
scale), three at +0x68 (already 0-255; model light add, used in
0x10030370). World vertex colours go through a 256x256 multiply table
(0x10082168, T[a][b] = a·b/255) with the +0x5C value (0x1000a8c0), and
lightmapped polygons get it as their diffuse colour. When the values change,
0x10017d55.. rebuilds per-channel lightmap ramps: i × scale(+0x5C), doubled
in one mode (flag 0x100578ec). The renderer did not read any of these. The
a_open hangar floor's lightmaps decode to near black (mean 0-7, base anim
only), yet stock shows it evenly grey: logging the per-scene values comes
first.

The a_open run logged constant values: +0x50 = 1,1,1, +0x5C = 1,1,1, model add
0. The flag that doubles the lightmap ramps is the console variable
`Saturate` (registered at 0x100114c2, default 0; AVP2's autoexec sets
`SATURATE 1`). With it, stock draws the lightmap pass with SRCBLEND
DESTCOLOR (0x1000a8c0, 0x1000a70d, 0x1000a2a7: 9 instead of 1), so a
lightmapped surface is 2 x lightmap x texture. The renderer drew 1 x, half
as bright as stock everywhere (the darker a_open outdoors and hangar). It
now follows `Saturate` (`avp2m_saturate` -1, or 0/1 to force).

## a_open hangar brightness: what is ruled out

With `Saturate` doubling the lightmaps, the a_open hangar is still darker than
stock. Checked offline against stock d3d.ren:
- Dynamic lights on world surfaces (0x10032c40, adding into lightmap texels)
  only reach texels inside the light's radius, like the renderer's. The two
  work lights (radius 300) do not reach the floor the camera sees.
- `Gamma` is registered (0x100119ba) but never read by the renderer.
- `LMFullBright` (0x10051488) skips the lightmap pass, but the game only
  sends it from its zoom code (cshell 0x100645d8, next to `ModelZoomScale`).
- 0x100528d8, the other flag that skips the lightmap pass, is set by stock's
  own alpha-test helpers (0x10013e29..), not by the engine.
The floor the camera sees is VisBSP polygons with no lightmap of their own
(nref 0) that borrow the main-world floor's, which decodes near black. The
next test is `avp2m_visbsplm 0`: draw those copies unlit at full texture
brightness.

a_open also logs two world models the renderer leaves out, `grid01` and
`grid02` (flags2 0x02, +0x124 0x400: attached, drawn through a parent). Stock
`0x10039900` skips top-level objects with +0x124 & 0x400 and processes a
parent's attachment list only after the parent itself passes the visibility
test, which is what the renderer does too, so leaving them out matches stock.

Stock routes every world polygon through 0x1002329f / 0x1002331b, which take
the vertex colour from the engine's vertex record (+0x14..+0x16, B,G,R)
through the per-channel light ramps (0x10059d04/e04/f04). 0x1002f780 only
rewrites those bytes for polygons marked dirty (+0x15 & 0x40) from their light
animations. The renderer never reads the engine's bytes directly, so a VisBSP
copy with no lightmap and no light references gets a borrowed lightmap or
fixed grey. The probe now logs the raw bytes ("probe raw"), and
`avp2m_visbsplm 2` draws VisBSP copies with them.

## Vertex-lit world surfaces (from the avp2src reconstruction)

The avp2src project (github.com/nolffan/avp2src) rebuilds the Primal Hunt
engine and d3d.ren from source. Two things from it the renderer was missing:
- The level loader (server worldbsp.cpp) reads an RGB colour for every
  polygon vertex from the DAT and stores it at vertex +0x14..+0x16 (B,G,R).
  Stock draws a polygon without a lightmap with those colours; light
  animations only overwrite them when an animation marks the polygon dirty.
  The renderer drew such polygons fixed grey (0x808080) when they had no
  light animation. It now uses the level's colours (`avp2m_rawvc 1`).
- Stock fills gouraud vertices through g_GammaTable (AVP2 0x1002329f), whose
  ramps are built with the global light x2 when `Saturate` is on and clamp
  each vertex at 255 (ph/d3d_draw.cpp). Lightmapped polygons use the
  undoubled g_LightTable for their base pass, and the lightmap stage doubles
  instead. The renderer doubled only lightmaps, so vertex-lit surfaces were
  half as bright as stock. They are now doubled per vertex too
  (`avp2m_vcsat`).

Which level BSP stock draws: avp2src's ph/tagnodes.cpp and its modern
renderer (src/modern/render/mr_scene.cpp) draw only the polygons the
engine's visibility query returns, the polygons of MainWorld's GetVisBSP
(vtable slot 1), never a second copy. A polygon is lightmapped only if its
surface has the lightmap flag and the polygon has its own lightmap; otherwise
it is drawn with its own vertex colours. Nothing is lent between BSPs. The
renderer now logs which BSP GetVisBSP returns ("engine vis BSP"), and
`avp2m_visbsp 4` draws only that one, to compare with mode 3's pairing.

## Alpha test, fullbright and translucency (from avp2src)

- Stock draws the level's polygons with no alpha test and no blending
  (ph/tagnodes.cpp). Punch-through (ALPHAFUNC GREATER) is switched on only
  around the chromakey world models and chromakey models, objects with
  FLAG2_CHROMAKEY (0x2) (ph/drawobjects.cpp d3d_FlushObjectQueues). The
  renderer cut every world and model texel under the alpha reference, which
  is what erased zero-alpha head skins and some walls (the `cutpct`/`cut50`
  workarounds). Now only chromakey objects are alpha-tested
  (`avp2m_worldatest`, `avp2m_mdlatest`).
- A 32-bit texture keeps an alpha channel in stock only when its DTX flags
  ask for 4444 (0x80), 5551 (0x100) or fullbright (1), or with
  `32BitTextures` (unless it prefers 16-bit, 0x2); otherwise it is 565 and
  its alpha is ignored. S3TC textures keep theirs. Chromakey objects with an
  alpha-less texture are therefore not cut either.
- Fullbright textures (DTX flag 1) get a pass that blends the texture over the
  lit surface by its alpha, so lamps and screens show at full brightness. The
  renderer had no fullbright support; it now draws them with `ps_fb`
  (`avp2m_fullbright`).
- Translucency: stock blends whole world models whose first polygon's surface
  has 0x08 (additive with 0x80000), tinted and faded by the object's colour
  and alpha; the level's own 0x08 surfaces are drawn solid.
  `avp2m_worldtrans 2` does this; the default stays 1 (every 0x08 surface
  blended), because the base-AVP2 sweep found that drawing those surfaces
  solid shows white blotches stock does not have. Those blotches may be
  main-world polygons stock never draws because it draws GetVisBSP only;
  `avp2m_visbsp 4` will tell. The translucent pass does not yet use the
  object's alpha or the additive flag.
- The translucent pass now does that for world models (`avp2m_wtobj`):
  the object's colour tints and its alpha fades them, a first surface with
  0x80000 makes the whole model additive (ONE/ONE), and a texture with no
  alpha channel in stock blends by the object's alpha alone. Additive light
  shafts drawn as ordinary alpha blends are a candidate for the yellow
  streaks in the a_open hangar.

## Dynamic lights on the world (from avp2src)

Stock adds a dynamic light into a lightmapped polygon's lightmap texels as
(2C - 255) x ramp(1 - d²/r²), the ramp being min(1, x x LightSaturate), with
no N.L, clamped, then the lightmap is doubled with the rest under Saturate
(modern mr_LightPolyLM). A vertex-lit polygon gets a small radial lightmap of
(C - 127) added once per Saturate step over its vertex colours before the
texture multiplies (mr_DrawPolyDynLights with MultipassGouraud 1). A light
colour under half therefore darkens. The renderer added colour x linear
falloff x N.L after the lightmap's doubling; `avp2m_dlstock 1` now uses the
stock formula.

## Fog (from avp2src)

The renderer had no fog. Stock fogs per vertex from engine console
variables the game sets per level: `FogEnable`, `FogR/G/B`, linear by
distance between `FogNearZ` and `FogFarZ`; or, with `VFog`, AVP2's vertical
fog (d3d_CalcVFog: density by height between `VFogMinY` and `VFogMaxY`, the
eye's own band, the segment split at `VFogMaxY`, capped at `VFogMax`, with
the retail quirks avp2src keeps). The sky is drawn without fog, additive
surfaces fog towards black. The renderer now does the same per pixel on the
world, models, translucent world surfaces and sprites (`avp2m_fog`); additive
sprites fog towards black and multiplicative ones towards white, as stock (which
fogs each sprite by its position). The log has a "fog:" line
whenever the values change.

## Scene light scale, light add and world colour (from avp2src)

SceneDesc (avp2src ltworld.h): +0x1C model light add, +0x50 global light
scale, +0x5C world colour (AVP2), +0x68 world-model ambient (AVP2), +0x74
global light add. After the scene stock multiplies the screen by the light
scale (DESTCOLOR/SRCCOLOR with scale x 127.5, skipped within 0.99..1.01) and
adds the light add (ONE/ONE, skipped under 0.001, `LightAddPoly`). The world
colour scales the world's lighting (lightmapped polygons' base colour, the
vertex colour ramps) and models' ambient, sun and light colours. The game
drives these for screen tints and flashes. The renderer read none of them;
it now applies scale and add in each 3D draw (the same result for opaque,
alpha-blended and additive draws; multiplicative sprites are left alone) and
the world colour on the lighting (`avp2m_screenpass`). The log has a
"screen:" line whenever they change. (An earlier note here called +0x5C the
light scale and +0x68 the model add; avp2src's layout is the right one.)

Sprites (avp2src mr_SpriteColor): unless FLAG_NOLIGHT (0x200), stock lights a
sprite with the light grid at its position: (object colour x world colour +
the dynamic lights' (2c - 255) x (1 - d/r) x 0.7) x grid / 255. Particle
systems are not lit. The renderer drew sprites at their object colour; it
now lights them (`avp2m_sprlight`).

## Which level polygons stock draws (from AVP2-Reconstructed)

[AVP2-Reconstructed](https://github.com/lemiur/AVP2-Reconstructed) (GPL-2.0) is
a byte-matching decompilation of AVP2 1.0.9.6's lithtech.exe, with AVP2's
d3d.ren reconstructed beside it. It corrects the earlier note that stock
draws GetVisBSP's polygons:
- d3dren 0x10039510 calls d3d_TagVisibleLeaves(0) when the world has a VisBSP
  (MainWorld flag 2) and DrawAll is off: the world tree vis query, whose leaf
  callback (ProcessVisibleLeaf) tags each visible leaf's polygon list. Only
  without a VisBSP or with DrawAll does it walk GetVisBSP's own polygons
  (0x10039100).
- The leaves belong to the VisBSP, but each leaf's list holds (world, poly)
  indices into the level's BSPs, resolved at load by MainWorld::SetupLeafPolies
  (0x0042bd50). They point at the main world's (PhysicsBSP) and terrain's
  polygons, each drawn with its own lightmap. All of them sit in one array,
  VisBSP +0x90 (m_LeafPolies), count +0x94.
- thecanonmaster's d3d11_avp2 renderer draws the PhysicsBSP and terrain for
  the same reason.

`avp2m_visbsp 5` (now the default) draws exactly the level polygons in that
array; world models are drawn as before. The pairing and lightmap borrowing of
mode 3 were approximations of this. Mode 4 (GetVisBSP's own polygons) is
stock's DrawAll fallback, not what play shows.

## High frame rates: the world runs fast (AVP2-Reconstructed, avp2src M-10)

AVP2's lithtech.exe runs the single-player and listen server in process.
CServerMgr::Update (0x00483520) runs one game tick per call, and the client
calls it every frame; each tick adds the real frame time clamped to 0.01..0.2 s
(MIN_FRAMETIME / MAX_FRAMETIME). Above 100 frames a second every frame still
adds 10 ms, so the world runs at (frame rate / 100) x real time (avp2src
measured 1.44x at 139 fps and 2.37x at 237 fps with the retail binaries). Our
renderer has no frame cap by default, so at high refresh rates this hit
single player.

The renderer now wraps that function in memory (`src/compat/timing_fixes.c`,
applied only when its first 0x4C bytes match AVP2 1.0.9.6; lithtech.exe has no
relocations, base 0x400000). When the world is running and less than 10 ms of
server time has passed, it calls the original with UPDATEFLAG_NONACTIVE, which
services packets and the network but runs no tick, then restores m_LastTime
(+0xAE4) so the time accumulates. `avp2m_worldtick 0` turns it off; the log
reports ticks against network-only calls.

M-11 and M-12 are now done (see the frame timing sections), and M-14 below.

### Movement amounts per 60th of a second (avp2src M-14)

`src/compat/movement_fix.c`, cvar `avp2m_movefix` (0 by default until tested).
Four amounts in CharacterMovement (cshell.dll) were applied once per frame,
tuned at 60 fps. Each is a single 6-byte x87 instruction with an absolute
constant, replaced by `call thunk; nop`:

| Amount | AVP2 RVA | PH RVA | Stock | Now |
|---|---|---|---|---|
| Stop speed (Update) | 0x69033 `fcomp [9.0]` | 0x6DEC3 | MagSqr < 9 | < (3 min(dt*60,1))^2 |
| Minimum move | 0x692A8 `fcomp [0.01]` | 0x6E138 | MagSqr <= 0.01 | <= (0.1 min(dt*60,1))^2 |
| Crouch "don't skid" | 0x6E34B `fmul [0.5]` | 0x7328B | 0.5 (1-dt) | (0.5 x 59/60)^(dt*60) |
| Ladder "don't skid" | 0x6E6E2 `fmul [0.75]` | 0x73622 | 0.75 (1-dt) | (0.75 x 59/60)^(dt*60) |

The frame time is `m_Vars.m_fFrameTime` (this = ESI; +0x85C in AVP2, +0x89C in
PH). At the stop check it still holds the previous frame's time. The damping
sites are recognised by the `fsubr [1.0]` 15 bytes before and the SetVelocity
call being set up; the compare sites by their constant. The compare thunks were
checked in an x86 emulator against the stock result with the cvar off and the
new thresholds on (FPU stack and registers preserved). At 60 fps every amount is
the stock one. The AI's copy in object.lto (server) is not patched: the server
ticks at most 100 times a second since the world-tick fix.

The same cvar covers the two client effects of M-14:

- Debris and shells (client_physics.cpp) come to rest on a floor below
  MagSqr 15^2 / frame time: 116 u/s at 60 fps, 232 at 240. The
  `fld [225.0]; fdiv st(5)` pair (AVP2 RVA 0x72A75, PH 0x77B75) becomes
  `fld [13500.0]; nop; nop`, the 60 fps value. It is a byte swap, so the cvar
  switches it both ways.
- Fire sparks (FireFX): `GetRandom(1,10) == 1` each frame, inlined as
  `rand() % 10 + 1`. The call of rand (AVP2 RVA 0xF3BB4, PH 0x1032F4) goes to a
  wrapper that still calls rand but answers "spark" with the chance
  0.1 x dt x 60, dt from the renderer's present interval.

## Video playback (Bink through DirectDraw stand-ins)

AVP2 plays its movies through Bink (AVP2-Reconstructed
`kernel/sys/win/binkvideomgrimpl.cpp`; the client makes its video manager with
`CreateVideoMgr(this, "BINK")`). InitScreen asks the renderer for
`GetHook("LPDIRECTDRAW")`, reads `GetDisplayMode` to pick Bink's buffer format,
creates an offscreen surface of the movie's size and clears it with a COLORFILL
Blt. UpdateOnScreen gets `GetHook("BACKBUFFER")`, Locks the movie surface, has
Bink decode a frame into it, and Blts it (PLAYBACK_FULLSCREEN, to the engine's
screen size) or BltFasts it centred onto the back buffer; the engine then
flips. Our renderer returned NULL, so movies were skipped (a_open asked four
times).

The renderer now returns two small objects with the IDirectDraw7 /
IDirectDrawSurface7 vtable layouts (the design of avp2src's
`src/modern/render/mr_movie.cpp`): the movie surface is system memory in
X8R8G8B8 (GetDisplayMode reports 32-bit 0xFF0000/0xFF00/0xFF, so Bink picks
BINKSURFACE32), and a Blt or BltFast onto the back buffer uploads the frame to
a texture and draws it into the game target in the engine's screen
coordinates. Calls the player does not make return E_NOTIMPL with the right
stdcall argument count. `avp2m_video 0` turns it off.

## Alien start (a_open elevator shaft): object-only lights, Hunting vision

- The shaft and its detail pieces are world models (`elev_shaft_2`, `elev_detail`) with dark textures (DTX flags 8, not fullbright) and dark baked lightmaps (mean about 11).
- The lights around the start have `FLAG_ONLYLIGHTOBJECTS` (flags 0xc1 / 0x81). One of them has colour 100,120,127. Under stock's (2C - 255) rule that colour takes light away.
- Stock `ApplyVisibleDynamicLight` keeps these lights off the world. We applied them to the walls, so the nearest walls went white and the shaft behind went black.
- With `avp2m_lightflags 1` (the default) the start matches the stock screenshot.
- `FLAG_ONLYLIGHTWORLD` (0x20) lights now stay off models in the same way.
- Alien Hunting vision sets `InvertHack 1` and `LMFullBright 1`:
  - Stock skips the lightmap and vertex-light passes, so the world shows at texture brightness.
  - After every object, stock draws a quad in the light-scale colour with INVDESTCOLOR / ZERO, which inverts the scene.
  - The overlay `alien_overlay1.dtx` is a white DXT5 texture whose alpha is 0 in the middle and about 160 at the edges, so the inversion turns it into a dark vignette.
- Stock fog colour goes through sqrt(c / 512) x 255 (`d3d_PackSqrtRGB`).

## Launch, alien intro cutscene, sky

- **Intro movies.** `+NoMovies 1` (the game's own variable, `g_vtDisableMovies` in InterfaceMgr) skips the logo movies and the AvP intro. The launchers pass it.
- **Launch splash.** The 640x480 splash is drawn over the whole screen with `ScaleSurfaceToSurface`. The menu zoom shows only the middle 640x480 page enlarged, so it cropped the splash. A frame that draws the splash is now shown whole, at 4:3.
- **Cursor.** Before the game first calls `ShowCursor`, the engine recentres the cursor every frame. `WM_SETCURSOR` now hides the arrow during that time.
- **Models with more than 64 pieces.** These were skipped, which hid the intro's power loader (68 pieces). The limit is now 256.
- **Sky objects** (stock `d3d_DrawSkyObjects`):
  - They are painted in list order with no depth test or write.
  - Each is tinted by its colour and alpha, and is translucent or additive according to its first surface.
  - Only faces whose front points at the sky camera are drawn. Triangles are wound to their polygon's plane normal so that culling works.
  - Sky fog uses the level's fog colour over `SkyFogNearZ`..`SkyFogFarZ` from the sky camera. The intro sets it to -500..500.
- **Sky portals.** Stock's PVS never shows what lies behind `SURF_SKY` polygons. The intro has a starfield box in the PhysicsBSP 5,500-10,000 units out, and we drew it through the portal holes. Portals are now drawn first, depth only, and mark the stencil. Afterwards their depth is reset to the far plane where they stayed in front, so models still show against the sky.

## Aiming and target markers in widescreen

- **Shots.** Where shots go is decided by the game code (ray casts from the camera), and in multiplayer by the server. The renderer plays no part.
- **Crosshair and 4:3 view.** Hor+ keeps the game's vertical FOV and only widens the horizontal one. So the middle 4:3 region of the wide image is exactly the original 4:3 view, at the same scale as the HUD's 4:3 page drawn over it. The crosshair is drawn at the middle of the game's screen.
- **Target markers are 2D blits.**
  - They are placed with cshell.dll's `GetScreenPos(hCamera, hObj, LTIntPt&, bTorso)`, which projects an object with the game camera's FOV onto the game's 4:3 screen.
  - Three things use it: the predator's auto-target and lock-on brackets (`PredTargetFx`), the smart gun's tracking crosshair, and the auto-target checks (`AutoTargetMgr`).
  - The locking triangles fly in from the bottom middle of the screen towards the target.
- **The HUD-edge risk.** The renderer's HUD-edge anchoring (`avp2m_hudedges`) moves 2D elements that sit in the outer parts of the 4:3 screen to the edges of the wide screen. That would pull a marker off its target.
- **The fix.** `GetScreenPos` is hooked in memory (`src/compat/screenpos_hook.c`). It is found by its first 48 bytes with the two address fields masked: AVP2 0x10072D30 and Primal Hunt 0x10077E30 at the preferred base. The points it returns are recorded each frame. Any element at such a point, or on the line to it from the bottom middle, keeps its game position.
- **Auto-target range.** Retail only picks targets in the middle of the 4:3 screen (0.3-0.7 of its width). That is game logic and is left as it is.

## Frame timing: animation milliseconds and the engine clock (M-11, M-12)

- **Animation milliseconds.** Animations advance by `(int)(frame time * 1000)`, compiled as `fld [frame time]` / `fmul [1000.0f]` / `call __ftol`. The call sites:

  | Site | AVP2 1.0.9.6 | Primal Hunt |
  |---|---|---|
  | UpdateAnimations (`m_pCurShell->m_GameFrameTime`, `[eax+0x1C]`) | 0x417D99 | 0x419F59 |
  | UpdateParticleSystems (`m_FrameTime`, `+0x1368`) | 0x417E62 | 0x41A052 |
  | UpdateModelAnimations (`+0x1368`) | 0x417F73 | 0x41A163 |
  | UpdatePolyGrids (`+0x1368`) | 0x418133 | 0x41A323 |
  | UpdateModels (`+0x1368`) | 0x418215 | 0x41A405 |
  | sm_UpdateObject (server, `m_FrameTime` `+0xABC`) | 0x477144 | 0x47DB34 |
  | `__ftol` | 0x4B4330 | 0x4BF918 |

  Each call is pointed at a thunk with the same register contract as `__ftol`: pops ST(0), keeps ECX, returns EDX:EAX. The thunk carries the fraction per site. The server site works its value out once per tick, keyed by the tick counter of the world-tick hook.
- **Engine clock.** `time_GetTime` is `(float)(timeGetTime() - base) / 1000`, with its base set by `time_Init`.

  | | AVP2 1.0.9.6 | Primal Hunt |
  |---|---|---|
  | `time_GetTime` | 0x49C130 | 0x4A6530 |
  | Base | 0x4E6228 | 0x4F7410 |

  It is replaced by a jump to a performance-counter clock. The new clock is lined up with `timeGetTime` at install and subtracts the engine's base at each call, as stock does. Its sums use integer arithmetic, because the FPU may be in 24-bit precision.

## Mouse look and frame rate (avp2src RETAIL_BUGS, M-6)

lithtech.exe's `input_ReadActions` (AVP2 0x0043F490, PH 0x00443260) reads the mouse one DirectInput event per pass
and, after each event, adds every object's current value to the axis offsets. A mouse axis (object type 3) keeps
its last motion until InputRate/10 ms pass without an event, smoothed towards the mean of its last three motions, so
one event is counted in its frame, again next frame, and again for each other event read in between: the turn grows
with the frame rate (avp2src: 78-87 degrees at 20-40 fps, 121-139 at 60-140 fps, for the same 200 counts).

`src/compat/mouse_fix.c` (`avp2m_mousefix`, off until tested) replaces the `fadd dword [edi+0xEC]` that ends the
smoothing (AVP2 0x0043F792, PH 0x0044356A) with a call. For type 3 the value becomes m_fValue x gain (no smoothing)
and m_dwTime (+0xF8) is moved into the past, so the following code always pushes a zero after the add. Other types,
and the cvar off, do the stock add; the flags of `cmp eax,3` survive for the `jne` after. Checked in an x86
emulator. Gain 200% by default (avp2src uses 2x for the same reason).

## phcli.dll (Primal Hunt community client fix)

The user's Primal Hunt has `phcli.dll` (April 2022) and a `dinput.dll` that loads it, from a community fix pack
(it adds an FPS display and frame limit, console logging, crash dumps, ...). It hooks lithtech.exe's
`LoadLibraryA` of the renderer and patches the module it loaded as if it were the stock PH `d3d.ren`: a call
written at +0x1B9FF and 0.5f into eight floats at +0x5DFA4 to +0x5E16C. With our renderer those offsets are our
code and read-only data, so Primal Hunt crashed at start (access violation in phcli.dll at +0x50BD, writing to
the renderer's base + 0x5DFA4). Our DllMain runs inside that LoadLibraryA, before phcli continues: it changes
phcli's `push 0` at +0x509E into `jmp +0x50ED` (return the module untouched), only when the bytes of that
function match. The log says "phcli.dll ... renderer patch skipped". phcli's other patches (lithtech.exe call
sites 0x48B77E, 0x436952, 0x44B0A3, cshell) are left alone; none overlaps ours.
