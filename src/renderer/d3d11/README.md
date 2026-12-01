# avp2m_d3d11.ren: Direct3D 11 renderer

A from-scratch replacement for the stock Direct3D 7 renderer (`d3d.ren`), written against the interface in [`../render_struct.h`](../render_struct.h). It works with both AVP2 1.0.9.6 and Primal Hunt, which share the interface.

## Status: milestone 1 done, milestone 2 (3D) in progress

**Works**, tested in AVP2 1.0.9.6 on Windows 11:
- Direct3D 11 device and swap chain (flip model, falling back to the older blt model), with vsync
- All 2D drawing: menus, fonts, HUD, motion tracker, message panels, fades and transparency. That covers surfaces, color keys, all 7 optimized-2D blend modes, and the optimized-2D color and alpha.
- Clear (full and partial)
- **Windowed mode is centered correctly.** The stock renderer centers vertically using the horizontal offset, which puts the window off-screen on wide displays.
- **Borderless fullscreen** on the current monitor, with the image scaled at the correct aspect ratio and black bars as needed. No display-mode switch.
- Display-mode list from DXGI (every mode the monitor supports, plus the classic 4:3 modes)
- Survives the engine's unload/reload of the renderer on every focus loss

**3D so far:**
- Camera from the engine's scene description (position, quaternion, FOV, viewport)
- All level geometry from the engine's world data, textured (32-bit and DXT1/3/5, mipmapped, anisotropic filtering), with depth buffering. Textures are fetched through the engine's own GetTexture/FreeTexture callbacks.
- Particles (smoke, sparks, blood) from the engine's particle lists, as camera-facing quads. Sized with the original formula (measured from the stock renderer); bullet-impact smoke matches the stock renderer on screen.
- Dynamic lights (flares, the marines' shoulder lamps, muzzle flashes) on level surfaces, per pixel.
- The global sky light (moonlight) on vertex-lit level surfaces, as in the stock renderer.
- Screen locking (the engine's direct pixel drawing, used during loading).
- Canvases: effects the game draws itself through the renderer's canvas interface, such as the marines' shoulder-lamp beams.
- Attachments (a marine's rifle and shoulder lamp) and translucent or additive models (object alpha below 255, e.g. a cloaked Predator; not yet seen in a level).
- Objects from the engine's visibility query. Sprites are drawn (billboards and rotatable sprites, alpha/additive/multiply), which brings back the main menu's starfield and planets.
- World models (doors, lifts, rotating parts) follow their current transform.
- The sky: the level's sky geometry is drawn from its own sky camera behind everything else.
- Models: characters, creatures and the first-person weapon and arms, animated by the engine's skeleton and skinned here. Model lighting follows the original formula, measured from the stock renderer: light grid ambient, the level's global (sky) light, nearby static and dynamic lights, and the game's model hook.
- Static lighting: lightmaps (packed into 2048×2048 atlas pages, bilinear-filtered with clamped borders) and per-vertex gouraud light, both decoded from the level's `LightAnim_BASE` data. Brightness and color match the stock renderer.

**Not yet:**
- Visual check of flickering lights: animated light animations are relit when they change, but the ones in "Unwelcome Guests" are far from the start and haven't been looked at yet. Sky sprites and models, model LODs
- No visibility culling. The whole level is one set of draw batches, which modern GPUs handle easily for 2001-era levels.
- **Video playback:** `GetHook("LPDIRECTDRAW"/"BACKBUFFER")` returns NULL, so the engine skips the intro videos cleanly.
- Screenshots, `RenderCommand` console commands, and the rarely used screen lock/warp slots

## Using it (testing only, not playable yet)

1. Put `avp2m_d3d11.ren` in the game folder.
2. In `autoexec.cfg`, set `"RENDERDLL" "avp2m_d3d11.ren"`.
3. Optional: start with `+windowed 1` for a window, or `+windowed 0` for borderless fullscreen.

**Don't change the resolution in the game's Graphics menu while the stock `d3d.ren` is also in the folder.** The engine lists modes from every `.ren` file, and choosing one of the stock renderer's modes switches back to it. For testing, use a copy of the game folder with `d3d.ren` renamed (e.g. to `d3d.ren.stock`).

Console variables:

| Variable | Default | Meaning |
|---|---|---|
| `windowed` | 0 | 1 = window, 0 = borderless fullscreen |
| `avp2m_vsync` | 1 | 0 disables vsync. The game is uncapped without it. |
| `avp2m_lmscale` | 100 | Light brightness in percent (lightmaps and vertex light). Read live. |
| `avp2m_hdr` | 0 | HDR scene rendering: 1 = ACES filmic tone mapping, 2 = Reinhard. The 3D scene renders into a 16-bit float target and is tone mapped before the HUD is drawn, so the HUD is unaffected. Read live. |
| `avp2m_exposure` | 100 | HDR exposure in percent. Read live. |
| `avp2m_modelsat` | 200 | Model color multiplier in percent (the original uses 2×). Read live. |
| `avp2m_psize` | 100 | Extra particle size multiplier in percent, on top of the original's sizing. Read live. |
| `avp2m_dlscale` | 100 | Strength of dynamic lights (flares, lamps) on level surfaces in percent; 0 turns them off. Read live. |
| `avp2m_worldsun` | 1 | 0 turns off the global sky light on vertex-lit level surfaces. Read live. |
| `avp2m_skinnorm` | 1 | Divides vertex weights by their total when it is not 1 (fixes the PH Zeta Site head spikes); 0 skins like the stock renderer. Read live. |
| `avp2m_widescreen` | 1 | Hor+ widescreen: on a window wider than 4:3, full-screen 3D scenes fill the whole width with a wider horizontal FOV (same vertical FOV). Menus, HUD and sub-rect scenes stay 4:3 in the middle. 0 gives the old pillarbox. Read at startup. |
| `avp2m_hudedges` | 1 | In widescreen gameplay, moves HUD elements in the outer parts of the 4:3 screen to the screen edges and stretches full-screen overlays. Read at startup. |
| `avp2m_worldtick` | 1 | AVP2 1.0.9.6 and Primal Hunt: the single-player / listen server runs a world tick only once 10 ms have passed (an in-memory wrapper around `lithtech.exe` CServerMgr::Update, `src/compat/timing_fixes.c`). Stock adds at least 10 ms of game time per frame, so above 100 FPS the world ran fast (2.4x at 240 FPS). 0 turns the gate off. Read every second |
| `avp2m_animms` | 1 | Animations keep the fraction of a millisecond each frame (avp2src M-11): the engine advanced them by whole milliseconds and dropped the rest, so at 240 FPS animations and the rate of fire ran about a twentieth slow. In memory at the 5 client call sites and the per-object server site (once per tick), AVP2 and Primal Hunt. 0: stock truncation. Read every second |
| `avp2m_qpcclock` | 1 | The engine clock (`time_GetTime`) from the performance counter instead of `timeGetTime`'s whole milliseconds (avp2src M-12). 0: stock. Read every second |
| `avp2m_movefix` | 0 | Test: movement amounts per 60th of a second (avp2src M-14): the stop speed, the minimum move, the crouch/ladder "don't skid" damping, the speed at which debris and shells come to rest and the fire spark chance, in cshell.dll, AVP2 and Primal Hunt. At 60 fps nothing changes; at high frame rates crouch-stops and ladders feel as at 60. 0: stock. Read every second |
| `avp2m_mousefix` | 0 | Test: mouse look turns by how far the mouse moved, at any frame rate. Stock counts each mouse event's motion again in the next frame and for every other event read before it, so the same movement turns further at higher frame rates (avp2src RETAIL_BUGS). In lithtech.exe's input_ReadActions (AVP2 and Primal Hunt), mouse motion is now counted once. Read every second |
| `avp2m_mousegain` | 200 | With `avp2m_mousefix 1`: mouse motion x this percent. Stock at 60 fps or more turned about 2-2.8x the motion, so 200 keeps the familiar speed. Adjust with the in-game sensitivity as usual |
| `avp2m_hostsafety` | 0 | Test: safety of a game you host (or single player), AVP2 and Primal Hunt (Object.lto). Console commands and triggers are accepted only from your own client (stock AVP2 runs any player's); a client the server refused (password, full, class lock) that enters anyway is kicked; player names are cut to 31 characters. Not for dedicated servers. Read every second |
| `avp2m_phfixes` | 0 | Test, Primal Hunt only: four retail gameplay bugs. The recoil effect no longer shoves the first-person weapon about a unit off; a cloaked weapon keeps its minimum visibility (it changed the red instead); a fading coloured fog volume keeps its colour; losing one of two carried turrets no longer loses both. Read every second, switches both ways |
| `avp2m_browsersafety` | 0 | Test: server browser safety, AVP2 and Primal Hunt. Texts from a server's GameSpy reply (name, map, game type, version, player names) are cut to 80 characters, so they can't overrun the browser's 128-byte buffers (a long server name could take over the game); race numbers outside 0..3 are shown as 0. Hooks the GameSpy SDK's value functions in cshell.dll; does nothing if a patch replaced them. Read every second |
| `avp2m_fsr` | 0 | AMD FSR 1 upscaling (EASU) of the game picture when the window is larger than the game resolution: run the game at a lower resolution (for example 2560x1080 in a 3440x1440 window) and it is upscaled with FSR instead of a plain bilinear filter. Read every 2 s |
| `avp2m_sharpen` | 0 | AMD FSR 1 sharpening (RCAS), in percent: 0 off, 100 FSR's maximum (try 30-60). Works with or without `avp2m_fsr` (without it, only when the game resolution matches the window). Read every 2 s |
| `avp2m_video` | 1 | Video playback: `GetHook("LPDIRECTDRAW")` / `("BACKBUFFER")` return DirectDraw stand-ins for the engine's Bink player; each decoded frame is drawn into the game target (centred 4:3 like the menus). 0: no video (the old behaviour) |
| `avp2m_maxfps` | 0 | Frame rate cap (0 = off). Works with or without vsync. Read live. The log prints the average frame rate every 10 s. |
| `avp2m_cursorhooks` | 1 | Hooks and logs the game's Windows cursor calls, mapping game-mode-sized clip rectangles and points to the scaled image. Read at startup. |
| `avp2m_quitafter` | 0 | Closes the game this many seconds after the first frame (unattended test runs). |
| `avp2m_shotevery` | 0 | Saves the game image every N seconds to `avp2m_shots\shot_NN.bmp` (up to 20). `MakeScreenShot` from the engine also works now. |
| `avp2m_untextured` | 0 | 1 draws level surfaces that have no texture at all as plain white (diagnostics). Read at level load. |
| `avp2m_skypass` | 1 | 0 skips the sky pass (diagnostics). Read per frame. |
| `avp2m_wmvis` | 1 | Draws world-model BSPs (doors, volumes) only while a visible object uses them; 0 draws all of them (diagnostics). Read live. |
| `avp2m_wmstrict` | 1 | 0 also draws lit world models the engine did not report visible, unless an invisible object owns them (diagnostics; brings back trigger brushes). Read live. |
| `avp2m_visbsp` | 5 | Which level polygons are drawn. 5 (stock in play, default; 3 with `avp2m_parity 0`): only the polygons the VisBSP's leaves list (WorldBsp +0x90/+0x94), whichever BSP they belong to; falls back to 3 when there is no list. 4 (test): only GetVisBSP's own polygons (stock's DrawAll fallback). 3: VisBSP polygons replace main-world polygons they repeat with the same texture and borrow their lightmaps; 2 skip VisBSP duplicates; 1 draw both; 0 never draw the VisBSP. Read at level load. |
| `avp2m_genmips` | 1 | Build missing mip levels on the CPU for 32-bit textures the engine hands over with a short chain (stops minified textures shimmering). |
| `avp2m_envmap` | 1 | Models with FLAG_ENVIRONMENTMAP add the environment texture linked from their skin (SharedTexture +0x28) as a sphere map with ADDSIGNED, like stock. |
| `avp2m_twincull` | 1 | Model pieces that have a twin (same vertex positions, reversed winding, own texture mapping) get back-face culling: 1 culls counter-clockwise like stock D3DCULL_CCW, 2 the other way (if the wrong side shows), 0 off. |
| `avp2m_menuzoom` | 1 | At resolutions of 960x720 and up, frames without a level scene (menus, loading screens) show the game's centred 640x480 page scaled to the window height; the mouse follows. 0 shows them at their native pixel size. |
| `avp2m_squarepx` | 1 | Correct field of view for the screen shape. 1: menu scenes get square pixels from the horizontal FOV, level scenes get Hor+ (game vertical FOV kept, horizontal widened). 2: every scene from the horizontal FOV. 0: off |
| `avp2m_mdlcull` | 1 | Cull back faces of all model pieces like stock (mirrored models cull the other side). 0: only twin pieces |
| `avp2m_atestskip` | 1 | Skip the model alpha test for textures it would remove entirely (head skins with alpha 0 everywhere) |
| `avp2m_wmpose` | 1 | Place moved lifts and doors from their object position and rotation (the engine leaves the +0x1F8 transform at identity) |
| `avp2m_hiverts` | 1 | Draw world polygons with their render vertex count (+0x56, includes T-junction fix vertices) like stock. 0: the simplified count (+0x54) |
| `avp2m_saturate` | -1 | Lightmap doubling. -1 follows the engine's `Saturate` console variable (stock: 2 x lightmap x texture when on, the AVP2 default); 0 off, 1 on |
| `avp2m_parity` | 1 | Master switch for the avp2src-derived behaviour below (`rawvc`, `vcsat`, `worldatest`, `mdlatest`, `fullbright`, `wtobj`, `dlstock`, `fog`, `screenpass`, `sprlight`). 0 turns them all off at once to compare with the earlier look; a cvar set on its own still wins |
| `avp2m_rawvc` | 1 | Polygons with no lightmap and no light animation use the vertex colours stored in the level, as stock does. 0: the old fixed grey |
| `avp2m_vcsat` | -1 | Vertex-lit world colours are doubled when `Saturate` is on, as stock's gouraud ramps are (-1 follows `Saturate`, 0/1 force) |
| `avp2m_worldatest` | 1 | Alpha-test only world models of visible chromakey objects (FLAG2_CHROMAKEY), as stock; the level itself is solid. 0: the old rule (cut every world texel under half alpha) |
| `avp2m_mdlatest` | 1 | Alpha-test only chromakey models, as stock. 0: every solid model piece is alpha-tested |
| `avp2m_fullbright` | 1 | Fullbright textures (DTX flag 1): their bright texels (alpha) drawn over the lit surface, as stock's extra pass |
| `avp2m_wtobj` | 1 | Translucent world models: tinted and faded by the object's colour and alpha, additive when their first surface has 0x80000, alpha-less textures blended by the object alpha only (stock). 0: texture alpha only |
| `avp2m_dlstock` | 1 | Dynamic lights on the world with stock's formula: (2 x colour - 1) x min(1, (1 - d²/r²) x LightSaturate), no N.L, added to the lightmap before Saturate doubles it (half that on vertex-lit surfaces). 0: the old linear N.L light added after |
| `avp2m_fog` | 1 | Level fog as stock: `FogEnable`, `FogR/G/B`, `FogNearZ/FarZ`, and AVP2's vertical fog (`VFog`, `VFogMinY/MaxY`, `VFogMinYVal/MaxYVal`, `VFogMax`, `VFogDensity`), per pixel on the world, models, translucent surfaces and sprites (additive towards black, multiplicative towards white); not on the sky, as stock. 0: off |
| `avp2m_screenpass` | 1 | The scene's light scale (SceneDesc +0x50) and light add (+0x74), stock's two full-screen passes (`LightAddPoly` gates the add), applied in each 3D draw; and its world colour (+0x5C) on the world's and models' lighting. 0: ignored |
| `avp2m_sprlight` | 1 | Sprites without FLAG_NOLIGHT (0x200) are lit as stock: (colour x world colour + dynamic lights) x the light grid at the sprite. 0: object colour only |
| `avp2m_lightflags` | 1 | Lights obey FLAG_ONLYLIGHTOBJECTS (not on the world) and FLAG_ONLYLIGHTWORLD (not on models), as stock's ApplyVisibleDynamicLight. 0: every light lights everything (blew out the walls at the alien start). Follows `avp2m_parity` |
| `avp2m_fogsqrt` | 1 | Fog colour through stock's sqrt(c / 512) curve (d3d_PackSqrtRGB). Follows `avp2m_parity` |
| `avp2m_vision` | 1 | Follow the vision-mode console variables: `LMFullBright` (world at texture brightness) and `InvertHack` (the scene inverted after all objects), set by the alien's Hunting vision. Follows `avp2m_parity` |
| `avp2m_wideoverlay` | 1 | Full-view camera overlays (vision-mode sprites sized to the game's 4:3 view) are widened to the wide screen |
| `avp2m_scope43` | 0 | The rail gun scope overlay keeps its 4:3 shape in the middle with black beside it (as avp2src M-1), instead of being widened. Matched by texture file name (`RAILGUN` or `SCOPE`); the log lists every camera overlay's file name once and whether it was widened. Read at level start |
| `avp2m_vmfov` | 0 | Weapon and hands (camera-space models) with a narrower FOV than the Hor+ level view: 0 = the level FOV, 100 = the game's 4:3 horizontal FOV over the whole width, in between blends. Camera-space sprites (muzzle flashes) follow. Read every frame |
| `avp2m_skystock` | 1 | Sky as stock's d3d_DrawSkyObjects: no depth test, objects painted in list order, tinted by their colour and alpha, translucent or additive by their first surface. 0: the old depth-tested sky |
| `avp2m_skycull` | 1 | Sky faces drawn only when the sky camera is in front of them (stock). 2 flips the winding, 0 draws both sides |
| `avp2m_skyfog` | 1 | Sky fog as stock: the level's fog colour over `SkyFogNearZ`..`SkyFogFarZ` from the sky camera, unless the sky object has FLAG_FOGDISABLE. Follows `avp2m_parity` |
| `avp2m_skyportal` | 1 | Sky portals (SURF_SKY) are drawn depth-only before the level, so what lies behind them (outside the level) stays hidden, then their depth is reset where they stayed in front so objects still show against the sky. Read at level load |
| `avp2m_pvs` | 0 | Test: draw only the level polygons the engine's visibility reaches from the camera, as stock does (the world tree's vis query, MainWorld +0x6C vtable 0x14, with a leaf callback; indexed draws of the visible triangles). AVP2 1.0.9.6 and Primal Hunt. Falls back to drawing everything when the query reaches nothing. The log says how many triangles were drawn. Read every frame |
| `avp2m_skyroom` | 1 | Batches lying inside the sky box are left out of the main view (found nothing in the levels tried; kept as a guard) |
| `avp2m_pillarsplash` | 1 | The 640x480 launch splash keeps its 4:3 shape (black bars) instead of being stretched; the menu zoom leaves that frame whole |
| `avp2m_skydiag` | 0 | Diagnostics: during a burst, each image shows one sky object alone (logged) |
| `avp2m_visbsplm` | 1 | VisBSP copies borrow the main-world surface's lightmap. 0 (test): draw them unlit at full texture brightness, as stock draws a surface without lightmap data. 2 (test): use the engine's own vertex colours (vertex +0x14), as stock 0x1002329f does |
| `avp2m_diag` | 0 | Per-frame traces: the a_open dropship and the `final_pad` lift (diagnostics) |
| `avp2m_solo` | (empty) | Draw only world BSPs whose name starts with this (diagnostics) |
| `avp2m_probebsp` | (empty) | Log every polygon of a named BSP at level load: flags, texture, lightmap, light references, corners (diagnostics) |
| `avp2m_probex` / `y` / `z` / `r` | 0 | Log every polygon within r of a point at level load (diagnostics) |
| `avp2m_worldtrans` | 1 | Draws transparent-flagged level surfaces (surface flag 0x08: grates, glass, mist and grime overlays) alpha-blended after the solid world; 0 draws them solid with an alpha cut-off (old behaviour). Read at level load.; 2 (test): as stock, only world models whose first surface has 0x08 are blended, whole |
| `avp2m_keepalive` | 1 | In fullscreen, keeps the game running when it loses focus (alt-tab) instead of letting the engine shut down and exit. Read at startup. |
| `avp2m_mousemap` | 1 | Maps Windows mouse positions (menu clicks and hover) from the scaled fullscreen image back to game pixels. Read at startup. |
| `avp2m_shotms` / `avp2m_shotdelay` / `avp2m_shotmax` | 0 / 0 / 20 | Test runs: screenshot interval in milliseconds (overrides `avp2m_shotevery`), seconds to wait before the first shot, and the most shots to save (up to 999). |
| `avp2m_burstkey` / `avp2m_burstms` / `avp2m_burstmax` | 122 (F11) / 100 / 600 | Bug reports: hold the key (Windows virtual-key code; 0 disables) to save the game image every N ms to `avp2m_burst\\` in the game folder, up to the maximum per session. The first frame of a burst also logs every visible model, the sky objects and the nearest surfaces along the view at five points of the screen. |
| `avp2m_winlog` | 1 | Logs the game window's activate, focus, size and close messages. Read at startup. |
| `avp2m_shadowlm` | 3 | Shadow-mask light animations: 0 off, 1 colour x mask, 2 colour x mask x falloff x N.L, 3 stock (colour x mask x min(1, LightSaturate x (1 - d²/r²)), 64 steps). Read at level load. |
| `avp2m_lightanims` | 1 | 0 stops relighting animated lightmaps (diagnostics). Read live. |
| `avp2m_hidemask` / `avp2m_hidematch` | 0 | Diagnostics: hide level surfaces whose flags & mask == match (decimal values). Read at level load. |
| `avp2m_shotdir` | avp2m_shots | Folder name (no path) for `avp2m_shotevery` screenshots. |
| `avp2m_lmdump` | 0 | 1 writes lightmap atlas page 0 to `avp2m_lmpage0.bmp` at level load (diagnostics). |
| `avp2m_lmdebug` | 0 | Debug views: 1 light only, 2 vertex light, 3 lightmaps, 4 lightmapped (red) vs gouraud (green). Read live. |

It writes `avp2m_d3d11.log` next to the DLL.

## Notes for contributors

- **The game's menu code only offers 4:3 modes,** even though the renderer reports every mode. That filter is in `CShell.DLL`, which we keep stock. True widescreen (Hor+) will come from rendering a 4:3 mode wider and adjusting the camera FOV through the hook layer, not from this mode list.
- Surfaces are CPU buffers in X8R8G8B8 (the engine writes pixels after `LockSurface`, using the pitch from `GetSurfaceInfo`). They're uploaded to B8G8R8A8 textures on first use after a change, with the color key turned into alpha. A key of `0xFFFFFFFF` means opaque.
- The engine draws text one glyph at a time from wide font strips, so 2D quads are batched by texture and blend state.
- Everything is drawn into a game-resolution render target, then scaled to the window at Present. That's where future upscaling and filters can go.

Shaders are compiled at run time; `tools/check_hlsl.py` compile-checks them offline with glslang's HLSL front end (`apt install glslang-tools`).
