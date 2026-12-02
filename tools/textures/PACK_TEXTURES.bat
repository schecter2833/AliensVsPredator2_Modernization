@echo off
rem PACK_TEXTURES.bat - compresses mods\textures for the GPU and makes the normal maps (run after
rem upscaling; UPSCALE_TEXTURES.bat does this itself). Put it next to avp2m_textures.exe and lithtech.exe.
rem Delete the .dds files in mods\textures to pack again (for example after a new avp2m_textures.exe).
cd /d "%~dp0"
"%~dp0avp2m_textures.exe" pack "%~dp0mods\textures"
echo.
pause
