# Frees the microphone of every PS3 Eye that Windows could not start (Code 10), and of the cameras named, without unplugging. Needs
# administrator rights; the settings app's "Fix the microphone" runs it.
#   fix-mic.ps1 [-Silent "6&1a2b3c4&1&0000,..."]
# -Silent: cameras whose sound stands still. The app has told their chip to restart when USB wakes it (Camera::restartOnWake). Off in
# Windows, a camera sleeps after a moment; on again, it wakes. Code 10 comes by chance at about every second start, so: again until it is gone.
# Then, on 64-bit Windows, mic-effect.ps1 if a microphone is new to Windows, as one is that never started in its USB port before.
# Exit code 0: all microphones started; 1: not all, or none found (see fix-mic.log).
param([string]$Silent = '')
$ErrorActionPreference = 'Stop'
function Log([string]$msg) {
    $line = '{0:yyyy-MM-dd HH:mm:ss}  {1}' -f (Get-Date), $msg
    Write-Host $line
    Add-Content -LiteralPath (Join-Path $PSScriptRoot 'fix-mic.log') -Value $line -Encoding UTF8
}
function Get-Parts([string]$id) { @((Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_Children -ErrorAction SilentlyContinue).Data | Where-Object { $_ }) }
function Get-State([string]$id) {
    $c = Get-PnpDevice -InstanceId $id -ErrorAction SilentlyContinue
    if ("$($c.Problem)" -ne 'CM_PROB_NONE') { return "camera $($c.Problem)" }
    $m = Get-Parts $id | Where-Object { $_ -like '*&MI_01\*' } | Select-Object -First 1
    if (-not $m) { return 'no microphone' }
    $p = "$((Get-PnpDevice -InstanceId $m -ErrorAction SilentlyContinue).Problem)"
    if ($p -eq 'CM_PROB_DISABLED') { Enable-PnpDevice -InstanceId $m -Confirm:$false -ErrorAction SilentlyContinue }
    if ($p -ne 'CM_PROB_NONE') { return "microphone $p" }
    'ok'
}
# A working PS3 Eye microphone without our clean-up (as micEffectOn in src\app.cpp)?
function Test-NewMic {
    foreach ($e in Get-ChildItem 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\MMDevices\Audio\Capture') {
        if ($e.GetValue('DeviceState') -ne 1) { continue }
        $path = (Get-Item -LiteralPath "$($e.PSPath)\Properties" -ErrorAction SilentlyContinue)
        if (-not $path -or "$($path.GetValue('{b3f8fa53-0004-438e-9003-51a46e139bfc},2'))" -notlike '*VID_1415&PID_2000*') { continue }
        $fx = Get-Item -LiteralPath "$($e.PSPath)\FxProperties" -ErrorAction SilentlyContinue
        if (-not $fx -or "$($fx.GetValue('{D04E05A6-594B-4FB6-A80D-01AF5EED7D1D},6'))" -ne '{6E2A4C64-7F3B-4E0B-9B52-3D0C2E5A9E01}') { return $true }
    }
    $false
}
try {
    $names = @($Silent -split ',' | Where-Object { $_ })
    $all = @(Get-PnpDevice -PresentOnly | Where-Object InstanceId -like 'USB\VID_1415&PID_2000\*')
    if (-not $all.Count) { Log 'No PS3 Eye found'; exit 1 }
    $left = 0
    foreach ($d in $all) {
        $id = $d.InstanceId
        $stuck = @(Get-Parts $id | Where-Object { ($_ -split '\\')[-1] -in $names }).Count -gt 0
        $was = $state = Get-State $id
        for ($i = 0; $i -lt 10 -and ($stuck -or $state -ne 'ok'); $i++) {
            try {
                Disable-PnpDevice -InstanceId $id -Confirm:$false
                Start-Sleep -Milliseconds $(if ($stuck) { 3000 } else { 500 })
                $stuck = $false
            } catch { Log "$id could not be switched off: $($_.Exception.Message)" }  # an app has it open
            finally { Enable-PnpDevice -InstanceId $id -Confirm:$false -ErrorAction SilentlyContinue }
            Start-Sleep 1
            $state = Get-State $id
        }
        Log "$id was: $was$(if ($names.Count) { ', silent: ' + $Silent }); now: $state$(if ($stuck) { ', not restarted' }), $i times off and on"
        if ($stuck -or $state -ne 'ok') { $left++ }
    }
    if ([Environment]::Is64BitProcess) {
        for ($i = 0; $i -lt 5 -and -not (Test-NewMic); $i++) { Start-Sleep 1 }  # Windows makes it a moment after the camera
        if (Test-NewMic) {
            & (Join-Path $PSScriptRoot 'mic-effect.ps1')
            Log "A microphone is new to Windows: clean-up set up, exit code $LASTEXITCODE"
        }
    }
    exit [int]($left -gt 0)
}
catch { Log "ERROR: $($_.Exception.Message)"; exit 1 }
