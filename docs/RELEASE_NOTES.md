# Release notes

## 0.5.0-test2 (since 0.5.0-test1, a test release)

### Sharp stars

- The AI upscaler turns small stars into soft blobs. The texture tool now redraws the stars of the upscaled starfields as sharp points, in the same places and colours, and keeps the nebulae: the menus' space backdrops and the levels' night skies.
- `PACK_TEXTURES.bat` does it for anything it packs. If you packed before this release, run `SHARPEN_STARS.bat` once (about a minute per game).
- These textures are kept uncompressed, because compression would blur the points again.

### Faster

- Single player is no longer held at 60 frames a second. AVP2's client shell capped it there (the `FrameLimit` setting only counted in multiplayer) and spent the rest of each 1/60 s in a busy wait. The cap now follows `avp2m_maxfps` (0: none, so vsync or your display decides). `avp2m_sp60 1` keeps the old 60. Primal Hunt had no such cap.
- Scenes with many characters ran far slower than they should: the marine intro's hangar went from about 19 to about 140 frames a second (3440x1440, RTX 5070 Ti). Model vertices are now built in system memory and copied to the GPU in one go, and the smoothing's vertex matching uses a hash table and is reused between frames instead of being sorted again each frame.
- `avp2m_prof 1` writes where each frame's time goes to the log every 5 seconds.

### HDR display output (new, off by default)

