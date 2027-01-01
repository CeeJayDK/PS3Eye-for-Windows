@echo off
rem "build.cmd next" raises the build number (src\version.h) and builds both 64-bit and 32-bit: use it for every new build.
rem Builds build\x64 (and build\x86 with "build.cmd x86"): ps3eye-camera.ax, "PS3 Eye Camera.exe" (settings app) and test tools.
rem "build.cmd test" runs every test that needs no camera (tools\test.ps1).
rem "build.cmd x64 mic" builds only the microphone effect, ps3eye-mic.dll.
rem Needs Visual Studio (or its Build Tools) with C++ and the Windows SDK, and third_party\ (see README.md).
setlocal
if "%1"=="test" powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\test.ps1" & exit /b
if not "%1"=="next" goto one
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\next-build.ps1" || exit /b 1
call "%~f0" x64 || exit /b 1
call "%~f0" x86
exit /b
:one
set ARCH=%1
if "%ARCH%"=="" set ARCH=x64
set VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe
for /f "usebackq delims=" %%D in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set VCVARS=%%D\VC\Auxiliary\Build\vcvarsall.bat
call "%VCVARS%" %ARCH% >nul || exit /b 1
cd /d "%~dp0"
set BC=third_party\Windows-classic-samples\Samples\Win7Samples\multimedia\directshow\baseclasses
set OUT=build\%ARCH%
if not exist %OUT%\obj mkdir %OUT%\obj
set CF=/nologo /MP3 /O2 /EHsc /MT /W3 /std:c++17 /DUNICODE /D_UNICODE /DNDEBUG /guard:cf /I%BC% /Fo%OUT%\obj\

if not exist %OUT%\obj\baseclasses.lib (
  cl %CF% /c /wd4996 %BC%\*.cpp || exit /b 1
  lib /nologo /out:%OUT%\obj\baseclasses.lib %OUT%\obj\*.obj || exit /b 1
  del %OUT%\obj\*.obj
)
set RN=third_party\rnnoise-0.2
if not exist %OUT%\obj\rnnoise.lib (
  if not exist %OUT%\obj\rnnoise mkdir %OUT%\obj\rnnoise
  rem The plain SSE2 version, for any PC: 1.5 %% of a core, 1.0 %% with AVX2, no audible difference.
  rem d2SSAOptimizer-: the 32-bit compiler of Visual Studio 18 crashes on nnet_default.c without it.
  cl /nologo /c /O2 /d2SSAOptimizer- /MT /MP4 /w /D__SSE2__ /D_USE_MATH_DEFINES /Fo%OUT%\obj\rnnoise\ /I%RN%\include /I%RN%\src %RN%\src\denoise.c %RN%\src\rnn.c %RN%\src\pitch.c %RN%\src\kiss_fft.c %RN%\src\celt_lpc.c %RN%\src\nnet.c %RN%\src\nnet_default.c %RN%\src\parse_lpcnet_weights.c %RN%\src\rnnoise_data.c %RN%\src\rnnoise_tables.c || exit /b 1
  lib /nologo /out:%OUT%\obj\rnnoise.lib %OUT%\obj\rnnoise\*.obj || exit /b 1
)
rem /GL, whole-program optimisation: I420 pictures take 0.4 ms less. Clang is another 6 % faster, but needs an extra toolchain.
set CF=%CF% /GL
if "%2"=="mic" goto mic
set CORE=src\ps3eye.cpp src\image.cpp src\settings.cpp src\tasks.cpp
set LIBS=winusb.lib setupapi.lib avrt.lib advapi32.lib
cl %CF% src\eyetest.cpp %CORE% /Fe%OUT%\eyetest.exe /link %LIBS% psapi.lib winmm.lib || exit /b 1
cl %CF% src\enumtest.cpp /Fe%OUT%\enumtest.exe || exit /b 1
cl %CF% src\graphtest.cpp src\settings.cpp /Fe%OUT%\graphtest.exe /link %OUT%\obj\baseclasses.lib strmiids.lib winmm.lib ole32.lib oleaut32.lib user32.lib advapi32.lib psapi.lib || exit /b 1
rem A loaded filter (any app that opened the camera list) locks the file; a rename still works.
del %OUT%\ps3eye-camera.ax.old* >nul 2>&1
if exist %OUT%\ps3eye-camera.ax move /y %OUT%\ps3eye-camera.ax %OUT%\ps3eye-camera.ax.old%RANDOM% >nul
rc /nologo /fo %OUT%\obj\ui.res src\ui.rc || exit /b 1
cl %CF% /LD src\filter.cpp src\ui.cpp src\panel.cpp src\theme.cpp %CORE% %OUT%\obj\ui.res /Fe%OUT%\ps3eye-camera.ax /link /DEF:src\filter.def /MANIFEST:EMBED %OUT%\obj\baseclasses.lib strmiids.lib winmm.lib %LIBS% ole32.lib oleaut32.lib user32.lib gdi32.lib comctl32.lib shell32.lib || exit /b 1
rc /nologo /fo %OUT%\obj\app.res src\app.rc || exit /b 1
cl %CF% src\app.cpp src\panel.cpp src\theme.cpp src\darkwindow.cpp %CORE% %OUT%\obj\app.res %OUT%\obj\rnnoise.lib /Fe"%OUT%\PS3 Eye Camera.exe" /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED %LIBS% ole32.lib user32.lib gdi32.lib comctl32.lib shell32.lib d2d1.lib d3d11.lib dwrite.lib dwmapi.lib || exit /b 1
rem Media Foundation source for Windows' Frame Server (custom media source), and its direct test.
cl %CF% /LD src\mfsource.cpp %CORE% /Fe%OUT%\ps3eye-mfsource.dll /link /DEF:src\mfsource.def %LIBS% mfplat.lib mfuuid.lib ole32.lib user32.lib gdi32.lib shell32.lib || exit /b 1
cl %CF% src\mftest.cpp /Fe%OUT%\mftest.exe /link mfplat.lib mfreadwrite.lib mfuuid.lib mf.lib ole32.lib advapi32.lib || exit /b 1
:mic
rem The microphone effect (64-bit Windows runs 64-bit effects only), and its test. ATL is not needed, though a library asks for it.
if not "%ARCH%"=="x64" goto done
rc /nologo /fo %OUT%\obj\micapo.res src\micapo.rc || exit /b 1
del %OUT%\ps3eye-mic.dll.old* >nul 2>&1
if exist %OUT%\ps3eye-mic.dll move /y %OUT%\ps3eye-mic.dll %OUT%\ps3eye-mic.dll.old%RANDOM% >nul
set APOLIBS=/NODEFAULTLIB:atls.lib audiobaseprocessingobject.lib audiomediatypecrt.lib avrt.lib ole32.lib uuid.lib advapi32.lib winusb.lib setupapi.lib
cl %CF% /LD src\micapo.cpp src\settings.cpp %OUT%\obj\micapo.res %OUT%\obj\rnnoise.lib /Fe%OUT%\ps3eye-mic.dll /link /DEF:src\micapo.def %APOLIBS% || exit /b 1
cl %CF% src\micapotest.cpp src\settings.cpp /Fe%OUT%\micapotest.exe /link %APOLIBS% ksuser.lib || exit /b 1
:done
echo Built %OUT%
