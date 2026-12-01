# AVP2 Modern: player guide

A new Direct3D 11 renderer for **Aliens versus Predator 2** (1.0.9.6) and **Primal Hunt**. It gives the old
games any resolution (ultrawide included), a correct widescreen view, smooth high frame rates and fixes for
long-standing bugs. Your game files are not changed: the renderer is one file next to them, and taking it away
gives you the original game back.

## Install

1. Have AVP2 updated to 1.0.9.6. The Steam and GOG versions already are.
2. Copy `avp2m_d3d11.ren` and `AVP2M_Launcher.exe` into the game folder, next to `lithtech.exe`.
   - For Primal Hunt, that's the Primal Hunt folder. The launcher also asks for your AVP2 folder, because Primal
     Hunt reads its data from there.
3. Run `AVP2M_Launcher.exe`. Choose your settings and press **Play**.

The `PLAY_AVP2_MODERN.bat` and `PLAY_PRIMAL_HUNT_MODERN.bat` files in the release do the same without a window.

**To go back to the original:** start the game the usual way (Steam, or the game's own launcher). Nothing else is
needed; you can also delete the two files.

## Settings in the launcher

### Picture

- **Resolution:** your screen's own resolution is best, ultrawide included. "As set in the game" keeps whatever
  you chose in the game's menus.
- **Window instead of borderless full screen:** borderless is the default and switches cleanly with Alt+Tab.
- **VSync** and **Frame rate cap:** the game is fixed to run correctly at any frame rate, so these are about
  smoothness and power. For example, VSync on, or a cap a little below your screen's refresh rate.
- **HDR tone mapping:** Off keeps the original look. ACES and Reinhard are optional looks.
- **Sharpening (0-100):** AMD FSR 1 sharpening. 30-60 is a good range; 0 is off.
- **AMD FSR 1 upscaling:** if your graphics card is slow, set the game's resolution lower than the screen's. FSR
  then upscales it with more detail than a plain stretch.

### Widescreen

- The view gets wider on wide screens (the same height, more to the sides), as modern games do. The menus and HUD
  keep their shape.
- **Weapon view:** on very wide screens your weapon can look small or stretched. 0 uses the wide view, and
  100 shows the weapon as on a 4:3 screen. Try 50.
- **Rail gun scope stays 4:3:** shows the scope round, with black bars at the sides, instead of stretched.

### Being tested

These are new and off by default. Try them and report what you see.

- **Movement as at 60 fps at any frame rate:** crouch sliding, ladders, starting to move, debris bounce and fire
  sparks behave the same at 240 fps as at 60.
- **Mouse look by how far the mouse moves:** in the original, the same mouse movement turns further at higher
  frame rates. This makes it the same at any frame rate. If the speed feels off, change the game's mouse
  sensitivity, or `avp2m_mousegain` in the extra command line (200 by default).
- **Safer hosting:** when you host a game, other players can no longer run console commands on your server
  (open doors, end the level). Players your server refused (wrong password, full) are kicked if they come in
  anyway.
- **Safer server list:** over-long server names and texts are cut short, so a malicious server can't crash or
  take over your game when you open the list.
- **Primal Hunt game bug fixes:** the recoil effect no longer shoves your weapon about a unit off, a cloaked
  weapon stays faintly visible, fading coloured fog keeps its colour, and losing one carried turret no longer
  loses both.
- **Draw only what the level's visibility reaches:** draws less of the level, as the original renderer did. If a
  wall or floor goes missing, turn it off and tell us where.

### Extra command line

Anything here is added to the game's command line, for example `+avp2m_mousegain 250`. Every option is listed in
[the renderer's settings table](../src/renderer/d3d11/README.md).

## AVP2 campaigns inside Primal Hunt (experimental)

With Primal Hunt, the launcher can start one game with all six campaigns: Primal Hunt's Corporate,
Predator and Predalien, and beside them AVP2's Marine, Predator and Alien, each with its own menu
model and chapter list. Tick **AVP2 campaigns in the Primal Hunt menu (one game)** under "Being tested".

When you click Play, the launcher builds an `avp2m_merge` folder next to itself from your own two
installs (the AVP2 and Primal Hunt folders set in the launcher): `Attributes\Missions.txt`, Primal Hunt's
mission list followed by AVP2's, and `Attributes\FX.txt`, Primal Hunt's effects with AVP2's drone
as the AVP2 Alien menu model. Nothing from either game ships with this project. Untick the setting
to play Primal Hunt on its own.
Multiplayer is not affected by the merged menu, but has not been retested with it on.

## Multiplayer

The renderer changes only what you see and how the game counts time, so you can play on servers with players
who use the original game. The safety options protect you; they don't change the game's rules.

## Troubleshooting

- **The game doesn't start, or starts with the old look:** check that `avp2m_d3d11.ren` is in the same folder as
  `lithtech.exe`. `avp2m_launcher.log` shows the command the launcher used.
- **Something looks wrong:** the renderer writes `avp2m_d3d11.log` in the game folder. Attach it to your report,
  with a screenshot and the level name.
- **A setting doesn't change back:** the game keeps `+settings` in `autoexec.cfg`. Set the option again in the
  launcher, or delete the line from `autoexec.cfg`.
- **Problems with a new option:** untick it in the launcher. Everything new is off by default for this reason.

## Reporting a problem

Open an issue on the project's GitHub page. Include:
- the game (AVP2 or Primal Hunt) and the level;
- what you expected and what you saw;
- `avp2m_d3d11.log`;
- a screenshot if you can.
