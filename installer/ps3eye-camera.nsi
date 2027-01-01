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
; By full path: a bare name is looked for beside the setup first, so among the downloads.
!define PS '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe"'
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
!include "nsDialogs.nsh"
; The app's colours (src\theme.h); the pages' own controls follow in DarkWindow and DarkPage
!define SURFACE "2E3136"
!define MUI_BGCOLOR "25272B"
!define MUI_TEXTCOLOR "E7E9ED"
!define MUI_FINISHPAGE_LINK_COLOR "55B6E9"
!define MUI_INSTFILESPAGE_COLORS "${MUI_TEXTCOLOR} ${SURFACE}"
!define MUI_CUSTOMFUNCTION_GUIINIT DarkWindow
!define MUI_CUSTOMFUNCTION_UNGUIINIT un.DarkWindow
!define MUI_ICON "..\res\ps3eye.ico"
!define MUI_UNICON "..\res\ps3eye.ico"
!define MUI_ABORTWARNING
!define MUI_WELCOMEPAGE_TITLE "Welcome to the ${NAME} setup (CeeJay.dk)"
!define MUI_WELCOMEFINISHPAGE_BITMAP "..\res\setup-100.bmp"
!define MUI_PAGE_CUSTOMFUNCTION_PRE WelcomePicture
!define MUI_PAGE_CUSTOMFUNCTION_SHOW WelcomeText
!define MUI_FINISHPAGE_TEXT "${NAME} is installed.$\r$\n$\r$\nFirst install, or the camera or microphone doesn't work? Unplug the camera and plug it in again, or restart Windows.$\r$\n$\r$\nClose and reopen programs that use the camera."
!define MUI_FINISHPAGE_TEXT_LARGE
!define MUI_FINISHPAGE_REBOOTLATER_DEFAULT
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_TEXT "Open ${NAME} settings"
!define MUI_FINISHPAGE_RUN_FUNCTION RunApp
!define MUI_FINISHPAGE_LINK "New versions: github.com/CeeJayDK/PS3Eye-for-Windows"
!define MUI_FINISHPAGE_LINK_LOCATION "https://github.com/CeeJayDK/PS3Eye-for-Windows/releases"
!insertmacro MUI_PAGE_WELCOME
Page custom ModernPage ModernLeave
; No page for the folder: outside Program Files any program could replace what runs from it as administrator, or in the sound service.
!define MUI_PAGE_CUSTOMFUNCTION_SHOW DarkPage
!insertmacro MUI_PAGE_INSTFILES
!define MUI_PAGE_CUSTOMFUNCTION_SHOW DarkFinish
!insertmacro MUI_PAGE_FINISH
!define MUI_PAGE_CUSTOMFUNCTION_SHOW un.DarkPage
!insertmacro MUI_UNPAGE_CONFIRM
!define MUI_PAGE_CUSTOMFUNCTION_SHOW un.DarkPage
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

; Windows has dark buttons and scroll bars, but only for programs that ask in these undocumented ways (from Windows 10 1903; before that
; they stay light). With high contrast on, the pages keep Windows' colours.
!macro Dark UN
Function ${UN}DarkControl  ; $R1
  System::Call 'uxtheme::#133(p$R1, i1)'  ; AllowDarkModeForWindow
  System::Call 'uxtheme::SetWindowTheme(p$R1, w"DarkMode_Explorer", p0)'
