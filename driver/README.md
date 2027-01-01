# PS3 Eye WinUSB driver package

Lets the PS3 Eye camera work on a Windows 10/11 PC with no CL-Eye driver. It binds the camera
interface (`USB\VID_1415&PID_2000&MI_00`) to Windows' own WinUSB driver. No driver files are
shipped or copied, because WinUSB is part of Windows. The microphone (`MI_01`) is not matched and
keeps Windows' USB audio driver.

The INF registers device interface GUID `{4CFF9941-D72F-4951-9291-03D8FC97FE30}`, the same one
CL-Eye uses, so `src/ps3eye.cpp` (`kInterfaceGuid`) finds the camera with either driver.

## Files

| File | Purpose |
|---|---|
| `ps3eye-winusb.inf` | Driver INF: class USBDevice, provider/manufacturer CeeJay.dk, device name "PS3 Eye Camera", x64/x86/arm64 sections |
| `ps3eye-winusb.cat` | Unsigned catalog (SHA1 + SHA256 hash of the INF, OSAttr 6.1–10.0) |
| `ps3eye-winusb.cdf` | makecat definition for the catalog |
| `build-catalog.cmd` | Rebuilds the catalog with the Windows SDK's makecat. Run after every INF change |
| `install-driver.ps1` | Installs (run elevated by the installer) |
| `uninstall-driver.ps1` | Removes the package and its certificates |
| `frameserver\` | The package with the Media Foundation source |
| `mic-effect.ps1` | Sets up the microphone clean-up; `-Undo` removes it |
| `fix-mic.ps1` | Frees a microphone that delivers no sound |
| `usb-sleep.ps1` | Lets the cameras sleep while unused; `-Off` undoes it |

Class: **USBDevice**, Microsoft's recommended class for WinUSB devices (Device Manager:
"Universal Serial Bus devices"). CL-Eye used **Image**, but that class is meant for still-image
(WIA/STI) drivers and brings nothing for a WinUSB device. Windows 10 and 11 have the USBDevice
class built in, so no ClassInstall32 section is needed (Windows 7 would need one; not supported).

## Install

`install-driver.ps1` follows libwdi/Zadig:

1. Reports the camera interface's current driver. If it already uses WinUSB (for example CL-Eye's
   driver), it logs that and exits 0 without changes unless `-Force` is given.
2. Copies the INF and the unsigned catalog to a temp folder that only administrators can open (the shipped catalog stays unsigned).
3. Creates a self-signed code-signing certificate `CN=CeeJay.dk PS3 Eye driver (local)`
   (private key not exportable, valid 30 years) in the machine's personal store, where only administrators can use the key.
4. Signs the catalog copy with `Set-AuthenticodeSignature` (SHA256).
5. Exports only the public certificate and adds it to LocalMachine `Root` and `TrustedPublisher`.
6. Deletes the certificate and its private key from the personal store, then checks that the
   catalog signature now reads Valid.
7. Runs `pnputil /add-driver <inf> /install`. Accepts exit code 0, 3010 (restart needed) and 259
   (added, no device updated, for example camera not plugged in).

Every step is logged to `install-driver.log` next to the script. Exit code 1 on failure, after
removing the trust added in that run and the private key. A 32-bit caller (NSIS) is handled: the
script restarts itself in 64-bit PowerShell. Call it with `-ExecutionPolicy Bypass`.
`-CheckOnly` reports the current driver and changes nothing.

With `-Force` over CL-Eye's driver, Windows ranks both packages as equally signed (not WHQL), and
the newer DriverVer (ours) wins.

`-FrameServer` installs `frameserver\` instead: the same WinUSB binding plus a Media Foundation source, so that
Windows' Camera app sees the camera too (64-bit Windows only; build it first with `frameserver\build-catalog.cmd`).
It also replaces an older version of our own package and removes what that leaves behind.
Frame Server runs under an account of its own, so the settings and dark frames get a shared copy (`HKLM\SOFTWARE\PS3 Eye Camera`
and `%ProgramData%\PS3 Eye Camera\dark`). **Every user of the PC can change that copy**, and with it the camera's picture for the others.

## Uninstall

`uninstall-driver.ps1` (elevated) finds every driver-store package whose original INF is
`ps3eye-winusb.inf` from provider CeeJay.dk (`Get-WindowsDriver -Online`, which does not depend on the
system language), runs `pnputil /delete-driver oemNN.inf /uninstall`, and removes every certificate
with our subject from LocalMachine `Root` and `TrustedPublisher`. Logged to `uninstall-driver.log`.
Exit code 0, 3010 (done, but Windows needs a restart) or 1 on failure.

## Trust implications

Each install adds one new root certificate to the PC. Its private key is created on that PC,
used once to sign this catalog, and deleted straight away, so nothing can sign anything else with
it later. The risk is limited to the moment between creation and deletion (seconds, elevated,
local). It is still a trusted root CA in the machine store until uninstall removes it: anyone who
copied the key during that window could have made code trusted on that PC. This is the same model
as Zadig/libwdi. Reinstalling adds another certificate. Uninstall removes all of them.

## Tested

Both packages are installed and used on Windows 10 22H2 (64-bit), also over CL-Eye's driver with `-Force`. Not tested:
Windows 11, 32-bit Windows and ARM64.

By hand, in an elevated PowerShell:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File ".\driver\install-driver.ps1"
```

Undo: the same with `uninstall-driver.ps1`.
