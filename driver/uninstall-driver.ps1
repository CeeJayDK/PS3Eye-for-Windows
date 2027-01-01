<#
.SYNOPSIS
  Removes the PS3 Eye WinUSB driver package installed by install-driver.ps1 and its certificates.
.DESCRIPTION
  Run elevated. Deletes every driver-store package whose original INF name is ps3eye-winusb.inf and
  provider is CeeJay.dk (pnputil /delete-driver /uninstall), then removes certificates with our
  subject from LocalMachine Root and TrustedPublisher. Logged to uninstall-driver.log next to this
  script. Exit code 0 = success (also when nothing was installed), 3010 = the same, but
  Windows needs a restart, 1 = failure.
#>

if ([Environment]::Is64BitOperatingSystem -and -not [Environment]::Is64BitProcess) {
    & "$env:SystemRoot\Sysnative\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath
    exit $LASTEXITCODE
}

$ErrorActionPreference = 'Stop'
$Subject = 'CN=CeeJay.dk PS3 Eye driver (local)'
$LogFile = Join-Path $PSScriptRoot 'uninstall-driver.log'

function Log([string]$msg) {
    $line = '{0:yyyy-MM-dd HH:mm:ss}  {1}' -f (Get-Date), $msg
    Write-Host $line
    Add-Content -LiteralPath $LogFile -Value $line -Encoding UTF8
}

try {
    Log 'uninstall-driver.ps1 started'
    $admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    if (-not $admin) { throw 'This script must run elevated (as administrator).' }

    # Get-WindowsDriver is locale-independent, unlike pnputil /enum-drivers text.
    $pkgs = @(Get-WindowsDriver -Online | Where-Object {
        (Split-Path $_.OriginalFileName -Leaf) -in 'ps3eye-winusb.inf', 'ps3eye-frameserver.inf' -and $_.ProviderName -eq 'CeeJay.dk' })
    if (-not $pkgs) { Log 'No ps3eye-winusb.inf or ps3eye-frameserver.inf package in the driver store.' }
    $restart = $false
    foreach ($p in $pkgs) {
        $out = & "$env:SystemRoot\System32\pnputil.exe" /delete-driver $p.Driver /uninstall 2>&1
        $code = $LASTEXITCODE
        $out | ForEach-Object { Log "pnputil: $_" }
        Log "pnputil /delete-driver $($p.Driver) exit code $code"
        if ($code -notin 0, 3010) { throw "Could not remove $($p.Driver) (exit code $code)" }
        if ($code -eq 3010) { $restart = $true }
    }

    # The frame server package's COM registration (AddReg is not undone when a package is removed).
    $clsid = 'Registry::HKEY_LOCAL_MACHINE\SOFTWARE\Classes\CLSID\{6E2A4C63-7F3B-4E0B-9B52-3D0C2E5A9E01}'
    if (Test-Path -LiteralPath $clsid) { Remove-Item -LiteralPath $clsid -Recurse; Log 'Removed the media source COM registration' }

    # The shared settings copy made by install-driver.ps1 -FrameServer (each user's own settings stay in HKCU).
    foreach ($p in 'HKLM:\SOFTWARE\PS3 Eye Camera', (Join-Path $env:ProgramData 'PS3 Eye Camera')) {
        if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Recurse; Log "Removed $p" }
    }

    foreach ($store in 'Root', 'TrustedPublisher') {
        foreach ($c in @(Get-ChildItem "Cert:\LocalMachine\$store" | Where-Object Subject -eq $Subject)) {
            Remove-Item -LiteralPath $c.PSPath
            Log "Removed certificate $($c.Thumbprint) from LocalMachine\$store"
        }
    }
    Log 'Done.'
    exit $(if ($restart) { 3010 } else { 0 })
}
catch {
    Log "ERROR: $($_.Exception.Message)"
    exit 1
}
