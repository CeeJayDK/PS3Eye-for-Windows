@echo off
rem Makes the frame server package in build\frameserver: the .inf with today's date and the version in src\version.h (every new
rem DLL needs a higher one), build\x64\ps3eye-mfsource.dll and an unsigned catalog of both, made with the Windows SDK's makecat.
rem build-setup.cmd runs this. install-driver.ps1 -FrameServer signs it on the user's PC.
setlocal
cd /d "%~dp0"
set OUT=..\..\build\frameserver
if not exist %OUT% mkdir %OUT%
copy /y ..\..\build\x64\ps3eye-mfsource.dll %OUT% >nul || (echo build\x64\ps3eye-mfsource.dll missing: run build.cmd next & exit /b 1)
copy /y ps3eye-frameserver.cdf %OUT% >nul || exit /b 1
powershell -NoProfile -ExecutionPolicy Bypass -Command "$ErrorActionPreference = 'Stop'; if ((Get-Content ..\..\src\version.h -Raw) -notmatch 'STR .(\d+\.\d+\.\d+).') { throw 'no version' }; $v = (Get-Date).ToString('MM\/dd\/yyyy') + ',' + $Matches[1] + '.0'; $t = [IO.File]::ReadAllText((Resolve-Path 'ps3eye-frameserver.inf')); $n = $t -replace '(?m)^(DriverVer\s*=\s*)\S+[^\r\n]*', ('${1}' + $v); if ($n -eq $t) { throw 'no DriverVer' }; [IO.File]::WriteAllText((Join-Path (Resolve-Path '%OUT%') 'ps3eye-frameserver.inf'), $n)" || exit /b 1
cd /d %OUT%
set "MAKECAT="
for /f "delims=" %%D in ('dir /b /ad /o-n "%ProgramFiles(x86)%\Windows Kits\10\bin\10.*" 2^>nul') do (
  if not defined MAKECAT if exist "%ProgramFiles(x86)%\Windows Kits\10\bin\%%D\x64\makecat.exe" set "MAKECAT=%ProgramFiles(x86)%\Windows Kits\10\bin\%%D\x64\makecat.exe"
)
if not defined MAKECAT (echo makecat.exe not found in the Windows SDK & exit /b 1)
if exist ps3eye-frameserver.cat del ps3eye-frameserver.cat
"%MAKECAT%" ps3eye-frameserver.cdf || exit /b 1
if not exist ps3eye-frameserver.cat (echo Catalog was not created & exit /b 1)
echo Built build\frameserver