FunctionEnd
; Windows draws the text of check boxes, radio buttons and group boxes black whatever the theme: so a label of our own over it. $R1: the
; control, on the page $R0. Clicks go through it to the control, which keeps its text for screen readers (so no & in it: Alt and that
; letter would find the label first).
Function ${UN}DarkText
  System::Call 'user32::GetWindowLong(p$R1, i-16) i.R3'
  IntOp $R3 $R3 & 0xF
  ${If} $R3 < 2  ; push buttons
  ${OrIf} $R3 > 9
    Return
  ${EndIf}
  System::Call 'user32::GetWindowText(p$R1, t.R4, i200)'
  System::Call '*(i,i,i,i)p.R5'
  System::Call 'user32::GetWindowRect(p$R1, pR5)'
  System::Call 'user32::MapWindowPoints(p0, p$R0, pR5, i2)'
  System::Call '*$R5(i.R6, i.R7, i.R8, i.R9)'
  System::Free $R5
  IntOp $R8 $R8 - $R6
  IntOp $R9 $R9 - $R7
  System::Call 'user32::GetDpiForSystem() i.R5'
  ${If} $R5 = 0
  ${OrIf} $R5 == "error"
    StrCpy $R5 96
  ${EndIf}
  ${If} $R3 = 7  ; group box: no text of its own, the label stands in the line
    SendMessage $R1 ${WM_SETTEXT} 0 "STR:"
    IntOp $R3 $R5 / 12
    IntOp $R6 $R6 + $R3
    StrCpy $R4 " $R4 "
    IntOp $R9 $R5 / 6
    IntOp $R8 $R5 * 98
    IntOp $R8 $R8 / 100
  ${Else}
    IntOp $R3 $R5 * 16
    IntOp $R3 $R3 / 96
    IntOp $R6 $R6 + $R3
    IntOp $R8 $R8 - $R3
  ${EndIf}
  System::Call 'user32::GetWindowLong(p$R1, i-16) i.R3'
  IntOp $R3 $R3 | 0x04000000  ; WS_CLIPSIBLINGS: it doesn't draw over the label
  System::Call 'user32::SetWindowLong(p$R1, i-16, i$R3)'
  ; WS_CHILD, WS_VISIBLE, SS_CENTERIMAGE
  System::Call 'user32::CreateWindowEx(i0, t"STATIC", tR4, i0x50000200, iR6, iR7, iR8, iR9, p$R0, p0, p0, p0) p.R3'
  SendMessage $R1 ${WM_GETFONT} 0 0 $R4
  SendMessage $R3 ${WM_SETFONT} $R4 1
  SetCtlColors $R3 "${MUI_TEXTCOLOR}" "${MUI_BGCOLOR}"
  System::Call 'user32::SetWindowPos(p$R3, p0, i0, i0, i0, i0, i0x13)'  ; on top
FunctionEnd
Function ${UN}DarkWindow
  ${IfNot} ${IsHighContrastModeActive}
    System::Call 'uxtheme::#135(i2)'  ; SetPreferredAppMode: dark
    System::Call 'dwmapi::DwmSetWindowAttribute(p$HWNDPARENT, i20, *i1, i4)'  ; the title bar
    SetCtlColors $HWNDPARENT "${MUI_TEXTCOLOR}" "${MUI_BGCOLOR}"
    SetCtlColors $mui.Branding.Background "9EA4AE" "${MUI_BGCOLOR}"
    SendMessage $mui.Branding.Background ${WM_SETTEXT} 0 "STR: "  ; else it shows twice, a little apart
    SetCtlColors $mui.Branding.Text "9EA4AE" "${MUI_BGCOLOR}"
    ${For} $R0 1 3  ; Next, Cancel, Back
      GetDlgItem $R1 $HWNDPARENT $R0
      Call ${UN}DarkControl
    ${Next}
  ${EndIf}
FunctionEnd
Function ${UN}DarkPage
  ${If} ${IsHighContrastModeActive}
    Return
  ${EndIf}
  FindWindow $R0 "#32770" "" $HWNDPARENT
  SetCtlColors $R0 "${MUI_TEXTCOLOR}" "${MUI_BGCOLOR}"
  FindWindow $R1 "" "" $R0
  ${While} $R1 <> 0
    System::Call 'user32::GetClassName(p$R1, t.R2, i64)'
    ${If} $R2 == "Edit"
      SetCtlColors $R1 "${MUI_TEXTCOLOR}" "${SURFACE}"
    ${Else}
      SetCtlColors $R1 "${MUI_TEXTCOLOR}" "${MUI_BGCOLOR}"
    ${EndIf}
    ${If} $R2 == "Button"
      Call ${UN}DarkText
    ${EndIf}
    ${If} $R2 == "msctls_progress32"
      System::Call 'uxtheme::SetWindowTheme(p$R1, w" ", w" ")'  ; with a theme it takes no colours
      SendMessage $R1 0x409 0 0xE9B655   ; PBM_SETBARCOLOR, blue first
      SendMessage $R1 0x2001 0 0x36312E  ; PBM_SETBKCOLOR
    ${Else}
      Call ${UN}DarkControl
    ${EndIf}
    FindWindow $R1 "" "" $R0 $R1
  ${EndWhile}
