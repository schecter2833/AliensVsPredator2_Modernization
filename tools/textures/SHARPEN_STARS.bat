@echo off
rem SHARPEN_STARS.bat - redraws the stars of the upscaled starfields in mods\textures (the menus' space
rem backdrops and the levels' night skies) as sharp points, for textures packed before this existed.
rem PACK_TEXTURES.bat does it too for anything it packs. Put it next to avp2m_textures.exe and lithtech.exe.
cd /d "%~dp0"
"%~dp0avp2m_textures.exe" stars "%~dp0mods\textures"
echo.
pause
