# Release notes

## Next release (since 0.3.0-test1)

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

### Launch and video

- The intro movies play through new DirectDraw stand-ins. The launchers skip them by default: set `SKIPMOVIES=0` to watch.
- The launch splash shows whole, at 4:3.
- The mouse pointer no longer sits stuck in the middle of the screen while the game loads.

### Widescreen

- Target markers stay on their targets: the predator's auto-target and lock-on brackets, and the smart gun's tracking.
- New option `avp2m_vmfov` (0 to 100) for the weapon view on wide screens. It's off by default.

### Frame rate

- The world no longer runs fast above 100 frames a second, in AVP2 and in Primal Hunt. The game's world tick is limited to every 10 ms in memory; `avp2m_worldtick 0` turns this off.
- Animations, and the rate of fire that weapon animations drive, no longer run slow at high frame rates. The engine used to drop part of a millisecond every frame; `avp2m_animms 0` turns this fix off.
- The engine clock is precise to below a millisecond (it uses the performance counter); `avp2m_qpcclock 0` turns this off.

### For bug reports

- Hold F11 in game to save a burst of screenshots to `avp2m_burst\`. The burst also writes diagnostics to `avp2m_d3d11.log`: the visible objects, the sky layers, and the surfaces along the view at a few points of the screen.

### Known issues

- At 21:9 the weapon and hands can show their edges at the sides. Try `avp2m_vmfov` and tell us which value looks right.
- Zoom scopes may look stretched sideways on wide screens. Aim is not affected.
- Some movement amounts in the game code still apply once per frame (stopping, crouch and ladder damping); that fix is still to come.