FunctionEnd
!macroend
!insertmacro Dark ""
!insertmacro Dark "un."
Function DarkFinish  ; its texts have their colours already
  StrCpy $R1 $mui.FinishPage.RebootLater
  ${If} $R1 <> 0  ; a restart is asked for: never one by just pressing Enter
    ${NSD_SetFocus} $R1
    SendMessage $mui.FinishPage.RebootNow ${BM_SETCHECK} ${BST_UNCHECKED} 0
    SendMessage $R1 ${BM_SETCHECK} ${BST_CHECKED} 0
  ${EndIf}
  ${If} ${IsHighContrastModeActive}
    Return
  ${EndIf}
  StrCpy $R0 $mui.FinishPage
  !macro DarkBox BOX
    StrCpy $R1 ${BOX}
    ${If} $R1 <> 0
      Call DarkText
      Call DarkControl
    ${EndIf}
  !macroend
  !insertmacro DarkBox $mui.FinishPage.Run
  !insertmacro DarkBox $mui.FinishPage.RebootNow
  !insertmacro DarkBox $mui.FinishPage.RebootLater
FunctionEnd

; An app that has the camera list open keeps the filter loaded: renaming a loaded file still works. Always to a new name, as another
; app may still have the copy before it. The renamed ones go at the end of the setup, or when the PC restarts if an app still has them.
; That alone is no reason to ask for a restart.
!macro SetAside FILE
  Delete "$INSTDIR\${FILE}.old"  ; from 1.1
  ${If} ${FileExists} "$INSTDIR\${FILE}"
    GetTempFileName $R0 "$INSTDIR"
    Delete $R0
    Rename "$INSTDIR\${FILE}" $R0
    Delete /REBOOTOK $R0
    SetRebootFlag false
    ${If} ${FileExists} "$INSTDIR\${FILE}"
      SetErrorLevel 2
      MessageBox MB_ICONEXCLAMATION "${FILE} is in use and could not be replaced. Restart the PC and run setup again." /SD IDOK
    ${EndIf}
  ${EndIf}
!macroend

Var Modern     ; 1: also for the Windows Camera app and other modern apps (BST_CHECKED)
Var ModernBox

Function WelcomePicture  ; the one for this display scaling: Windows stretches pictures badly. For the last page too.
  InitPluginsDir
  System::Call 'user32::GetDpiForSystem() i.r0'  ; "error", so 0, before Windows 10 1607
  ${If} $0 > 192
    File "/oname=$PLUGINSDIR\modern-wizard.bmp" "..\res\setup-300.bmp"
  ${ElseIf} $0 > 144
    File "/oname=$PLUGINSDIR\modern-wizard.bmp" "..\res\setup-200.bmp"
  ${ElseIf} $0 > 120
    File "/oname=$PLUGINSDIR\modern-wizard.bmp" "..\res\setup-150.bmp"
  ${ElseIf} $0 > 96
    File "/oname=$PLUGINSDIR\modern-wizard.bmp" "..\res\setup-125.bmp"
  ${EndIf}
FunctionEnd
Function WelcomeText  ; instead of the page's own text, which can't hold a link
  ShowWindow $mui.WelcomePage.Text ${SW_HIDE}
  StrCpy $1 ""
  ${If} ${RunningX64}
    StrCpy $1 "${U+2022} the camera for Windows' own Camera app and other modern apps (Media Foundation)$\r$\n"
  ${EndIf}
  nsDialogs::CreateControl "SysLink" ${DEFAULT_STYLES}|${WS_TABSTOP} 0 120u 45u 195u 130u "This installs the PS3 Eye camera for Windows, by <a>CeeJay.dk</a>.$\r$\n$\r$\nIt is a complete package:$\r$\n${U+2022} the camera driver$\r$\n${U+2022} the camera for 64- and 32-bit programs (Discord, OBS, Zoom, browsers, ...)$\r$\n$1${U+2022} the microphone driver, with noise removal$\r$\n${U+2022} the ${NAME} settings app$\r$\n$\r$\nPlug the camera in before you continue, if you can. Then its microphone is set up right away."
  Pop $0
  SetCtlColors $0 "${MUI_TEXTCOLOR}" "${MUI_BGCOLOR}"
  ; LM_SETITEM, the first link, LIS_DEFAULTCOLORS: the text's colour, as Windows' dark blue can hardly be read on this
  System::Call '*(i3, i0, i0x10, i0x10, &w48 "", &w2084 "")p.R1'
  System::Call 'user32::SendMessage(p$0, i0x702, p0, p$R1)'
  System::Free $R1
  GetFunctionAddress $1 WelcomeLink
  nsDialogs::OnNotify $0 $1
