#!/usr/bin/env python3
"""Build the release zip of the D3D11 renderer for players.

    python tools/make_release.py --ren build/avp2m_d3d11.ren [--version 0.4.0] [--out dist]

The zip holds only this project's own files: the renderer, the launcher program, two .bat launchers (AVP2
and Primal Hunt), an install guide, the release notes and the licence. It never contains game files: the script refuses to
pack anything with a game-file extension other than our own renderer, and checks the renderer is ours
(it carries the avp2m version string).
"""
import argparse
import datetime
import os
import re
import subprocess
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Extensions of game files that must never be shipped (see .gitignore and CONTRIBUTING.md).
GAME_EXT = {'.rez', '.lto', '.dll', '.exe', '.dat', '.dtx', '.abc', '.wav', '.bik', '.smk', '.spr', '.pcx', '.ltb'}

AVP2_BAT = r'''@echo off
rem Aliens versus Predator 2 with the avp2m Direct3D 11 renderer.
rem Put this file and avp2m_d3d11.ren in your AVP2 folder (next to lithtech.exe) and run it.
rem Your game files are not changed. To go back to the original renderer, start the game as usual.

rem 1 = skip the intro movies (Sierra, Fox, LithTech, Monolith, AvP intro); 0 = play them
set SKIPMOVIES=1

cd /d "%~dp0"
if not exist lithtech.exe (
  echo lithtech.exe was not found. Put this file in your AVP2 folder, next to lithtech.exe.
  pause
  exit /b 1
)
if not exist avp2m_d3d11.ren (
  echo avp2m_d3d11.ren was not found. Copy it into this folder too.
  pause
  exit /b 1
)
set REZ=-rez AVP2.REZ -rez SOUNDS.REZ -rez ALIEN.REZ -rez MARINE.REZ -rez PREDATOR.REZ -rez MULTI.REZ -rez AVP2L.REZ -rez AVP2DLL.REZ -rez AVP2P.REZ -rez AVP2P1.REZ
if exist AVP2SP.REZ set REZ=%REZ% -rez AVP2SP.REZ
if exist AVP2P5.REZ set REZ=%REZ% -rez AVP2P5.REZ
start "" lithtech.exe %REZ% +DisableMusic 0 +DisableSound 0 +windowed 0 +NoMovies %SKIPMOVIES% +RenderDll avp2m_d3d11.ren
'''

PH_BAT = r'''@echo off
rem Aliens versus Predator 2: Primal Hunt with the avp2m Direct3D 11 renderer.
rem Put this file and avp2m_d3d11.ren in your Primal Hunt folder (next to its lithtech.exe) and run it.
rem Primal Hunt also reads data from your AVP2 install: set AVP2DIR below if yours is elsewhere.
rem Your game files are not changed. To go back to the original renderer, start the game as usual.

set "AVP2DIR=C:\Program Files (x86)\Aliens vs. Predator 2"
rem 1 = skip the intro movies; 0 = play them
set SKIPMOVIES=1

cd /d "%~dp0"
if not exist lithtech.exe (
  echo lithtech.exe was not found. Put this file in your Primal Hunt folder, next to lithtech.exe.
  pause
  exit /b 1
)
if not exist avp2m_d3d11.ren (
  echo avp2m_d3d11.ren was not found. Copy it into this folder too.
  pause
  exit /b 1
)
if not exist "%AVP2DIR%\AVP2.rez" (
  echo Your AVP2 install was not found at "%AVP2DIR%".
  echo Open this file in Notepad and set AVP2DIR to your AVP2 folder.
  pause
  exit /b 1
)
rem the order of the official Primal Hunt launcher (its avp2cmds.txt)
start "" lithtech.exe -rez "%AVP2DIR%\AVP2.rez" -rez "%AVP2DIR%\sounds.rez" -rez "%AVP2DIR%\Alien.rez" -rez "%AVP2DIR%\Marine.rez" -rez "%AVP2DIR%\Predator.rez" -rez "%AVP2DIR%\Multi.rez" -rez multi.rez -rez AVP2dll.rez -rez AVP2l.rez -rez dialogue.rez -rez avp2p.rez -rez avp2p1.rez -rez avp2x.rez +DisableMusic 0 +DisableSound 0 +EnableTripBuf 1 +DisableHardwareCursor 0 +windowed 0 +NoMovies %SKIPMOVIES% +RenderDll avp2m_d3d11.ren
'''

