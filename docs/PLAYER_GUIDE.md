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
- **HDR display output:** for an HDR monitor. Turn on HDR in Windows' display settings first. The picture sits at your Windows SDR brightness, and lights, flares and muzzle flashes go brighter, up to the display's peak. With tone mapping Off, it plays with ACES.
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

## Upscaled textures, normal maps, smoothing and sharper menus

1. Put `avp2m_textures.exe` and `UPSCALE_TEXTURES.bat` in the folder you play from (next to lithtech.exe).
2. Run `UPSCALE_TEXTURES.bat`. The first time, it downloads the Real-ESRGAN upscaler (about 45 MB).
   - It then works through every texture: about 5,000 for AVP2, a few hundred more with Primal Hunt.
   - Upscaling is fastest on a recent graphics card.
   - You can close it and run it again; it carries on where it stopped.
3. Play. The game picks up `mods\textures` by itself.

When it's done you can delete the `avp2m_texwork` folder. Keep `mods\textures`. If a new version of
`avp2m_textures.exe` improves the packing, delete the `.dds` files in `mods\textures` and run
`PACK_TEXTURES.bat`. That only takes minutes, because nothing is upscaled again.

| Console / key | What it does |
|---|---|
| `avp2m_texmods 0/1` | replacement textures off / on |
| `avp2m_normals` | normal map strength in percent (100) |
| `avp2m_gloss` | sheen on aliens and predators, and the small glint on humans' bare metal, in percent (100) |
| `avp2m_sp60` | 1 keeps AVP2 single player at its original 60 frames a second (0: follows `avp2m_maxfps`) |
| `avp2m_softlight` | characters' light wrapped and rolled off instead of clipped (off by default; 1 turns it on) |
| `avp2m_prof` | 1 writes frame timing (CPU and GPU) to the log every 5 seconds |
| `avp2m_humangrade` | humans' low-key film grade in percent (off by default; try 100) |
| `avp2m_hdrout` | 1: HDR display output (needs Windows HDR on and `avp2m_hdr`) |
| `avp2m_bloom` | Glow around flares, muzzle flashes and lamps, percent (100 with HDR output, otherwise 0; needs `avp2m_hdr`) |
| `avp2m_bloomthr` | How bright light must be to glow, x100 (90); lower makes more of the scene glow |
| `avp2m_glowmuzzle` | Muzzle flash brightness with the HDR scene, percent (180); makes them glow and, on an HDR display, flash near peak |
| `avp2m_glowlights` | Lamp flares and light beams, including the characters' flashlights, percent (140) |
| `avp2m_sprsat` | Colour of sprites and particles (flares, flashes, sparks, smoke), percent (140; 100 = as the game drew them) |
| `avp2m_paperwhite` | HDR output: brightness of the picture and HUD in nits (0 = follow Windows' SDR content brightness slider; set a number to override) |
| `avp2m_peaknits` | HDR output: how bright the scene's highlights may get, in nits (1000) |
| `avp2m_smooth` | model smoothing strength in percent (100; being tested) |
| `avp2m_smoothdetail` | how finely smoothed models are subdivided (160) |
| `avp2m_displace` | displacement strength in percent (100, up to 400; being tested) |
| `avp2m_menuss 0/1` | menus at the screen's resolution off / on |
| `avp2m_surfmods 0/1` | upscaled menu art off / on |
| `avp2m_surfdump 1` | collect menu art for `UPSCALE_MENUS.bat` |
| [ | normal maps off and on (`avp2m_normalskey`, 219) |
| ] | model smoothing off and on (`avp2m_smoothkey`, virtual-key code 221) |
| \\ | displacement off and on (`avp2m_displacekey`, 220) |

**Height maps for displacement:** `PACK_TEXTURES.bat` makes them for character skins. If your textures
were packed before 0.5.0, run `MAKE_HEIGHT_MAPS.bat` once.

**Sharp stars:** `PACK_TEXTURES.bat` redraws the stars of the upscaled starfields (menu backdrops, night
skies) as sharp points. If your textures were packed before that, run `SHARPEN_STARS.bat` once.

**Menu fonts and text:** start the game once with `+avp2m_surfdump 1` in the launcher's Extra command
line and open the menus you use. Each new picture is saved in `mods\surfaces\_dump`. Then run
`UPSCALE_MENUS.bat` (next to lithtech.exe); it skips what it has done already, so run it again after
collecting more. Remove `+avp2m_surfdump 1` afterwards.

The textures are made from your own copy of the game. Keep them for yourself.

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

| `avp2m_vmanchor` | Wide screens: how far the first-person weapon moves out towards the screen's right edge (percent, 25; 100 against the edge, 0 as at 4:3) |
| `avp2m_vmcull` | Wide screens: leave out the parts of the first-person model beyond the left edge of the 4:3 picture, which were never meant to be seen (the pistol view's off hand) (1; 0 shows them) |
| `avp2m_smoothhuman`, `avp2m_smoothpred` | How much of the model smoothing humans and predators get, percent (30 each; 100 = as much as the aliens). The full curve made them look puffy |
| `avp2m_devkey` | Opens the view tuning panel (virtual-key code, 46: Delete; 0 off): frees the mouse, with sliders for the level FOV and the view models' FOV, size and position. Values are saved to `avp2m_view.cfg` in the game folder when it closes and used from then on; delete the file to go back to `avp2m_fov`, `avp2m_vmfov`, `avp2m_vmsize`, `avp2m_vmstretch`, `avp2m_vmdepth`, `avp2m_vmx`/`vmy`/`vmz` |
| `avp2m_burstkey` | Hold to save a burst of screenshots to `avp2m_burst\` for a report (virtual-key code, 48: the 0 key; 122 F11, 96 numpad 0) |