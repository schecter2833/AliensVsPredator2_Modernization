@echo off
rem ---------------------------------------------------------------------------------------------
rem  UPSCALE_MENUS.bat - AI-upscales the menus' 2D art (backgrounds, fonts, buttons) 4x, on your PC.
rem
rem  The game hands menu art to the renderer as bare pictures with no file names, so it is collected
rem  while you play: start the game once with the console variable avp2m_surfdump 1 (the launcher's
rem  "collect menu art" option, or +avp2m_surfdump 1 on the command line) and visit the menus you want.
rem  Each picture lands in mods\surfaces\_dump. Then run this file next to lithtech.exe: it upscales
rem  every new picture into mods\surfaces, which the renderer uses from then on (avp2m_surfmods 0 turns
rem  it off). Run it again after collecting more; finished pictures are skipped.
rem
rem  Uses the Real-ESRGAN upscaler (realesrgan-ncnn-vulkan, BSD-3-Clause) that UPSCALE_TEXTURES.bat
rem  downloads, or downloads it itself. The upscaled art is made from the games' art: don't share it.
rem ---------------------------------------------------------------------------------------------
setlocal enabledelayedexpansion
cd /d "%~dp0"
set "MODEL=realesrgan-x4plus-anime"
set "TOOLS=%~dp0avp2m_upscaler"
set "IN=%~dp0mods\surfaces\_dump"
set "OUT=%~dp0mods\surfaces"
set "URL=https://github.com/xinntao/Real-ESRGAN/releases/download/v0.2.5.0/realesrgan-ncnn-vulkan-20220424-windows.zip"

if not exist "%IN%\*.png" (
    echo No menu art collected yet: start the game with avp2m_surfdump 1 and visit the menus first.
    goto :end
)
if not exist "%TOOLS%\realesrgan-ncnn-vulkan.exe" (
    echo Downloading the Real-ESRGAN upscaler...
    mkdir "%TOOLS%" 2>nul
    curl -L -o "%TOOLS%\upscaler.zip" "%URL%" || goto :fail
    tar -xf "%TOOLS%\upscaler.zip" -C "%TOOLS%" || goto :fail
    del "%TOOLS%\upscaler.zip"
)
set /a N=0
for %%f in ("%IN%\*.png") do (
    if not exist "%OUT%\%%~nxf" (
        set /a N+=1
        echo   %%~nxf
        "%TOOLS%\realesrgan-ncnn-vulkan.exe" -i "%%f" -o "%OUT%\%%~nxf" -n %MODEL% -s 4 -f png -m "%TOOLS%\models" >nul 2>nul
    )
)
echo.
echo Done: !N! pictures upscaled into mods\surfaces.
goto :end

:fail
echo.
echo Something went wrong (see above). Run this file again to carry on.

:end
if not "%~1"=="nopause" pause
