# AVP2M Launcher

`AVP2M_Launcher.exe` starts Aliens versus Predator 2 or Primal Hunt with the avp2m Direct3D 11 renderer, in place
of the `PLAY_*.bat` files. Put it in the game folder next to `lithtech.exe` and `avp2m_d3d11.ren`.

- It finds out which game the folder holds: Primal Hunt has `avp2x.rez`. For Primal Hunt you give it your AVP2 folder.
- These settings are passed as `+console variables`, which the engine keeps in `autoexec.cfg`:
  - resolution (`GameScreenWidth`/`Height`)
  - window or borderless
  - VSync and frame cap
  - intro movies
  - weapon view
  - HDR
  - FSR upscaling and sharpening
  - rail gun scope
  - the two features being tested
  - extra command line
- The settings are saved in `avp2m_launcher.ini` next to the launcher. The last command line is written to
  `avp2m_launcher.log`, for bug reports.
- It uses the same `-rez` lists as the .bat launchers (the Primal Hunt order is that of the official launcher's
  `avp2cmds.txt`).

It is plain Win32 C with no resources, built by CMake (target `avp2m_launcher`). Not done yet:
- the multiplayer server browser;
- a list of the levels of both campaigns (roadmap, Phase 5).