- `avp2m_hdrout 1` (with `avp2m_hdr` on and Windows HDR turned on): the game goes to an HDR display. The picture sits at paper white (`avp2m_paperwhite`; by default the same as Windows' SDR content brightness) and the 3D scene's highlights rise above it to `avp2m_peaknits` (1000): muzzle flashes, lamps, explosions. The HUD and menus stay at paper white.
- Glow (`avp2m_bloom`): flares, muzzle flashes and lamps bleed coloured light. On by default with HDR output; `avp2m_bloom 100` turns it on in SDR too.
- Muzzle flashes (`avp2m_glowmuzzle`, 180%) and lamp flares and flashlights (`avp2m_glowlights`, 140%) are brighter light sources with `avp2m_hdr` on, so they glow and reach the HDR display's peak.
- Richer colour on sprites and particles (`avp2m_sprsat`, 140%).

### Keys

- The burst screenshot key is now the 0 key (above the letters; was F11). `avp2m_burstkey` picks another (122 for F11, 96 for numpad 0).

### First-person weapon on wide screens

- The first-person weapon sits a little right of the middle of a wide screen, as modern games place it, instead of where the 4:3 picture left it; a free left hand moves out in proportion. `avp2m_vmanchor` (percent, 25; 100 puts the weapon against the screen's edge, 0 leaves it as at 4:3).
- The weapon and hands are drawn as the original renderer drew them: with a near plane of 0.01 instead of the level's, so the part right in front of the eye (the back of the pulse rifle) is no longer cut away, and always in front of the level (the left hand no longer disappears into walls).

### View tuning panel

- Press Delete in game: the mouse is freed and a panel shows sliders for the level's field of view and the first-person weapon's field of view, size and position, and a stretch that spreads the weapon's near end out to the screen's edge (the cut-off back of the pulse rifle no longer shows on a wide screen). The game pauses while it is open, as with the Escape menu (input off, the world stopped). Changes show at once; closing the panel (Delete again) saves them to `avp2m_view.cfg`. `avp2m_devkey` picks another key.

### Humans less shiny

- An optional low-key film grade for humans (`+avp2m_humangrade 100`, off by default): colours a little greyer and cooler, highlights eased, a touch darker, after the marines in the films. `+avp2m_softlight 1` wraps and rolls off the light on characters instead of clipping it.
- Humans and predators get 30% of the model smoothing (`avp2m_smoothhuman`, `avp2m_smoothpred`); the full curve made them look puffy. Aliens keep all of it.
- Displacement (the height-map surface detail) now applies to aliens only; on predators and humans it looked lumpy rather than detailed. Their smoothing stays.
- Marines and other humans no longer have a sheen or a bright rim: cloth and skin are as matte as the level's surfaces, with a softer relief so fabric doesn't crinkle like plastic. Only bare metal (grey, fairly bright parts) keeps a small highlight from a real light.

### Fixed

- Primal Hunt: the Graphics options screen showed 640x480 instead of your resolution, and leaving it restarted the game at 640x480 with the original renderer (the desktop's resolution changed and the game hung). Primal Hunt's menu listed the display modes of the first renderer it found in the game folder, which is usually the original `d3d.ren`. It now lists only the modes of the renderer you are playing with.
- Primal Hunt: the Resolution row now finds the current mode when the game's settings name the display the way the original renderer did (`display`).
- Changing the resolution in the Graphics menu was tested in both games (3440x1440 to 2560x1080 and back): the game restarts its renderer at the new size and carries on.
- Normal maps: on characters lit from the side, whole triangles of faces and clothes turned cream white or dark in hard-edged patches (the marine intro's commander showed it most). The bumps now add to or take from the light the engine gave the surface instead of multiplying it, which matched before in lit areas but blew up where the surface turns away from the light.
- Windowed mode with a game resolution larger than your desktop (for example 3440x1440 on a 2560x1080 screen): the window ran off the bottom of the screen. It is now shrunk to fit above the taskbar, keeping its shape; the game still renders at its own resolution and the mouse lines up.

## 0.5.0-test1 (since 0.4.0, a test release)

A test release for the new graphics: upscaled textures made on your own PC, normal maps and sheen,
smoother and more detailed characters, sharp menus, and a Graphics menu crash fixed.

### Upscaled textures, made on your own PC

- `UPSCALE_TEXTURES.bat` with `avp2m_textures.exe`: put both in your game folder and run the .bat. It takes every texture out of your own install, AI-upscales it 4x on your graphics card (Real-ESRGAN, downloaded once), and packs the result into `mods\textures`. The game uses it automatically.
  - Repeating textures stay seamless.
  - Cut-outs (grates, fences) keep their transparency.
  - It can be stopped and started again.
  - It needs several GB of free space while it works.
- The textures are compressed for the graphics card, so a level's upscaled textures fit in the 32-bit game's memory and load quickly.
- Nothing from the games is shipped: everything is made from the copy you own. Don't share the results.
- Your own texture packs work too: a PNG or DDS in `mods\textures` with a texture's path replaces it (for example `mods\textures\WorldTextures\Walls\x.dds`).
- `avp2m_texmods 0` turns replacement textures off.

### Normal maps and sheen

- Every upscaled texture gets a normal map, so walls, armour and skin catch the light.
  - Characters use the real direction of the lights around them.
  - Walls take theirs from the level's baked lighting.
  - Human skin gets only fine detail, and its AI-painted look is softened.
  - Aliens get deep relief and a wet sheen.
  - The Predalien has a glossy carapace and satin skin.
  - Predators get metal armour with sharp highlights over a softer skin.
- `avp2m_normals` sets the strength (percent, 100 by default).
- `avp2m_gloss` sets the sheen (percent, 100 by default).
- **[** turns normal maps off and on, to compare (was End; `avp2m_normalskey`).
- A mod can bring its own normal map as `<name>_n.dds` or `_n.png`.

### Being tested: model smoothing

- `avp2m_smooth` (percent, 100 by default) rounds off characters' outlines: heads, shoulders, the alien's dome. The graphics card subdivides their triangles as they are drawn; the game and its files are not changed.
- Each model is smoothed as one piece, so faces and heads don't split apart.
- `avp2m_smoothdetail` sets how finely they are subdivided (160 by default; higher is finer).
- Small details (teeth, claws) keep their shape.
- **]** turns it off and on (was Home; `avp2m_smoothkey` picks another key).
- Tell us about gaps, puffy parts or flicker.

### Being tested: displacement

- On smoothed characters, the surface is pushed in and out by a height map made from the upscaled skin: an alien's ridges and tubes, a predator mask's brow and dome stand out, outlines included.
- `PACK_TEXTURES.bat` makes the height maps (`<skin>_h.dds`) for character skins. If you upscaled before this release, run `MAKE_HEIGHT_MAPS.bat` once (a few minutes per game).
- Strongest on aliens, gentle on predators and marines. Texture seams stay closed.
- `avp2m_displace` sets the strength (percent, 100 by default, up to 400). **\\** turns it off and on (was Page Up; `avp2m_displacekey`).

### Sharper menus

- Menus are drawn at your screen's resolution instead of a 640x480 page stretched to fit, so the menu characters, planets and stars are much sharper. `avp2m_menuss 0` goes back to the old way.
- Menu fonts and help text can be AI-upscaled too. The game hands them over without file names, so they are collected while you look at the menus: start once with `avp2m_surfdump 1` (Extra command line in the launcher: `+avp2m_surfdump 1`), visit the menus, then run `UPSCALE_MENUS.bat`. `avp2m_surfmods 0` turns the upscaled menu art off.

### Fixed

- Leaving the Graphics options screen crashed the game. The screen showed no Resolution row: the renderer named its display modes differently from the original renderer, so the menu's list stayed empty. It now shows your resolution, and leaving it works.
- Opening the Graphics options screen crashed when the game's resolution wasn't one your display offers (for example after moving to another monitor).

## 0.4.0 (since 0.3.0-test1)

The 3D world now matches the original renderer. We checked it against screenshots of the original game on the alien intro cutscene, the first alien, marine and predator levels, and in multiplayer.

### Looks like the original

- **Brightness and lighting**
  - Lights meant only for characters no longer light walls. This fixes blown-out walls and black corridors, for example at the alien start.
  - Lightmaps are doubled when the game's Saturate setting is on.
  - Level vertex lighting, animated light layers and dynamic lights all match the original.
- **Fog** follows the level's fog settings, including AVP2's vertical fog. It applies to the level, characters, sprites, particles and the sky.
- **Sky** is drawn as the original draws it: layers painted in order, back faces skipped, sky fog. Sky openings hide whatever lies behind them, which fixes the half-black sky in the alien intro.
- **Alien Hunting vision** has its inverted, full-bright look and the vignette across the whole width.
- **Characters and objects**
  - Models with many parts appear: the power loader in the alien intro was missing.
  - See-through world objects (glass, grates, light beams) are blended as in the original.
  - Sprites are lit by the level.
- **Which level surfaces are drawn** now follows the level's own visibility BSP, as the original does in play.

### New launcher

- `AVP2M_Launcher.exe` replaces the .bat files. Put it in your AVP2 or Primal Hunt folder, choose the resolution, window or full screen, VSync and frame cap, intro movies, weapon view, HDR, sharpening and the options below, then press Play. Settings are saved next to it. The .bat launchers still work.

### Sharper picture: AMD FSR 1

- `avp2m_sharpen` (percent, 0 = off; try 30-60) sharpens the picture with AMD FSR 1's RCAS.
- `avp2m_fsr 1` upscales with AMD FSR 1 (EASU) when the game runs at a lower resolution than your screen, instead of a plain blur. For example, run 2560x1080 on a 3440x1440 screen.
- Both are off by default.

### Launch and video

- The intro movies play through new DirectDraw stand-ins. The launchers skip them by default: set `SKIPMOVIES=0` to watch.
- The launch splash shows whole, at 4:3.
- The mouse pointer no longer sits stuck in the middle of the screen while the game loads.

### Widescreen

- Target markers stay on their targets: the predator's auto-target and lock-on brackets, and the smart gun's tracking.
- New option `avp2m_vmfov` (0 to 100) for the weapon view on wide screens. It's off by default.
- New option `avp2m_scope43`: the rail gun scope keeps its 4:3 shape, with black beside it, instead of being stretched. It's off by default.

### Frame rate

- The world no longer runs fast above 100 frames a second, in AVP2 and in Primal Hunt. The game's world tick is limited to every 10 ms in memory; `avp2m_worldtick 0` turns this off.
- Animations, and the rate of fire that weapon animations drive, no longer run slow at high frame rates. The engine used to drop part of a millisecond every frame; `avp2m_animms 0` turns this fix off.
- The engine clock, and the game's own clock, are precise to below a millisecond (they use the performance counter); `avp2m_qpcclock 0` turns this off.

### Being tested (off by default)

- `avp2m_movefix 1`: movement and effects as at 60 frames a second at any frame rate.
  - Stopping from slow speeds, crouch and ladder sliding, and the smallest moves.
  - How soon debris and shells stop bouncing.
  - How often fires throw sparks.
- `avp2m_mousefix 1`: mouse look turns by how far you move the mouse, not more at higher frame rates. `avp2m_mousegain` (percent, 200 by default) sets the speed.
- `avp2m_hostsafety 1`: when you host from the game, other players can no longer run console commands or triggers on your server (open doors, end the level), a player your server refused (wrong password, full) is kicked if they come in anyway, and player names are cut to 31 characters.
- `avp2m_phfixes 1` (Primal Hunt): four game bugs fixed. Recoil no longer shoves your weapon off, a cloaked weapon stays faintly visible, fading coloured fog keeps its colour, and losing one carried turret no longer loses both.
- `avp2m_browsersafety 1`: the server list cuts each server's texts (name, map, players) to 80 characters, so a server with a giant name can no longer crash or take over your game when you open the list.
- `avp2m_pvs 1`: draw only the level surfaces the level's own visibility reaches, as the original does (AVP2 and Primal Hunt). Tell us if any wall goes missing.

### Community patches

- AVP2 with the community `AVP2P5.REZ` (which carries its own build of the game code): the movement fix and the safer server list find their places in that build too.

### AVP2's campaigns inside Primal Hunt (experimental)

- With Primal Hunt, the launcher can start one game with all six campaigns: Primal Hunt's Corporate, Predator and Predalien, and beside them AVP2's Marine, Predator and Alien, each with its own menu model and chapter list. Tick **AVP2 campaigns in the Primal Hunt menu (one game)**; it needs your AVP2 folder set in the launcher.
- When you press Play, the launcher builds an `avp2m_merge` folder from your own two installs: the combined mission list, and AVP2's drone as the AVP2 Alien menu model. Nothing from either game ships with this project.
- Primal Hunt's own campaigns, missions and saves are unchanged. Untick the option to play Primal Hunt on its own.

### For bug reports

- Hold F11 in game to save a burst of screenshots to `avp2m_burst\`. The burst also writes diagnostics to `avp2m_d3d11.log`: the visible objects, the sky layers, and the surfaces along the view at a few points of the screen.

### Known issues

- At 21:9 the weapon and hands can show their edges at the sides. Try `avp2m_vmfov` and tell us which value looks right.
- Zoom scopes may look stretched sideways on wide screens; try `avp2m_scope43 1` for the rail gun. Aim is not affected.
- The unified game's menu patch is matched to Primal Hunt's 1.0.9.x game code; on another build it switches itself off and the menu shows Primal Hunt's three campaigns only.
