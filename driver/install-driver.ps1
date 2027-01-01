<#
.SYNOPSIS
  Installs ps3eye-winusb.inf (inbox WinUSB for the PS3 Eye camera interface) the way libwdi/Zadig does.
.DESCRIPTION
  Run elevated. Steps: check the camera's current driver; copy the INF and unsigned catalog to a
  staging folder that only administrators can open; create a one-off self-signed code-signing certificate; sign the catalog;
  trust the public certificate (LocalMachine Root + TrustedPublisher); delete the private key;
  pnputil /add-driver /install. Every step is logged to install-driver.log next to this script.
  Exit code 0 = installed or skipped (WinUSB already bound), 1 = failure.
.PARAMETER Force
  Install even if the camera interface already uses WinUSB (for example CL-Eye's driver).
.PARAMETER CheckOnly
  Only report the camera's current driver; changes nothing and needs no elevation.
.PARAMETER FrameServer
  Install frameserver\ps3eye-frameserver.inf instead: the same WinUSB binding plus the Frame Server media source
  (ps3eye-mfsource.dll), so the Windows Camera app sees the camera. 64-bit Windows only. Also makes the shared
  settings copy the media source reads under Frame Server's service account: HKLM\SOFTWARE\PS3 Eye Camera and
  %ProgramData%\PS3 Eye Camera\dark, writable by Users, filled from this user's settings and dark frames. The
  camera apps keep it up to date after that.
#>
param([switch]$Force, [switch]$CheckOnly, [switch]$FrameServer)

# A 32-bit installer starts 32-bit PowerShell; pnputil and DISM need the 64-bit one.
if ([Environment]::Is64BitOperatingSystem -and -not [Environment]::Is64BitProcess) {
    $ps64 = "$env:SystemRoot\Sysnative\WindowsPowerShell\v1.0\powershell.exe"
    $fwd = @(); if ($Force) { $fwd += '-Force' }; if ($CheckOnly) { $fwd += '-CheckOnly' }; if ($FrameServer) { $fwd += '-FrameServer' }
    & $ps64 -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath @fwd
    exit $LASTEXITCODE
}

$ErrorActionPreference = 'Stop'
$Subject  = 'CN=CeeJay.dk PS3 Eye driver (local)'
$InfName  = 'ps3eye-winusb.inf'
$CatName  = 'ps3eye-winusb.cat'
$PkgDir   = $PSScriptRoot
$Extra    = @()
if ($FrameServer) {
    $InfName = 'ps3eye-frameserver.inf'; $CatName = 'ps3eye-frameserver.cat'
    $PkgDir  = Join-Path $PSScriptRoot 'frameserver'
    if (-not (Test-Path (Join-Path $PkgDir $CatName))) { $PkgDir = Join-Path $PSScriptRoot '..\build\frameserver' }  # from the source folder
    $Extra = @('ps3eye-mfsource.dll')
}
$DeviceId = 'USB\VID_1415&PID_2000&MI_00\*'
$LogFile  = Join-Path $PSScriptRoot 'install-driver.log'

function Log([string]$msg) {
    $line = '{0:yyyy-MM-dd HH:mm:ss}  {1}' -f (Get-Date), $msg
    Write-Host $line
    try { Add-Content -LiteralPath $LogFile -Value $line -Encoding UTF8 } catch { }  # without admin rights, -CheckOnly can't write here
}

$staging = $null; $certPath = $null; $trusted = @()
try {
    Log "install-driver.ps1 started (Force=$Force, CheckOnly=$CheckOnly, FrameServer=$FrameServer) from $PSScriptRoot"

    if (-not ((Get-Content -LiteralPath (Join-Path $PkgDir $InfName) -Raw) -match '(?m)^DriverVer\s*=\s*[\d/]+,\s*([\d.]+)')) { throw "No version in $InfName" }
    $version = [version]$Matches[1]

    # 1. Current driver of the camera interface (present or remembered instances).
    $winusbBound = $false
    $devices = @(Get-PnpDevice -InstanceId $DeviceId -ErrorAction SilentlyContinue)
    if (-not $devices) { Log 'Camera interface not known to this PC yet (never plugged in); the driver will apply when it is.' }
    $here = @($devices | Where-Object Present); if ($here) { $devices = $here }  # an old USB port that nothing is in decides nothing
    foreach ($d in $devices) {
        $p = @{}
        Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName DEVPKEY_Device_Service, DEVPKEY_Device_DriverProvider, DEVPKEY_Device_DriverVersion, DEVPKEY_Device_DriverInfPath -ErrorAction SilentlyContinue |
            ForEach-Object { $p[$_.KeyName] = $_.Data }
        Log ("Device {0}: status {1}, service '{2}', provider '{3}', INF '{4}'" -f $d.InstanceId, $d.Status,
            $p['DEVPKEY_Device_Service'], $p['DEVPKEY_Device_DriverProvider'], $p['DEVPKEY_Device_DriverInfPath'])
        # Without its .inf the driver is gone: CL-Eye was removed, and Windows only remembers the port.
        if ($p['DEVPKEY_Device_Service'] -eq 'WinUSB' -and (Test-Path "$env:SystemRoot\INF\$($p['DEVPKEY_Device_DriverInfPath'])")) {
            # Our own older package is replaced by the frame server's newer one; another's (CL-Eye's) is kept.
            if ($FrameServer -and $p['DEVPKEY_Device_DriverProvider'] -eq 'CeeJay.dk' -and [version]$p['DEVPKEY_Device_DriverVersion'] -lt $version) { Log "Older than this package, $version" }
            else { $winusbBound = $true }
        }
    }
    if ($CheckOnly) { Log 'CheckOnly: nothing changed.'; exit 0 }
    if ($winusbBound -and -not $Force) {
        Log 'The camera interface already uses WinUSB; nothing to do. Use -Force to install this package anyway.'
        exit 0
    }

    $admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    if (-not $admin) { throw 'This script must run elevated (as administrator).' }

    # 2. Staging copy, so the shipped catalog stays unsigned and reusable. Not in the user's own temp folder: another program of
    # theirs could change the files there just before they are signed and trusted. Made with its rights, so it is never open.
    $staging = Join-Path $env:SystemRoot ('Temp\ps3eye-driver-' + [guid]::NewGuid())
    $only = New-Object Security.AccessControl.DirectorySecurity
    $only.SetSecurityDescriptorSddlForm('O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)')  # SYSTEM and Administrators, nothing inherited
    [IO.Directory]::CreateDirectory($staging, $only) | Out-Null
    Copy-Item -LiteralPath (@($InfName, $CatName) + $Extra | ForEach-Object { Join-Path $PkgDir $_ }) -Destination $staging
    Log "Staged $InfName, $CatName $Extra in $staging"

    # 3. One-off signing certificate (private key never exportable, deleted below). In the machine's store: only administrators can use its key.
    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $Subject -CertStoreLocation Cert:\LocalMachine\My `
        -KeyExportPolicy NonExportable -HashAlgorithm SHA256 -NotAfter (Get-Date).AddYears(30)
    $certPath = "Cert:\LocalMachine\My\$($cert.Thumbprint)"
    Log "Created signing certificate $($cert.Thumbprint) ($Subject), valid to $($cert.NotAfter)"

    # 4. Sign the staged catalog. Untrusted-root status is expected until step 6.
    $sig = Set-AuthenticodeSignature -FilePath (Join-Path $staging $CatName) -Certificate $cert -HashAlgorithm SHA256
    if (-not $sig.SignerCertificate -or $sig.SignerCertificate.Thumbprint -ne $cert.Thumbprint) {
        throw "Signing the catalog failed: $($sig.Status) $($sig.StatusMessage)"
    }
    Log "Signed $CatName (status before trust: $($sig.Status))"

    # 5. Delete the private key before anything trusts it, so nothing can sign with this certificate again.
    $cer = Join-Path $staging 'signer.cer'
    Export-Certificate -Cert $cert -FilePath $cer -Type CERT | Out-Null
    $thumb = $cert.Thumbprint
    Remove-Item -LiteralPath $certPath -DeleteKey
    if (Test-Path -LiteralPath $certPath) { throw 'Could not delete the signing certificate and its private key.' }
    $certPath = $null
    Log 'Deleted the signing certificate and its private key'

    # 6. Trust the public certificate, machine-wide.
    foreach ($store in 'Root', 'TrustedPublisher') {
        Import-Certificate -FilePath $cer -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null
        $trusted += "Cert:\LocalMachine\$store\$thumb"
        Log "Added public certificate to LocalMachine\$store"
    }

    $check = Get-AuthenticodeSignature (Join-Path $staging $CatName)
    if ($check.Status -ne 'Valid') { throw "Catalog signature is not valid after trusting: $($check.Status) $($check.StatusMessage)" }
    Log 'Catalog signature verifies as Valid'

    # 7. Add to the driver store and install on matching devices.
    $out = & "$env:SystemRoot\System32\pnputil.exe" /add-driver (Join-Path $staging $InfName) /install 2>&1
    $code = $LASTEXITCODE
    $out | ForEach-Object { Log "pnputil: $_" }
    Log "pnputil exit code $code"
    # 3010 = reboot required; 259 = added but no device updated (not plugged in, or a better driver is bound).
    if ($code -notin 0, 3010, 259) { throw "pnputil failed with exit code $code" }
    $trusted = @()  # installed: its signer must stay trusted, whatever fails after this
    if ($code -eq 3010) { Log 'A restart is needed to finish.' }

    foreach ($d in @(Get-PnpDevice -InstanceId $DeviceId -PresentOnly -ErrorAction SilentlyContinue)) {
        $svc = (Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName DEVPKEY_Device_Service -ErrorAction SilentlyContinue).Data
        $prov = (Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName DEVPKEY_Device_DriverProvider -ErrorAction SilentlyContinue).Data
        Log "After install: $($d.InstanceId) service '$svc', provider '$prov'"
    }

    # 8. Frame server: the shared settings copy (see .PARAMETER FrameServer). SIDs, as group names are localized.
    if ($FrameServer) {
        $users = New-Object Security.Principal.SecurityIdentifier 'S-1-5-32-545'
        $local = New-Object Security.Principal.SecurityIdentifier 'S-1-5-19'  # LOCAL SERVICE, explicitly
        $key = 'SOFTWARE\PS3 Eye Camera'  # .NET calls: Set-Acl on registry keys also rewrites who owns them and is refused
        $hklm = [Microsoft.Win32.RegistryKey]::OpenBaseKey('LocalMachine', 'Registry64')
        $hklm.CreateSubKey($key).Close()
        $k = $hklm.OpenSubKey($key, [Microsoft.Win32.RegistryKeyPermissionCheck]::ReadWriteSubTree,
            [Security.AccessControl.RegistryRights]'ReadKey, WriteKey, ChangePermissions')
        $acl = $k.GetAccessControl([Security.AccessControl.AccessControlSections]::Access)
        $acl.AddAccessRule((New-Object Security.AccessControl.RegistryAccessRule $users, 'QueryValues, SetValue, Notify, ReadPermissions', 'Allow'))
        $acl.AddAccessRule((New-Object Security.AccessControl.RegistryAccessRule $local, 'ReadKey', 'Allow'))
        $k.SetAccessControl($acl)
        $own = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Software\PS3 Eye Camera')
        $n = 0
        if ($own) { foreach ($v in $own.GetValueNames()) { if ($v -and $v -notlike 'calibrate*') {
            $k.SetValue($v, $own.GetValue($v), $own.GetValueKind($v)); $n++ } }; $own.Close() }
        $k.Close()
        Log "Shared settings HKLM\$key ready (Users may change values); copied $n values from this user's settings"
        $dir = Join-Path $env:ProgramData 'PS3 Eye Camera\dark'
        # Any user can make these folders, or a link in their place that leads elsewhere: then only the link goes.
        foreach ($p in (Split-Path $dir), $dir) {
            if ((Test-Path -LiteralPath $p) -and (Get-Item -LiteralPath $p -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) { [IO.Directory]::Delete($p); Log "Removed the link $p" }
        }
        New-Item -ItemType Directory -Force $dir | Out-Null
        $acl = (Get-Item $dir).GetAccessControl([Security.AccessControl.AccessControlSections]::Access)
        $inherit = [Security.AccessControl.InheritanceFlags]'ContainerInherit, ObjectInherit'
        $acl.AddAccessRule((New-Object Security.AccessControl.FileSystemAccessRule $users, 'Modify', $inherit, 'None', 'Allow'))
        $acl.AddAccessRule((New-Object Security.AccessControl.FileSystemAccessRule $local, 'ReadAndExecute', $inherit, 'None', 'Allow'))
        (Get-Item $dir).SetAccessControl($acl)
        $dark = @(Get-ChildItem (Join-Path $env:LOCALAPPDATA 'PS3 Eye Camera\dark\*') -Include 'dark5-*.bin', 'bias5-*.bin', 'pixels1-*.bin', 'masked1-*.bin' -ErrorAction SilentlyContinue)
        $dark | Copy-Item -Destination $dir -Force
        Log "Shared dark frames $dir ready (Users may change files); copied $($dark.Count) files"
    }
    # 9. Older packages of ours, and the certificates that then sign nothing any more. Without /force: one still in use stays.
    try {
        foreach ($p in @(Get-WindowsDriver -Online | Where-Object { $_.ProviderName -eq 'CeeJay.dk' -and
                (Split-Path $_.OriginalFileName -Leaf) -in 'ps3eye-winusb.inf', 'ps3eye-frameserver.inf' -and [version]$_.Version -lt $version })) {
            & "$env:SystemRoot\System32\pnputil.exe" /delete-driver $p.Driver 2>&1 | Out-Null
            Log "Older package $($p.Driver) ($($p.Version)): pnputil exit code $LASTEXITCODE"
        }
        $signers = @(Get-ChildItem "$env:SystemRoot\System32\DriverStore\FileRepository\ps3eye-*\*.cat" | ForEach-Object { (Get-AuthenticodeSignature -LiteralPath $_.FullName).SignerCertificate.Thumbprint })
        if ($signers -contains $cert.Thumbprint) {  # else the store could not be read: touch nothing
            foreach ($store in 'Root', 'TrustedPublisher') {
                foreach ($c in @(Get-ChildItem "Cert:\LocalMachine\$store" | Where-Object { $_.Subject -eq $Subject -and $_.Thumbprint -notin $signers })) {
                    Remove-Item -LiteralPath $c.PSPath
                    Log "Removed the unused certificate $($c.Thumbprint) from LocalMachine\$store"
                }
            }
        }
    }
    catch { Log "Cleaning up older packages: $($_.Exception.Message)" }  # the new one works all the same
    Log 'Done.'
    exit $(if ($code -eq 3010) { 3010 } else { 0 })  # 3010: Windows needs a restart
}
catch {
    Log "ERROR: $($_.Exception.Message) $($_.InvocationInfo.PositionMessage)"
    # Undo trust added in this run only (earlier installs' certificates are left alone).
    foreach ($t in $trusted) { if (Test-Path -LiteralPath $t) { Remove-Item -LiteralPath $t; Log "Rolled back $t" } }
    exit 1
}
finally {
    if ($certPath -and (Test-Path -LiteralPath $certPath)) { Remove-Item -LiteralPath $certPath -DeleteKey; Log 'Deleted the signing certificate after failure' }
    if ($staging -and (Test-Path -LiteralPath $staging)) { Remove-Item -LiteralPath $staging -Recurse -Force }
}
