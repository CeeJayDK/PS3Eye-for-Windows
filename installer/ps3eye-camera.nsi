; Setup for PS3 Eye Camera: everything the camera needs on a fresh Windows 10/11, no CL-Eye.
; Build: installer\build-setup.cmd (after build.cmd next).
; Installs the camera driver (inbox WinUSB, skipped if a WinUSB driver such as CL-Eye's is already
; bound), registers the 64- and 32-bit DirectShow filters, names the microphone and sets up its
; clean-up (64-bit Windows), and adds the settings app to the Start menu. The uninstaller undoes each of these.
Unicode true
SetCompressor /SOLID lzma
RequestExecutionLevel admin
ManifestDPIAware true

!searchparse /file "..\src\version.h" '#define APP_VERSION_STR "' VERSION '"'
!define NAME "PS3 Eye Camera"
!define APP "PS3 Eye Camera.exe"
!define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\PS3EyeCamera"

Name "${NAME}"
OutFile "..\build\PS3EyeCamera-Setup-${VERSION}.exe"
InstallDir "$PROGRAMFILES64\${NAME}"
BrandingText "CeeJay.dk - ceejay.dk"
VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "${NAME}"
VIAddVersionKey "CompanyName" "CeeJay.dk"
VIAddVersionKey "LegalCopyright" "CeeJay.dk - https://ceejay.dk"
VIAddVersionKey "FileDescription" "${NAME} setup"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "ProductVersion" "${VERSION}"

!include "MUI2.nsh"
!include "x64.nsh"
!include "WinVer.nsh"
!include "Sections.nsh"
!define MUI_ICON "..\res\ps3eye.ico"
!define MUI_UNICON "..\res\ps3eye.ico"
!define MUI_ABORTWARNING
!define MUI_WELCOMEPAGE_TEXT "This installs the PS3 Eye camera for Windows: its driver, the camera for 64- and 32-bit apps (Discord, OBS, browsers, Zoom, ...), the microphone and the ${NAME} settings app.$\r$\n$\r$\nCL-Eye is not needed. If it is installed, its driver is kept.$\r$\n$\r$\nPlug the camera in before you continue, if you can."
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_TEXT "Open ${NAME} settings"
!define MUI_FINISHPAGE_RUN_FUNCTION RunApp
!define MUI_FINISHPAGE_LINK "New versions: github.com/CeeJayDK/PS3Eye-for-Windows"
!define MUI_FINISHPAGE_LINK_LOCATION "https://github.com/CeeJayDK/PS3Eye-for-Windows/releases"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!define MUI_COMPONENTSPAGE_SMALLDESC
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

; An app that has the camera list open keeps the filter loaded: renaming a loaded file still works. Always to a new name, as another
; app may still have the copy before it. The renamed ones go when nothing has them any more, at the latest when the PC restarts.
!macro SetAside FILE
  Delete "$INSTDIR\${FILE}.old"  ; from 1.1
  ${If} ${FileExists} "$INSTDIR\${FILE}"
    GetTempFileName $R0 "$INSTDIR"
    Delete $R0
    Rename "$INSTDIR\${FILE}" $R0
    Delete /REBOOTOK $R0
    ${If} ${FileExists} "$INSTDIR\${FILE}"
      SetErrorLevel 2
      MessageBox MB_ICONEXCLAMATION "${FILE} is in use and could not be replaced. Restart the PC and run setup again." /SD IDOK
    ${EndIf}
  ${EndIf}
!macroend

Section "Camera, microphone and settings app" SecMain
  SectionIn RO
SectionEnd
Section "Windows Camera app and other modern apps" SecModern
SectionEnd
LangString DESC_Main ${LANG_ENGLISH} "The camera for Discord, OBS, Zoom, browsers and older programs, the microphone, and the app with all settings."
LangString DESC_Modern ${LANG_ENGLISH} "Also shows the camera to programs that use only Media Foundation, such as Windows' own Camera app. Not if CL-Eye's driver is installed, as that is kept."
!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecMain} $(DESC_Main)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecModern} $(DESC_Modern)
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Function .onInit
  SetShellVarContext all  ; Start menu for every user, as the camera is
  ${If} ${RunningX64}
    SetRegView 64  ; Apps & features entry in the 64-bit registry, like the 64-bit filter
    ReadRegStr $0 HKLM "SOFTWARE\Classes\CLSID\{6E2A4C63-7F3B-4E0B-9B52-3D0C2E5A9E01}\InprocServer32" ""  ; chosen before
    ${If} $0 == ""
    ${AndIf} ${AtLeastBuild} 22000  ; Windows 11: not tested there yet, so only for who asks for it
      !insertmacro UnselectSection ${SecModern}
    ${EndIf}
  ${Else}
    StrCpy $INSTDIR "$PROGRAMFILES\${NAME}"
    !insertmacro UnselectSection ${SecModern}  ; that driver is 64-bit only
    !insertmacro SetSectionFlag ${SecModern} ${SF_RO}
  ${EndIf}
  ReadRegStr $0 HKLM "${UNINST_KEY}" "InstallLocation"  ; an update goes where the last install went
  StrCmp $0 "" +2
    StrCpy $INSTDIR $0
