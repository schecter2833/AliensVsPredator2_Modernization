# Retail bugs: which ones we can fix

avp2src's `docs/RETAIL_BUGS.md` lists 118 bugs of the retail games and fixes them in its own rebuilt source. We run
the stock exe and game modules, so a fix here is an in-memory patch: from our renderer, or later in our own engine
build (Phase 4). This sorts them by what a player gets from a fix and what it takes (2026-12-01).

The section names are avp2src's. Their entries give the function, the file, and usually the retail address.

## Done

| Bug | Our fix |
|---|---|
| Above 100 frames a second the world runs fast | `avp2m_worldtick` (M-10) |
| The mouse look turns further at a higher frame rate | `avp2m_mousefix` (being tested) |
| Alt+Tab freezes the picture; window placement and DPI scaling | the renderer's own window and present code |

## 1. Multiplayer safety: a server or another player can harm you

These matter because the user plays on public community servers.

| Bug | Where | Risk | Notes |
|---|---|---|---|
| A server's name in the LAN or Internet list can overrun the browser's stack | CShell `CFolderJoinInfo::BuildGeneralString` (AvP2 0x1001C630), `CFolderJoin::AddServerCtrl`; both games | **High**: a server with a 400-character name made avp2src's client jump to an address taken from the name (code execution on anyone who opens the server list) | In-memory fix: cut the strings to 127 characters before the two `sprintf`s. First check whether the community Master Server Patch already replaces these functions (it patches the browser). |
| A race number from a server's GameSpy reply is used as an index unchecked | CShell `CFolderJoinInfo::BuildGeneralString`, `BuildSetupString` | Medium: a crash reading the server's info page | Same functions as above; clamp the index |
| A chat line from the server can overrun the message list | PH CShell `CMessageMgr::AddMessage` (0x10089F30) | Medium: a changed client's long chat line overruns 130 bytes on every other client | Cut the line to the slot; find AvP2's address |
| The LAN server list searches an unterminated reply | GameSpyClientMgr in CShell | Low | |

### When you host (listen server)

Our renderer is in the host's process, so it can patch Object.lto too. A dedicated server (`server.dll`) would
need its own loader, or Phase 4.

| Bug | Where | Risk |
|---|---|---|
| A remote client can run commands and triggers on the server | Object.lto `CGameServerShell::HandleConsoleCmdMsg` / `HandleConsoleTriggerMsg` (PH test at 0x1005ABEA) | **High** for hosts: any player can open doors or end the level |
| Only the joining client enforces the server's refusal | the engine's `DoLoadWorld` and Object.lto `VerifyClient` | High for hosts: a changed client joins a passworded or full server |
| A client's name need not be terminated | Object.lto `MultiplayerMgr::CreateUniqueClientName` (0x10122210) | Medium: the server reads past the name |
| A GameSpy secure query can overrun the server's buffer | GameSpyMgr in Object.lto | Medium: a query packet overruns the server's stack |

## 2. Things players see

| Bug | Where | Fix |
|---|---|---|
| A vision mode shows an old frame where the sky must be | Predator vision modes set `DrawSky 0`, so stock shows the previous frame through sky openings | **Not in our renderer.** It doesn't read `DrawSky` (the sky pass always runs), so the vision modes show the real sky, with the vision effect over it, and never a stale frame. If the intended look turns out to be a dark sky in those modes, a switch could fill the sky openings with black instead. Check in the game |
| The turret recoil pushes the first-person weapon off by 0.95 on every axis | PH CShell `CameraMgrFX_RecoilUpdate` (0x10069E80) | `+=` → `*=`, one instruction |
| The cloaked weapon's alpha floor writes the red channel | PH CShell `CWeaponModel::UpdateWeaponModel` (0x100B46C2) | Store to alpha, a few bytes |
| A fading fog volume takes its blue for its red | PH Object.lto `VolumetricFog::OnUpdate` (0x1015B9E0) | One operand |
| A tentacle's attack and burrow updates are swapped | PH Object.lto `CTentacle::OnUpdate` (0x10156790) | **Not in our file.** Its jump table already sends state 3 to the burrow-timer update and state 4 to the attack-timer update |
| Losing a carried turret drops the player's last one too | PH Object.lto `CPlayerObj::RemoveTurret` (0x10116AC0) | Loop bound |
| Setting a model's animation time on the server is not sent to clients | the engine's server model interface | Engine (Phase 4) |
| A folder's page change re-selects with the cursor's screen point | CShell menus | Small. Our menu zoom maps the cursor, so check whether it still shows. |

The Primal Hunt gameplay ones are single instructions, so they're cheap patches with clear before/after tests. Done as `avp2m_phfixes` (src/compat/ph_fixes.c): recoil, cloak, fog, turrets.

## 3. Not ours to fix, or not worth it

- **Stock renderer bugs** (`d3d.ren`, about ten entries: lightmap clears, translucent sort, box test, specular
  pass, ...). We replace that renderer; ours has its own code for each.
- **The original launchers** (`AVP2.exe`, `PrimalHunt.exe`). Our launcher replaces them. Its Low/High detail
  buttons were swapped.
- **Leaks and failures on load errors** (model loading, the CD driver, temp files, attribute tables). They only
  happen when something is already broken, or they cost a little memory per session.
- **Developer-only paths** (`OldCloak`, the track editor, `DPRINTF=COM2`, the `nelno` cheat). Players never reach
  them.

## Order we suggest

1. The **server browser overflow**: a malicious server can run code on a player who only opens the list. Check the
   Master Server Patch first.
2. **Host safety** (remote commands/triggers, refusal, names) for listen servers.
3. The **Predator vision sky** check in our renderer.
4. The **Primal Hunt one-instruction gameplay fixes**, behind one cvar.
