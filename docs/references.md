# Other AVP2 / LithTech projects

Checked 2026-11-30. "Reference only" means no licence file: behaviour and data layouts may be studied, code
must not be copied. This repository is GPL-3.0.

| Project | What it is | Use here |
|---|---|---|
| [lemiur/AVP2-Reconstructed](https://github.com/lemiur/AVP2-Reconstructed) | Byte-matching decompilation of AVP2 1.0.9.6 `lithtech.exe` (~90 % matched), with AVP2's `d3d.ren` reconstructed in `src/d3dren`. GPL-2.0-or-later | The authority for AVP2 engine structures (`include/de_world.h`, `include/d3dren/scenedesc.h`, `de_mainworld.h`) and stock renderer behaviour. GPL-2.0-or-later code may be reused under GPL-3.0 with attribution |
| [nolffan/avp2src](https://github.com/nolffan/avp2src) | Primal Hunt engine and `d3d.ren` rebuilt from source, plus a D3D9 port of the renderer (`src/modern/render`) | Readable reference for renderer behaviour (lighting, fog, alpha test, sprites); PH can differ from AVP2, so check against AVP2-Reconstructed. Reference only |
| [thecanonmaster/d3d11_avp2](https://github.com/thecanonmaster/d3d11_avp2) | A mostly working D3D11 `d3d.ren` for AVP2 (port of the NOLF2 D3D9 renderer; bloom, tone map, detail textures, environment maps, sky pan, model shadows) | Second opinion on engine bindings and world drawing (draws the PhysicsBSP and terrain, as the leaf lists do). Reference only |
| [thecanonmaster/d3d7fix_avp2](https://github.com/thecanonmaster/d3d7fix_avp2) | DDraw wrapper `ltmsg.dll` with fixes and post-processing for the stock renderer | Fix list worth reading for non-renderer issues |
| [alex-nax/relith](https://github.com/alex-nax/relith) | New LithTech 2.x engine (NOLF playable, AVP2 in development), PC VR / Quest | Different approach (replaces the engine) |
| [jsj2008/lithtech](https://github.com/jsj2008/lithtech) | GPL release of LithTech Jupiter EX (later engine) with its D3D renderer | Ancestor code for algorithms and names |
| [nolffan/nolfsrc](https://github.com/nolffan/nolfsrc) | NOLF (same engine generation as AVP2) rebuilt from source | Engine relative |
| [burmaraider/DAT-Reader](https://github.com/burmaraider/DAT-Reader), [sionzee/avp2-map-parser](https://github.com/sionzee/avp2-map-parser) | Level (DAT) viewers / parsers | Offline level inspection |
| [Bassquake/Aliens-Versus-Predator-2-and-Primal-Hunt-VR](https://github.com/Bassquake/Aliens-Versus-Predator-2-and-Primal-Hunt-VR) | PC VR mod for the stock game | Compatibility only |
| [SuiMachine/AVP2-Custom-Launcher](https://github.com/SuiMachine/AVP2-Custom-Launcher), [burmaraider/avp2_launcher](https://github.com/burmaraider/avp2_launcher), [burmaraider/avp2server](https://github.com/burmaraider/avp2server), [AlexandreSoteras/Alien-vs-Predator-2-bots](https://github.com/AlexandreSoteras/Alien-vs-Predator-2-bots) | Launchers, server, multiplayer bots | Launcher / multiplayer work later |
