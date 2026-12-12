#Requires -Version 7.0
# pwsh -NoProfile -File scripts/probes/test_uerl_port_probe.ps1
# No UE installation, checkout mutation, network, runner or third-party framework.
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/run_uerl_port_probe.ps1" -ExpectedSha ('0' * 40)
Initialize-ProbeJob  # Compile the interop declarations even on non-Windows hosts.

$temp = Join-Path ([IO.Path]::GetTempPath()) ("UERL probe " + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $temp | Out-Null
try {
    $path = Join-Path $temp 'run.log'
    $id = '0123456789abcdef0123456789abcdef'
    $prefix = '[2026.12.12-15.45.00:123][  2]LogTemp: Display: UERLPortProbe'
    $pass = "$prefix PASS context=CookedGame id=$id runtime=NNERuntimeORTCpu"
    $success = 'LogAutomationController: Display: Test Completed. Result={Success} Name={PortProbe} Path={UERL.Unit.Policy.PortProbe}'
    $failure = 'Test Completed. Result={Fail} Name={Unexpected} Path={UERL.Unit.Policy.PortProbe.Other}'
    $terminal = '**** TEST COMPLETE. EXIT CODE: 0 ****'
    $timing = '0.010/0.005/0.020'
    $rows = foreach ($layout in 'legacy', 'packed', 'stateless', 'split') {
        foreach ($mode in 'replay', 'feedback') {
            "$prefix $layout $mode n=64 max_abs action=1e-6 targets=0 state=0"
        }
        "$prefix $layout build_ms=0.010 acquire_ms=0.123 first/p50/p95_us pack=$timing infer=$timing apply_sink=$timing"
    }
    # A controller replay is not an extra original LogTemp record.
    $valid = ($rows + $pass + $success + "LogAutomationController: Display: $pass" + $terminal) -join [Environment]::NewLine
    [IO.File]::WriteAllText($path, $valid)
    $gameRows = @(Assert-ProbeLog $path 'CookedGame' $id)
    $editor = $valid.Replace("context=CookedGame id=$id", 'context=Editor id=').Replace(
        $terminal, "LogAutomationCommandLine: Display: $terminal")
    [IO.File]::WriteAllText($path, $editor)
    $timings = [Collections.Generic.List[object]]::new()
    $timings.AddRange(@(Assert-ProbeLog $path 'Editor' ''))
    $timings.AddRange($gameRows)
    $encoded = @{ timings = $timings.ToArray() } | ConvertTo-Json -Depth 5
    $decoded = ($encoded | ConvertFrom-Json).timings
    $layouts = 'legacy', 'packed', 'stateless', 'split'
    if ($decoded.Count -ne 8) { throw 'Wrong timing row count.' }
    foreach ($i in 0..7) {
        $row = $decoded[$i]
        $run = if ($i -lt 4) { 'editor' } else { 'game' }
        if ($row.run -cne $run -or $row.layout -cne $layouts[$i % 4] -or
            $row.acquire_ms -isnot [double] -or $row.acquire_ms -ne 0.123 -or $row.build_ms -ne 0.010) {
            throw 'Wrong timing metadata.'
        }
        foreach ($phase in 'pack_us', 'infer_us', 'apply_sink_us') {
            if ($row.$phase.Count -ne 3 -or $row.$phase[0] -ne 0.010 -or
                $row.$phase[1] -ne 0.005 -or $row.$phase[2] -ne 0.020) { throw 'Bad phase timing.' }
        }
    }

    $invalid = [ordered]@{
        extraFailure = $valid + [Environment]::NewLine + $failure
        missingTerminal = $valid.Replace($terminal, '')
        exitOne = $valid.Replace('EXIT CODE: 0', 'EXIT CODE: 1')
        contradictoryExit = $valid + [Environment]::NewLine + $terminal.Replace('0', '1')
        duplicateExit = $valid + [Environment]::NewLine + $terminal
        badCase = $valid.Replace('TEST COMPLETE', 'test complete')
        badResult = $valid.Replace('Success', 'success')
        duplicateResult = $valid + [Environment]::NewLine + $success
        wrongPath = $valid.Replace('PortProbe}', 'PortProbe.Other}')
        wrongContext = $valid.Replace('CookedGame', 'Editor')
        wrongId = $valid.Replace($id, ('a' * 32))
        wrongRuntime = $valid.Replace('NNERuntimeORTCpu', 'NNERuntimeORTCpuExtra')
        missingPass = $valid.Replace($pass, '')
        duplicatePass = $valid.Replace($success, $pass + [Environment]::NewLine + $success)
        missingLayout = $valid.Replace($rows[0], '')
        duplicateLayout = $valid.Replace($rows[1], $rows[0])
        upperLayout = $valid.Replace('packed', 'Packed')
        badCount = $valid.Replace('n=64', 'n=640')
        badTime = $valid.Replace('build_ms=0.010', 'build_ms=bogus')
        badAcquire = $valid.Replace('acquire_ms=0.123', 'acquire_ms=360000.001')
        badBound = $valid.Replace('0.020', '360000000.001')
        badPrefix = $valid.Replace('LogTemp: Display:', 'LogAutomationController: Display:')
        reversedRanks = $valid.Replace($timing, '0.001/0.010/0.005')
        badUnit = $valid.Replace('0.020', '0.020ms')
        badMetric = $valid.Replace('1e-6', 'nan')
        underflow = $valid.Replace('1e-6', '1e-999')
        outsideTolerance = $valid.Replace('1e-6', '0.0001')
        negative = $valid.Replace('1e-6', '-1e-6')
    }
    foreach ($case in $invalid.GetEnumerator()) {
        if ($case.Value -ceq $valid) { throw "Broken regression case: $($case.Key)" }
        [IO.File]::WriteAllText($path, $case.Value)
        $accepted = $false
        try { $null = Assert-ProbeLog $path 'CookedGame' $id; $accepted = $true } catch { }
        if ($accepted) { throw "Incorrectly accepted $($case.Key)" }
    }
    Write-Host "PASS: 2 legal logs, 8 timing rows and $($invalid.Count) rejected log mutations."

    $shell = Join-Path $PSHOME $(if ($IsWindows) { 'pwsh.exe' } else { 'pwsh' })
    $child = Join-Path $temp 'stage fixture.ps1'
    @'
param($Mode)
if ($Mode -eq 'echo') { Write-Output $args[0]; exit 0 }
if ($Mode -eq 'fail') { exit 17 }
[IO.File]::WriteAllText("$PSScriptRoot/started", 'starting controlled sleep')
Start-Sleep -Seconds 7
[IO.File]::WriteAllText("$PSScriptRoot/leaked", 'survived the deadline')
'@ | Set-Content -LiteralPath $child

    $options = @('-NoProfile', '-NonInteractive', '-File', $child)
    $literal = '-ExecCmds=Automation RunTests UERL.Unit.Policy.PortProbe;Quit'
    Invoke-BoundedProcess $shell ($options + @('echo', $literal)) $path 15
    if ((Get-Content -LiteralPath $path -Raw).Trim() -cne $literal) { throw 'Lost a literal argument.' }
    try {
        Invoke-BoundedProcess $shell ($options + 'fail') $path 15
        throw 'Accepted nonzero process exit.'
    } catch { if ($_.Exception.Message -cne 'Stage exited 17.') { throw } }
    $clock = [Diagnostics.Stopwatch]::StartNew()
    try {
        Invoke-BoundedProcess $shell ($options + 'sleep') $path 4
        throw 'Accepted a timed-out child.'
    } catch { if ($_.Exception.Message -cne 'Stage exceeded 4 seconds.') { throw } }
    if ($clock.Elapsed.TotalSeconds -gt 10 -or -not (Test-Path -LiteralPath "$temp/started")) {
        throw 'Deadline test was not bounded or never started.'
    }
    Start-Sleep -Seconds 8
    if (Test-Path -LiteralPath "$temp/leaked") { throw 'Timed-out descendant escaped cleanup.' }
    Write-Host "PASS: literal argument, nonzero exit and descendant timeout (Windows job: $IsWindows)."
} finally {
    [IO.Directory]::Delete($temp, $true)
}
