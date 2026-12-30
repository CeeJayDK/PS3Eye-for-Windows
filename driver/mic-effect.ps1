# Sets up the microphone clean-up (ps3eye-mic.dll, one folder up) on every PS3 Eye microphone this PC knows, names them, then restarts
# Windows' sound service so it takes effect: sound stops for a second or two. Needs administrator rights.
#   mic-effect.ps1          set it up (also for a microphone that is new because the camera moved to another USB port)
#   mic-effect.ps1 -Undo    remove it; apps get the four microphones as they are again
param([switch]$Undo)
if ([Environment]::Is64BitOperatingSystem -and -not [Environment]::Is64BitProcess) {  # started by the 32-bit setup
    $fwd = @(); if ($Undo) { $fwd += '-Undo' }
    & "$env:SystemRoot\Sysnative\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath @fwd
    exit $LASTEXITCODE
}
$ErrorActionPreference = 'Stop'
function Log([string]$msg) {
    $line = '{0:yyyy-MM-dd HH:mm:ss}  {1}' -f (Get-Date), $msg
    Write-Host $line
    Add-Content -LiteralPath (Join-Path $PSScriptRoot 'mic-effect.log') -Value $line -Encoding UTF8
}
try {
    $dll = Join-Path (Split-Path $PSScriptRoot) 'ps3eye-mic.dll'
    $regArgs = @('/s'); if ($Undo) { $regArgs += '/u' }
    $p = Start-Process "$env:SystemRoot\System32\regsvr32.exe" ($regArgs + "`"$dll`"") -Wait -PassThru
    $failed = $p.ExitCode -ne 0
    # 5: the DLL refused, usually because another program (such as Equalizer APO) already has an effect on this microphone.
    Log ("{0} {1}: regsvr32 exit code {2}" -f $(if ($Undo) { 'Remove' } else { 'Set up' }), $dll, $p.ExitCode)
    if (-not $Undo) {  # src\names.h
        $n = Start-Process (Join-Path (Split-Path $PSScriptRoot) 'PS3 Eye Camera.exe') '/names' -Wait -PassThru
        Log "Names: exit code $($n.ExitCode)"
    }
    $running = @(Get-Service Audiosrv -DependentServices | Where-Object Status -eq 'Running')
    Restart-Service Audiosrv -Force
    foreach ($s in $running) { try { Start-Service $s.Name } catch { Log "Could not start $($s.Name) again: $($_.Exception.Message)" } }
    Log "Sound service restarted: $((Get-Service Audiosrv).Status)"
    exit [int]$failed
}
catch { Log "ERROR: $($_.Exception.Message)"; exit 1 }
