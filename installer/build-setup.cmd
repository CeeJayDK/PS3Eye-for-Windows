@echo off
rem Builds build\PS3EyeCamera-Setup-VERSION.exe with NSIS 3 (set NSIS to its makensis.exe
rem if it is not in the usual place). Run "build.cmd next" first.
setlocal
if "%NSIS%"=="" set NSIS=%ProgramFiles(x86)%\NSIS\makensis.exe
if not exist "%NSIS%" set NSIS=C:\util\nsis-3.13\makensis.exe
cd /d "%~dp0"
call ..\driver\frameserver\build-catalog.cmd || exit /b 1
"%NSIS%" /V2 ps3eye-camera.nsi
