@echo off
rem Rebuilds the unsigned catalog ps3eye-winusb.cat from ps3eye-winusb.cdf with the Windows SDK's makecat.
rem Run after every change to ps3eye-winusb.inf. install-driver.ps1 signs the catalog on the user's PC.
setlocal
cd /d "%~dp0"
set "MAKECAT="
for /f "delims=" %%D in ('dir /b /ad /o-n "%ProgramFiles(x86)%\Windows Kits\10\bin\10.*" 2^>nul') do (
  if not defined MAKECAT if exist "%ProgramFiles(x86)%\Windows Kits\10\bin\%%D\x64\makecat.exe" set "MAKECAT=%ProgramFiles(x86)%\Windows Kits\10\bin\%%D\x64\makecat.exe"
)
if not defined MAKECAT (echo makecat.exe not found in the Windows SDK & exit /b 1)
echo Using %MAKECAT%
if exist ps3eye-winusb.cat del ps3eye-winusb.cat
"%MAKECAT%" -v ps3eye-winusb.cdf || exit /b 1
if not exist ps3eye-winusb.cat (echo Catalog was not created & exit /b 1)
echo Built ps3eye-winusb.cat
