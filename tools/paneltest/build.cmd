@echo off
rem Builds paneltest.exe into build\paneltest (after build.cmd, for the app's resources).
set VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe
for /f "usebackq delims=" %%D in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set VCVARS=%%D\VC\Auxiliary\Build\vcvarsall.bat
call "%VCVARS%" x64 >nul || exit /b 1
cd /d "%~dp0..\.."
if not exist build\paneltest mkdir build\paneltest
cl /nologo /O2 /EHsc /MT /W3 /wd4996 /std:c++17 /DUNICODE /D_UNICODE /Fobuild\paneltest\ tools\paneltest\paneltest.cpp src\panel.cpp src\theme.cpp src\darkwindow.cpp src\ps3eye.cpp src\image.cpp src\settings.cpp src\tasks.cpp build\x64\obj\app.res /Fe:build\paneltest\paneltest.exe /link /MANIFEST:EMBED winusb.lib setupapi.lib avrt.lib advapi32.lib user32.lib gdi32.lib comctl32.lib ole32.lib shell32.lib