FunctionEnd
Function WelcomeLink
  Pop $0
  Pop $1  ; what happened
  Pop $0
  ${If} $1 = -2    ; NM_CLICK
  ${OrIf} $1 = -4  ; NM_RETURN
    Exec '"$WINDIR\explorer.exe" "https://ceejay.dk"'  ; through Explorer: the browser must not run as administrator
  ${EndIf}
FunctionEnd

; Only on Windows 11, as this isn't tested there yet; without a question it is installed on 64-bit Windows 10 and never on 32-bit.
; Not NSIS' own page of components: its check boxes stay 16 pixels at every display scaling.
Function ModernPage
  ${IfNot} ${RunningX64}
  ${OrIfNot} ${AtLeastBuild} 22000
    Abort  ; no page
  ${EndIf}
  !insertmacro MUI_HEADER_TEXT "Modern apps" "Choose whether they should see the camera too."
  nsDialogs::Create 1018
  Pop $0
  ${If} $0 == error
    Abort
  ${EndIf}
  ${NSD_CreateLabel} 0 0 100% 24u "The setup installs the camera for Discord, OBS, Zoom, browsers and older programs, the microphone, and the app with all settings."
  Pop $0
  ${NSD_CreateCheckBox} 0 34u 100% 12u "Windows Camera app and other modern apps"
  Pop $ModernBox
  ${NSD_SetState} $ModernBox $Modern
  ${NSD_CreateLabel} 12u 48u -12u 34u "Also shows the camera to programs that use only Media Foundation, such as Windows' own Camera app. Not tested on Windows 11 yet."
  Pop $0
  Call DarkPage
  nsDialogs::Show
FunctionEnd
Function ModernLeave
  ${NSD_GetState} $ModernBox $Modern
FunctionEnd