INSTALL = '''AVP2 Modernization - Direct3D 11 renderer {version}
{rule}

A new renderer for Aliens versus Predator 2 and Primal Hunt: widescreen at any resolution
(the 3D view widens, menus and HUD stay in proportion), modern Direct3D 11 drawing, borderless
fullscreen, a frame rate cap and fixes for old bugs. Your game files are not changed, so
multiplayer servers still see a stock game.

You need your own copy of the game, patched to 1.0.9.6. This download contains no game files.

INSTALL - AVP2
  1. Copy avp2m_d3d11.ren and PLAY_AVP2_MODERN.bat into your AVP2 folder
     (the one with lithtech.exe, e.g. C:\\Program Files (x86)\\Aliens vs. Predator 2).
  2. Run PLAY_AVP2_MODERN.bat.

EASIEST: THE LAUNCHER (AVP2 OR PRIMAL HUNT)
  1. Copy avp2m_d3d11.ren and AVP2M_Launcher.exe into your game folder (next to lithtech.exe).
  2. Run AVP2M_Launcher.exe. It finds out which game the folder holds, lets you choose the
     resolution, frame cap, sharpening and the other settings, and starts the game.
     For Primal Hunt, give it your AVP2 folder (Primal Hunt reads data from it).
  The .bat launchers below do the same without a window.

INSTALL - PRIMAL HUNT
  1. Copy avp2m_d3d11.ren and PLAY_PRIMAL_HUNT_MODERN.bat into your Primal Hunt folder.
  2. If AVP2 is not installed in "C:\\Program Files (x86)\\Aliens vs. Predator 2", open
     PLAY_PRIMAL_HUNT_MODERN.bat in Notepad and set AVP2DIR to your AVP2 folder.
  3. Run PLAY_PRIMAL_HUNT_MODERN.bat.

  If Windows asks for permission to write into Program Files, copy the files as an administrator,
  or keep a copy of the game folder somewhere else and install into that.

SETTINGS
  Settings are console variables: open the console in game, or add +name value to the last line
  of the launcher. The engine remembers them in autoexec.cfg. Some useful ones:
    avp2m_maxfps 144     frame rate cap (0 = none)
    avp2m_vsync 1        vertical sync on/off
    avp2m_hudedges 1     HUD at the edges of a wide screen (0 = keep it 4:3 in the middle)
    avp2m_vmfov 0        weapon view: 0 = as now, up to 100 = the 4:3 weapon view spread over the width
    avp2m_hdr 0          HDR lighting with tone mapping (1 ACES, 2 Reinhard)
  The launchers skip the intro movies; set SKIPMOVIES=0 in the launcher to see them.
  The full list: https://github.com/schecter2833/AliensVsPredator2_Modernization/blob/main/src/renderer/d3d11/README.md

GOING BACK
  The engine remembers the renderer in autoexec.cfg (next to lithtech.exe). To use the original
  renderer again, open autoexec.cfg in Notepad, delete the line "RENDERDLL" "avp2m_d3d11.ren",
  and start the game as you normally do.

ONLINE PLAY
  Install the community Master Server Patch from AvP Unknown (https://www.avpunknown.com) to see
  servers. The renderer only changes how the game is drawn.

PROBLEMS
  The renderer writes avp2m_d3d11.log next to lithtech.exe. Please attach it when reporting a problem:
  https://github.com/schecter2833/AliensVsPredator2_Modernization/issues
  Hold the 0 key in game to save a burst of screenshots to avp2m_burst\\ for a report.

LICENCE
  GPL-3.0 (LICENSE.txt). Source code: https://github.com/schecter2833/AliensVsPredator2_Modernization
  Aliens versus Predator 2 is a trademark of its respective owners. This project is not affiliated
  with or endorsed by Monolith Productions, Fox Interactive, Sierra, Disney or Warner Bros.
'''