FunctionEnd

Function un.onInit
  SetShellVarContext all
  ${If} ${RunningX64}
    SetRegView 64
  ${EndIf}
FunctionEnd

Function RunApp  ; as the signed-in user, not elevated
  Exec '"$WINDIR\explorer.exe" "$INSTDIR\${APP}"'
FunctionEnd

!macro CloseApp  ; asked first: a program that is forced to end leaves the camera's red light on
  nsExec::Exec 'taskkill /im "${APP}"'
  Pop $0
  ${If} $0 == 0
    Sleep 2500
    nsExec::Exec 'taskkill /im "${APP}" /f'
    Pop $0
  ${EndIf}
!macroend

Section "-Install"
  SetOutPath "$INSTDIR"
  !insertmacro CloseApp  ; an open settings window locks its .exe
  !insertmacro SetAside "ps3eye-camera.ax"
  !insertmacro SetAside "ps3eye-camera32.ax"
  ${If} ${RunningX64}
    File "..\build\x64\${APP}"
    File "..\build\x64\ps3eye-camera.ax"
    !insertmacro SetAside "ps3eye-mic.dll"
    File "..\build\x64\ps3eye-mic.dll"
  ${Else}
    File "..\build\x86\${APP}"
  ${EndIf}
  File "/oname=ps3eye-camera32.ax" "..\build\x86\ps3eye-camera.ax"
  File "/oname=Guide.txt" "..\docs\GUIDE.txt"
  File "/oname=Licence.txt" "..\LICENSE"
  File "/oname=Third-party licences.txt" "..\THIRD-PARTY.txt"
  Delete "$INSTDIR\RNNoise licence.txt"  ; from 1.0.0
  SetOutPath "$INSTDIR\driver"
  File "..\driver\ps3eye-winusb.inf"
  File "..\driver\ps3eye-winusb.cat"
  File "..\driver\install-driver.ps1"
  File "..\driver\uninstall-driver.ps1"
  File "..\driver\mic-effect.ps1"
  File "..\driver\usb-sleep.ps1"
  File "..\driver\fix-mic.ps1"
  Delete "$INSTDIR\driver\rename-mic.ps1"  ; from 1.0.0
  SetOutPath "$INSTDIR\driver\frameserver"
  File "..\build\frameserver\ps3eye-frameserver.inf"
  File "..\build\frameserver\ps3eye-frameserver.cat"
  File "..\build\frameserver\ps3eye-mfsource.dll"
  SetOutPath "$INSTDIR"
  WriteUninstaller "$INSTDIR\uninstall.exe"

  DetailPrint "Installing the camera driver (kept if one is already working)..."
  StrCpy $0 1
  ${If} ${SectionIsSelected} ${SecModern}
    nsExec::ExecToLog 'powershell -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\driver\install-driver.ps1" -FrameServer'
    Pop $0
  ${EndIf}
  ${If} $0 != 0  ; not asked for, or it failed: the plain driver
    nsExec::ExecToLog 'powershell -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\driver\install-driver.ps1"'
    Pop $0
  ${EndIf}
  ${If} $0 != 0
    MessageBox MB_ICONEXCLAMATION "The camera driver could not be installed (see $INSTDIR\driver\install-driver.log). The rest is installed; run setup again to retry."
  ${EndIf}

  DetailPrint "Registering the camera for apps..."
  ${If} ${RunningX64}
    ${DisableX64FSRedirection}  ; the 64-bit regsvr32 for the 64-bit filter
    ExecWait '"$WINDIR\System32\regsvr32.exe" /s "$INSTDIR\ps3eye-camera.ax"' $0
    ${EnableX64FSRedirection}
    ${If} $0 != 0
      MessageBox MB_ICONEXCLAMATION "The camera could not be registered for 64-bit apps (regsvr32 error $0)."
    ${EndIf}
  ${EndIf}
  ExecWait '"$WINDIR\System32\regsvr32.exe" /s "$INSTDIR\ps3eye-camera32.ax"' $0
  ${If} $0 != 0
    MessageBox MB_ICONEXCLAMATION "The camera could not be registered for 32-bit apps (regsvr32 error $0)."
  ${EndIf}

  ${If} ${RunningX64}
    DetailPrint "Setting up and naming the microphone (sound stops for a moment)..."
    nsExec::ExecToLog 'powershell -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\driver\mic-effect.ps1"'
    Pop $0
    ${If} $0 != 0
      MessageBox MB_ICONEXCLAMATION "The microphone clean-up could not be set up (see $INSTDIR\driver\mic-effect.log). The microphone works without it." /SD IDOK
    ${EndIf}
  ${Else}
    DetailPrint "Naming the cameras and their microphones..."
    ExecWait '"$INSTDIR\${APP}" /names' $0  ; src\names.h; mic-effect.ps1 does it on 64-bit Windows
  ${EndIf}

  CreateShortcut "$SMPROGRAMS\${NAME}.lnk" "$INSTDIR\${APP}"
  CreateShortcut "$SMPROGRAMS\${NAME} guide.lnk" "$INSTDIR\Guide.txt"
  ; An update can change the icon at the same path; without this the taskbar and Start menu keep the cached old one.
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'  ; SHCNE_ASSOCCHANGED
  WriteRegStr HKLM "${UNINST_KEY}" "DisplayName" "${NAME}"
  WriteRegStr HKLM "${UNINST_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "${UNINST_KEY}" "Publisher" "CeeJay.dk"
  WriteRegStr HKLM "${UNINST_KEY}" "URLInfoAbout" "https://ceejay.dk"
  WriteRegStr HKLM "${UNINST_KEY}" "DisplayIcon" "$INSTDIR\${APP}"
  WriteRegStr HKLM "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKLM "${UNINST_KEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegDWORD HKLM "${UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKLM "${UNINST_KEY}" "NoRepair" 1
  WriteRegDWORD HKLM "${UNINST_KEY}" "EstimatedSize" 6000
  DetailPrint "If the camera was plugged in, unplug it and plug it in again."
SectionEnd

Section "Uninstall"
  !insertmacro CloseApp
  ${If} ${RunningX64}
    ${DisableX64FSRedirection}
    ExecWait '"$WINDIR\System32\regsvr32.exe" /u /s "$INSTDIR\ps3eye-camera.ax"'
    ${EnableX64FSRedirection}
  ${EndIf}
  ExecWait '"$WINDIR\System32\regsvr32.exe" /u /s "$INSTDIR\ps3eye-camera32.ax"'
  ${If} ${RunningX64}  ; before the shared settings go, which the next script removes
    nsExec::ExecToLog 'powershell -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\driver\mic-effect.ps1" -Undo'
    Pop $0
  ${EndIf}
  ; Removes only this setup's driver package; another WinUSB driver (CL-Eye's) is not touched.
  nsExec::ExecToLog 'powershell -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\driver\usb-sleep.ps1" -Off'
  Pop $0
  nsExec::ExecToLog 'powershell -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\driver\uninstall-driver.ps1"'
  Pop $0
  ExecWait '"$INSTDIR\${APP}" /names off' $0
  Delete "$SMPROGRAMS\${NAME}.lnk"
  Delete "$SMPROGRAMS\${NAME} guide.lnk"
  Delete "$INSTDIR\Guide.txt"
  Delete "$INSTDIR\Licence.txt"
  Delete "$INSTDIR\Third-party licences.txt"
  !insertmacro SetAside "ps3eye-camera.ax"  ; not Delete /REBOOTOK: that would take the new file if setup runs again before the restart
  !insertmacro SetAside "ps3eye-camera32.ax"
  !insertmacro SetAside "ps3eye-mic.dll"
  Delete "$INSTDIR\${APP}"
  RMDir /r "$INSTDIR\driver"
  Delete "$INSTDIR\uninstall.exe"
  RMDir /REBOOTOK "$INSTDIR"
  DeleteRegKey HKLM "${UNINST_KEY}"
  ; The camera settings in HKCU\Software\PS3 Eye Camera stay, as most apps leave their settings.
SectionEnd