Function .onInit
  SetShellVarContext all  ; Start menu for every user, as the camera is
  StrCpy $Modern 1
  ${If} ${RunningX64}
    SetRegView 64  ; Apps & features entry in the 64-bit registry, like the 64-bit filter
    ReadRegStr $0 HKLM "SOFTWARE\Classes\CLSID\{6E2A4C63-7F3B-4E0B-9B52-3D0C2E5A9E01}\InprocServer32" ""  ; chosen before
    ${If} $0 == ""
    ${AndIf} ${AtLeastBuild} 22000  ; Windows 11: not tested there yet, so only for who asks for it
      StrCpy $Modern 0
    ${EndIf}
  ${Else}
    StrCpy $INSTDIR "$PROGRAMFILES\${NAME}"
    StrCpy $Modern 0  ; that driver is 64-bit only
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
  nsExec::Exec '"$SYSDIR\taskkill.exe" /im "${APP}"'
  Pop $0
  ${If} $0 == 0
    Sleep 2500
    nsExec::Exec '"$SYSDIR\taskkill.exe" /im "${APP}" /f'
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
  ${If} $Modern == 1
    nsExec::ExecToLog '${PS} -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\driver\install-driver.ps1" -FrameServer'
    Pop $0
  ${EndIf}
  ${If} $0 != 0  ; not asked for, or it failed: the plain driver
  ${AndIf} $0 != 3010
    nsExec::ExecToLog '${PS} -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\driver\install-driver.ps1"'
    Pop $0
  ${EndIf}
  ${If} $0 == 3010  ; Windows itself needs a restart for the driver: the last page asks for it
    SetRebootFlag true
  ${ElseIf} $0 != 0
    MessageBox MB_ICONEXCLAMATION "The camera driver could not be installed (see $INSTDIR\driver\install-driver.log). The rest is installed; run setup again to retry." /SD IDOK
  ${EndIf}

  DetailPrint "Registering the camera for apps..."
  ${If} ${RunningX64}
    ${DisableX64FSRedirection}  ; the 64-bit regsvr32 for the 64-bit filter
    ExecWait '"$WINDIR\System32\regsvr32.exe" /s "$INSTDIR\ps3eye-camera.ax"' $0
    ${EnableX64FSRedirection}
    ${If} $0 != 0
      MessageBox MB_ICONEXCLAMATION "The camera could not be registered for 64-bit apps (regsvr32 error $0)." /SD IDOK
    ${EndIf}
  ${EndIf}
  ExecWait '"$WINDIR\System32\regsvr32.exe" /s "$INSTDIR\ps3eye-camera32.ax"' $0
  ${If} $0 != 0
    MessageBox MB_ICONEXCLAMATION "The camera could not be registered for 32-bit apps (regsvr32 error $0)." /SD IDOK
  ${EndIf}

  ${If} ${RunningX64}
    DetailPrint "Setting up and naming the microphone (sound stops for a moment)..."
    nsExec::ExecToLog '${PS} -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\driver\mic-effect.ps1"'
    Pop $0
    ${If} $0 != 0
      MessageBox MB_ICONEXCLAMATION "The microphone clean-up could not be set up (see $INSTDIR\driver\mic-effect.log). The microphone works without it." /SD IDOK
    ${EndIf}
  ${Else}
    DetailPrint "Naming the cameras and their microphones..."
    ExecWait '"$INSTDIR\${APP}" /names' $0  ; src\names.h; mic-effect.ps1 does it on 64-bit Windows
  ${EndIf}

  Delete "$INSTDIR\ns*.tmp"  ; SetAside's: the sound service let go of the microphone's when it restarted; what an app still has stays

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
  StrCpy $R8 ""  ; the logs of what could not be removed
  ${If} ${RunningX64}
    ${DisableX64FSRedirection}
    ExecWait '"$WINDIR\System32\regsvr32.exe" /u /s "$INSTDIR\ps3eye-camera.ax"'
    ${EnableX64FSRedirection}
  ${EndIf}
  ExecWait '"$WINDIR\System32\regsvr32.exe" /u /s "$INSTDIR\ps3eye-camera32.ax"'
  ${If} ${RunningX64}  ; before the shared settings go, which the next script removes
    nsExec::ExecToLog '${PS} -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\driver\mic-effect.ps1" -Undo'
    Pop $0
    ${If} $0 != 0  ; also "error"
      StrCpy $R8 "$\r$\n$INSTDIR\driver\mic-effect.log"
    ${EndIf}
  ${EndIf}
  ; Removes only this setup's driver package; another WinUSB driver (CL-Eye's) is not touched.
  nsExec::ExecToLog '${PS} -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\driver\usb-sleep.ps1" -Off'
  Pop $0
  nsExec::ExecToLog '${PS} -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\driver\uninstall-driver.ps1"'
  Pop $R9
  ${If} $R9 != 0
  ${AndIf} $R9 != 3010
    StrCpy $R8 "$R8$\r$\n$INSTDIR\driver\uninstall-driver.log"
  ${EndIf}
  ${If} $R8 != ""  ; what follows deletes the scripts and the entry in Windows' list of apps: then nothing could try again
    SetErrorLevel 2
    MessageBox MB_YESNO|MB_ICONEXCLAMATION|MB_DEFBUTTON2 "The driver or the microphone clean-up could not be removed. See:$R8$\r$\n$\r$\nChoose No to keep the program, then close programs that use the camera, unplug it and uninstall again.$\r$\n$\r$\nDelete the program anyway?" /SD IDNO IDYES anyway
    Abort "Not everything could be removed: uninstall again."
    anyway:
  ${EndIf}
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
  ${If} $R9 == 3010
    MessageBox MB_ICONINFORMATION "Restart Windows to finish removing the camera driver." /SD IDOK
  ${EndIf}
SectionEnd
