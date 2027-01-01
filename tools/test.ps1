# Runs every test that needs no camera, side by side, and lists how each one went: "build.cmd test", after "build.cmd next".
# Exit code: how many failed. What they printed is in build\test\.
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Set-Location $root
New-Item -ItemType Directory -Force build\test | Out-Null
cmd /c 'tools\paneltest\build.cmd > build\test\paneltest-build.txt 2>&1'
if ($LASTEXITCODE) { 'FAILED: building paneltest, see build\test\paneltest-build.txt'; exit 1 }
$tests = foreach ($a in 'x64', 'x86') {
    "$a\eyetest selftest 1", "$a\eyetest selftest 2", "$a\mftest buffers"  # the picture, the settings and their files; the frames lent to Media Foundation
}
$tests += 'x64\micapotest', 'paneltest\paneltest'  # the microphone effect; the settings window
$running = foreach ($t in $tests) {
    $exe, $rest = $t -split ' ', 2
    $out = 'build\test\' + ($t -replace '[\\ ]', '-')
    $how = @{ FilePath = "$root\build\$exe.exe"; PassThru = $true; NoNewWindow = $true; RedirectStandardOutput = "$out.txt"; RedirectStandardError = "$out.err.txt" }
    if ($rest) { $how.ArgumentList = $rest }
    try { $p = Start-Process @how -ErrorAction Stop; $null = $p.Handle } catch { $p = $null }  # without asking for Handle now, ExitCode stays empty
    [pscustomobject]@{ Name = $t; Process = $p; Out = "$out.txt" }
}
$failed = 0
foreach ($r in $running) {
    if ($r.Process) { $r.Process.WaitForExit() }
    if ($r.Process -and $r.Process.ExitCode -eq 0) { "ok      $($r.Name)"; continue }
    $failed++
    "FAILED  $($r.Name): " + $(if ($r.Process) { "exit code $($r.Process.ExitCode), see $($r.Out)" } else { 'could not start; build it first' })
}
"$($tests.Count - $failed) of $($tests.Count) passed"
exit $failed
