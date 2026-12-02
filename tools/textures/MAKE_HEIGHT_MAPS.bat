@echo off
rem MAKE_HEIGHT_MAPS.bat - height maps for the character skins in mods\textures (displacement), for skins
rem packed before height maps existed. PACK_TEXTURES.bat makes them too for anything it packs.
rem Put it next to avp2m_textures.exe and lithtech.exe. Delete the _h.dds files to make them again.
cd /d "%~dp0"
"%~dp0avp2m_textures.exe" heights "%~dp0mods\textures"
echo.
pause
