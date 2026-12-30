# Lets every PS3 Eye on this PC sleep on USB while no program uses its camera or microphone; the next program that opens it wakes it.
# This saves power; its blue light stays on. Needs administrator rights. It takes effect when the cameras are unplugged and plugged in again:
# restarting them from here left a microphone without sound.
#   usb-sleep.ps1         on: sets the idle time of both parts of each camera, and "USB selective suspend" in the power plan in use
#   usb-sleep.ps1 -Off    everything as it was before
# Windows keeps this per USB port: a camera moved to another port needs it again. Exit code 0: done; 1: see usb-sleep.log.
param([switch]$Off)
if ([Environment]::Is64BitOperatingSystem -and -not [Environment]::Is64BitProcess) {  # started by the 32-bit setup
    $fwd = @(); if ($Off) { $fwd += '-Off' }
    & "$env:SystemRoot\Sysnative\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath @fwd
    exit $LASTEXITCODE
}
$ErrorActionPreference = 'Stop'
function Log([string]$msg) {
    $line = '{0:yyyy-MM-dd HH:mm:ss}  {1}' -f (Get-Date), $msg
    Write-Host $line
    Add-Content -LiteralPath (Join-Path $PSScriptRoot 'usb-sleep.log') -Value $line -Encoding UTF8
}
$plan = [regex]::Match((powercfg /getactivescheme), '[0-9a-f-]{36}').Value
$usb = '2a737441-1930-4402-8d77-b2bebba308a3', '48e6b7a6-50f5-4782-a5d4-53bb8f07e226'
$ours = 'HKLM:\SOFTWARE\PS3 Eye Camera USB sleep'  # the plan's own value, to put back
function Get-Plan([string]$p) { [Convert]::ToInt32([regex]::Matches((powercfg /query $p $usb[0] $usb[1] | Out-String), '0x[0-9a-f]{8}')[0].Value, 16) }
function Set-Plan([string]$p, [int]$v) { powercfg /setacvalueindex $p $usb[0] $usb[1] $v; powercfg /setactive $plan }
try {
    # The camera cannot wake the PC, so Windows must not ask for that (DeviceIdleIgnoreWakeEnable).
    $video = @{ DeviceIdleEnabled = 1; DefaultIdleState = 1; DefaultIdleTimeout = 5000; DeviceIdleIgnoreWakeEnable = 1 }
    $sound = @{ ConservationIdleTime = 5; PerformanceIdleTime = 5; IdlePowerState = 3 }  # seconds, seconds, D3
    $all = @(Get-PnpDevice | Where-Object InstanceId -like 'USB\VID_1415&PID_2000&MI_0?\*')  # unplugged ones too: they keep their settings
    foreach ($d in $all) {
        $id = $d.InstanceId
        if ($id -like '*&MI_00\*') {
            $key = "HKLM:\SYSTEM\CurrentControlSet\Enum\$id\Device Parameters"
            if (-not (Test-Path $key)) { continue }
            foreach ($n in $video.Keys) {
                if ($Off) { Remove-ItemProperty $key $n -ErrorAction SilentlyContinue }
                else { New-ItemProperty $key $n -Value $video[$n] -PropertyType DWord -Force | Out-Null }
            }
        } else {
            $drv = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_Driver).Data
            if (-not $drv) { continue }
            $key = "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$drv\PowerSettings"
            if ($Off) { Remove-Item $key -Recurse -ErrorAction SilentlyContinue; continue }
            New-Item $key -Force | Out-Null
            foreach ($n in $sound.Keys) { New-ItemProperty $key $n -Value ([byte[]]($sound[$n], 0, 0, 0)) -PropertyType Binary -Force | Out-Null }
        }
    }
    if ($Off) {
        if (Test-Path $ours) {
            $k = Get-Item $ours
            foreach ($p in $k.GetValueNames()) { Set-Plan $p $k.GetValue($p) }
            Remove-Item $ours -Recurse
        }
    } elseif ((Get-Plan $plan) -ne 1) {
        New-Item $ours -Force | Out-Null
        New-ItemProperty $ours $plan -Value (Get-Plan $plan) -PropertyType DWord -Force | Out-Null
        Set-Plan $plan 1
    }
    Log ("USB sleep {0}: {1} camera parts, power plan's USB sleep now {2}; takes effect after replugging" -f $(if ($Off) { 'off' } else { 'on' }), $all.Count, (Get-Plan $plan))
    exit 0
}
catch { Log "ERROR: $($_.Exception.Message)"; exit 1 }