def crlf(text):
    return text.replace('\r\n', '\n').replace('\n', '\r\n').encode('ascii')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--ren', default=os.path.join(ROOT, 'build', 'avp2m_d3d11.ren'))
    ap.add_argument('--version', help='release version (default: the renderer source RENDERER_VERSION)')
    ap.add_argument('--out', default=os.path.join(ROOT, 'dist'))
    ap.add_argument('--textures', default=os.path.join(ROOT, 'build', 'avp2m_textures.exe'),
                    help='the texture tool (packed with its .bat files when it exists)')
    ap.add_argument('--launcher', default=os.path.join(ROOT, 'build', 'AVP2M_Launcher.exe'),
                    help='our launcher (packed when it exists and carries this version)')
    a = ap.parse_args()

    src = open(os.path.join(ROOT, 'src', 'renderer', 'd3d11', 'avp2m_d3d11.c'), encoding='utf-8', errors='replace').read()
    srcver = re.search(r'#define RENDERER_VERSION "([^"]+)"', src).group(1)
    version = a.version or srcver
    ren = open(a.ren, 'rb').read()
    if b'avp2m_d3d11 ' not in ren or srcver.encode() not in ren:
        sys.exit('%s does not look like this project\'s renderer (version %s not found in it)' % (a.ren, srcver))
    if version != srcver:
        print('note: release version %s, renderer reports %s in its log' % (version, srcver))

    notes_path = os.path.join(ROOT, 'docs', 'RELEASE_NOTES.md')
    notes = open(notes_path, encoding='utf-8').read() if os.path.exists(notes_path) else ''
    try:
        commit = subprocess.check_output(['git', '-C', ROOT, 'rev-parse', '--short', 'HEAD'], text=True).strip()
    except Exception:
        commit = 'unknown'
    title = 'AVP2-Modern-%s' % version
    files = [
        ('avp2m_d3d11.ren', ren),
        ('PLAY_AVP2_MODERN.bat', crlf(AVP2_BAT)),
        ('PLAY_PRIMAL_HUNT_MODERN.bat', crlf(PH_BAT)),
        ('README.txt', crlf(INSTALL.format(version=version, rule='=' * (49 + len(version))))),
        ('RELEASE_NOTES.txt', crlf('Built %s from commit %s\n\n%s' % (datetime.date.today().isoformat(), commit, notes))),
        ('LICENSE.txt', crlf(open(os.path.join(ROOT, 'LICENSE'), encoding='utf-8').read())),
        ('PLAYER_GUIDE.txt', crlf(open(os.path.join(ROOT, 'docs', 'PLAYER_GUIDE.md'), encoding='utf-8').read())),
        ('THIRD_PARTY_LICENSES.txt', crlf('The renderer embeds AMD FidelityFX Super Resolution 1 (FSR 1).\n\n' +
                                          open(os.path.join(ROOT, 'third_party', 'fidelityfx-fsr', 'LICENSE.txt'),
                                               encoding='utf-8').read())),
    ]
    ours = set()   # our own executables, checked by the marker they carry
    if a.launcher and os.path.exists(a.launcher):
        exe = open(a.launcher, 'rb').read()
        if ('avp2m launcher ' + srcver).encode() not in exe:
            sys.exit('%s does not look like this project\'s launcher (marker for %s not found)' % (a.launcher, srcver))
        files.insert(1, ('AVP2M_Launcher.exe', exe))
        ours.add('AVP2M_Launcher.exe')
    else:
        print('note: no launcher at %s, packing without it' % a.launcher)
    if a.textures and os.path.exists(a.textures):
        tx = open(a.textures, 'rb').read()
        if b'avp2m_textures extract' not in tx:
            sys.exit('%s does not look like this project\'s texture tool' % a.textures)
        files.append(('avp2m_textures.exe', tx))
        ours.add('avp2m_textures.exe')
        for bat in ('UPSCALE_TEXTURES.bat', 'PACK_TEXTURES.bat', 'MAKE_HEIGHT_MAPS.bat', 'SHARPEN_STARS.bat', 'UPSCALE_MENUS.bat'):
            files.append((bat, open(os.path.join(ROOT, 'tools', 'textures', bat), 'rb').read()))
        files.append(('THIRD_PARTY_LICENSES_TEXTURES.txt', crlf(
            'avp2m_textures.exe embeds stb_dxt (Rich Geldreich, Fabian Giesen; public domain / MIT, see the stb\n'
            'repository). UPSCALE_TEXTURES.bat downloads Real-ESRGAN\'s realesrgan-ncnn-vulkan (BSD-3-Clause,\n'
            'Xintao Wang et al., https://github.com/xinntao/Real-ESRGAN) on first use; it is not part of this zip.\n')))
    else:
        print('note: no texture tool at %s, packing without it' % a.textures)
    for name, _ in files:   # this project's files only
        ext = os.path.splitext(name)[1].lower()
        if ext in GAME_EXT and name not in ours:
            sys.exit('refusing to pack %s: game-file extension' % name)
    os.makedirs(a.out, exist_ok=True)
    out = os.path.join(a.out, title + '.zip')
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
        for name, data in files:
            z.writestr(title + '/' + name, data)
    with zipfile.ZipFile(out) as z:   # check what went in
        names = z.namelist()
        bad = [n for n in names if os.path.splitext(n)[1].lower() in GAME_EXT and n.split('/')[-1] not in ours]
        if bad:
            os.remove(out)
            sys.exit('game files in the zip: %s' % bad)
    print('%s: %d files, %d bytes' % (out, len(names), os.path.getsize(out)))
    for n in names:
        print('  ' + n)


if __name__ == '__main__':
    main()
