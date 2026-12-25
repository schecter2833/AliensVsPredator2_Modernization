@echo off
rem ---------------------------------------------------------------------------------------------
rem  UPSCALE_TEXTURES.bat - AI-upscales the game's textures 4x into mods\textures, on your own PC.
rem
rem  Put this file and avp2m_textures.exe next to lithtech.exe (the folder you play from) and run it.
rem  - AVP2 folder: textures from AVP2's .rez files.
rem  - Primal Hunt folder: AVP2's, then Primal Hunt's (the folders set in AVP2M_Launcher.exe are used).
rem  It downloads the Real-ESRGAN upscaler once (realesrgan-ncnn-vulkan, BSD-3-Clause, ~45 MB, any
rem  graphics card with Vulkan), then works through every texture. Close it any time and run it again:
rem  it carries on where it stopped. Needs several GB of free space.
rem
rem  The upscaled textures are made from the games' art: keep them for your own copy, don't share them.
rem ---------------------------------------------------------------------------------------------
setlocal enabledelayedexpansion
cd /d "%~dp0"

set "MODEL=realesrgan-x4plus"
set "SCALE=4"
set "PAD=8"
set "TOOLS=%~dp0avp2m_upscaler"
set "WORK=%~dp0avp2m_texwork"
set "URL=https://github.com/xinntao/Real-ESRGAN/releases/download/v0.2.5.0/realesrgan-ncnn-vulkan-20220424-windows.zip"

if not exist "%~dp0avp2m_textures.exe" (
    echo avp2m_textures.exe must be in this folder too.
    goto :end
)

rem --- which game folders ---
set "AVP2DIR="
set "PHDIR="
if exist "%~dp0AVP2.REZ" set "AVP2DIR=%~dp0."
if exist "%~dp0avp2m_launcher.ini" (
    for /f "usebackq tokens=1,* delims==" %%a in ("%~dp0avp2m_launcher.ini") do (
        if /i "%%a"=="avp2dir" if not defined AVP2DIR set "AVP2DIR=%%b"
        if /i "%%a"=="phdir" set "PHDIR=%%b"
    )
)
if exist "%~dp0AVP2.REZ" set "PHDIR="
if not defined AVP2DIR (
    echo Could not find the AVP2 folder. Run this from the AVP2 folder, or set the AVP2 folder in
    echo AVP2M_Launcher.exe first ^(Primal Hunt^).
    goto :end
)
echo AVP2 folder: %AVP2DIR%
if defined PHDIR echo Primal Hunt folder: %PHDIR%

rem --- the upscaler, once ---
if not exist "%TOOLS%\realesrgan-ncnn-vulkan.exe" (
    echo.
    echo Downloading the Real-ESRGAN upscaler...
    mkdir "%TOOLS%" 2>nul
    curl -L -o "%TOOLS%\upscaler.zip" "%URL%" || goto :fail
    tar -xf "%TOOLS%\upscaler.zip" -C "%TOOLS%" || goto :fail
    del "%TOOLS%\upscaler.zip"
)

rem --- 1. textures out of the archives ---
echo.
echo Step 1 of 4: extracting the textures...
if defined PHDIR (
    "%~dp0avp2m_textures.exe" extract "%WORK%\src" %PAD% "%AVP2DIR%" "%PHDIR%" || goto :fail
) else (
    "%~dp0avp2m_textures.exe" extract "%WORK%\src" %PAD% "%AVP2DIR%" || goto :fail
)

rem --- 2. upscale, folder by folder (a finished folder is marked and skipped next time) ---
echo.
echo Step 2 of 4: upscaling with %MODEL% (this is the long part)...
call :upfolder "%WORK%\src"
for /d /r "%WORK%\src" %%d in (*) do call :upfolder "%%d"

rem --- 3. cut the wrapped edges off and write mods\textures ---
echo.
echo Step 3 of 4: writing mods\textures ^(human skins get some of the original texture back^)...
"%~dp0avp2m_textures.exe" crop "%WORK%\up" "%~dp0mods\textures" %SCALE% %PAD% "%WORK%\src" || goto :fail

rem --- 4. compress for the GPU (the 32-bit game runs out of memory on uncompressed 4x textures) ---
echo.
echo Step 4 of 4: compressing and making normal maps...
"%~dp0avp2m_textures.exe" pack "%~dp0mods\textures" || goto :fail

echo.
echo Done. The game uses mods\textures automatically ^(console: avp2m_texmods 0 turns it off^).
echo You can delete the avp2m_texwork folder to free space; mods\textures is what the game reads.
goto :end

:upfolder
set "IN=%~1"
set "OUT=!IN:%WORK%\src=%WORK%\up!"
dir /b "%IN%\*.png" >nul 2>nul || exit /b 0
if exist "%OUT%\.done" exit /b 0
mkdir "%OUT%" 2>nul
echo   %IN:*src\=%
"%TOOLS%\realesrgan-ncnn-vulkan.exe" -i "%IN%" -o "%OUT%" -n %MODEL% -s %SCALE% -f png -m "%TOOLS%\models" >nul 2>"%OUT%\upscale_errors.txt"
echo done> "%OUT%\.done"
exit /b 0

:fail
echo.
echo Something went wrong (see above). Run this file again to carry on.

:end
echo.
pause
