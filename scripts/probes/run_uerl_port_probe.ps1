#Requires -Version 7.0
<#
.SYNOPSIS
Run the opt-in PR01 Gate A probe in UE 5.8 Editor and a freshly packaged Win64 Game.
.EXAMPLE
# From a reviewed, clean, LFS-hydrated checkout with UE_ROOT set, pass the reviewed full SHA:
pwsh -NoProfile -File scripts/probes/run_uerl_port_probe.ps1 -ExpectedSha <40-hex-commit>

.DESCRIPTION
Not a workflow or a release gate. The ordinary Editor UERL.Unit owner uses transient
assets. This command builds a disposable consumer with the host's minimal C++ module
and only the UERLEngine project plugin (no UERLTraining source or binary). It saves
four unique packages, cooks and stages them, then launches the inner Game executable,
not UnrealEditor -game. Only the golden JSON is copied beside that executable.
The synthetic legacy asset has no target mesh: it tests #214 model loading and the
VM, not deployment or a physics drive.

Deadlines: 15 min Editor build, 30 min Game build/cook/stage, 6 min per automation run.
Nonzero exit, timeout, missing/duplicate test, missing model/fixture or trace, and any
failed parity comparison stop the run. Keep .scratch/port-probe/<id> private, including
archive, traces, and logs. Only -SummaryPath <new.json> is suitable for CI publication.
Only untraced timings are exported. acquire_ms includes asset I/O and import/load;
build_ms starts afterwards. Replay step 0 is first call; all 64 feedback steps give
p50/p95. *_us is [first, p50, p95]. Pack starts at an existing raw row; apply_sink
ends at in-memory acceptance. Allocation review is separate: open
*.utrace in Memory Insights, filter by the UERLPortProbe layout/pass bookmarks and
UERLPortProbe_{Acquire,Build,Pack,Infer,Apply} scopes. Report allocation counts
and bytes for UERL-owned code separately from total UE-visible scope allocations.
Memory Insights may not see every native ORT allocation.
An existing trace is not proof of zero allocations or a performance pass.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^[0-9a-fA-F]{40}$')][string]$ExpectedSha,
    [ValidatePattern('\.json$')][string]$SummaryPath
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Assert-ProbeLog([string]$Log, [string]$Context, [string]$AssetId) {
    # Read original log categories only: the controller may echo LogTemp events.
    $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    $durations = @{}
    $success = $finished = $false
    $layout = '(legacy|packed|stateless|split)'
    $errorValue = '((?:0|[1-9])(?:\.[0-9]{1,20})?(?:e-[0-9]{1,3})?)'
    $duration = '(?:0|[1-9][0-9]{0,8})\.[0-9]{3}'
    $triple = "($duration/$duration/$duration)"
    $sample = "^$layout (replay|feedback) n=64 max_abs action=$errorValue targets=$errorValue state=$errorValue\z"
    $timing = "^$layout build_ms=($duration) acquire_ms=($duration) first/p50/p95_us pack=$triple infer=$triple apply_sink=$triple\z"
    $pass = "PASS context=$Context id=$AssetId runtime=NNERuntimeORTCpu"
    $culture = [Globalization.CultureInfo]::InvariantCulture
    foreach ($line in [IO.File]::ReadLines($Log)) {
        $message = $line -creplace '^(?:\[[^\]]{0,64}\]){1,3}', ''
        if ($message -match 'Test Completed\.') {
            if ($success -or $seen.Count -ne 13 -or $message -cnotmatch (
                '^(?:LogAutomationController: (?:Display: )?)?Test Completed\. Result=\{Success\} ' +
                'Name=\{(?:UERL\.Unit\.Policy\.)?PortProbe\} Path=\{UERL\.Unit\.Policy\.PortProbe\}\z')) {
                throw 'Unexpected, duplicate, incomplete or failed automation result.'
            }
            $success = $true
        } elseif ($message -match 'TEST COMPLETE\.') {
            if (-not $success -or $finished -or $message -cnotmatch (
                '^(?:LogAutomation(?:CommandLine|Controller): (?:Display: )?)?\*{4} TEST COMPLETE\. EXIT CODE: 0 \*{4}\z')) {
                throw 'Invalid automation exit marker.'
            }
            $finished = $true
        } elseif ($message -match '^LogTemp: (?:\w+: )?UERLPortProbe\b') {
            if ($success -or $message -cnotmatch '^LogTemp: Display: UERLPortProbe (.+)\z') {
                throw 'Unexpected probe log record.'
            }
            $payload = $Matches[1]
            if ($payload.Equals($pass, [StringComparison]::Ordinal)) {
                $key = 'PASS'
            } elseif ($payload -cmatch $sample) {
                $key = "$($Matches[1]) $($Matches[2])"
                foreach ($index in 3..5) {
                    $value = [double]::Parse($Matches[$index], $culture)
                    if ($value -ge 1e-4 -or ($value -eq 0 -and $Matches[$index] -cne '0') -or
                        ($Matches[1] -ceq 'stateless' -and $index -eq 5 -and $value -ne 0)) {
                        throw 'Out-of-range parity metric.'
                    }
                }
            } elseif ($payload -cmatch $timing) {
                $key = "$($Matches[1]) build"
                $row = [ordered]@{
                    run = if ($Context -ceq 'Editor') { 'editor' } else { 'game' }
                    layout = $Matches[1]
                    acquire_ms = [double]::Parse($Matches[3], $culture)
                    build_ms = [double]::Parse($Matches[2], $culture)
                }
                if ($row.acquire_ms -gt 360000 -or $row.build_ms -gt 360000) { throw 'Invalid build/acquire time.' }
                $index = 4
                foreach ($phase in 'pack_us', 'infer_us', 'apply_sink_us') {
                    $times = foreach ($number in $Matches[$index].Split('/')) { [double]::Parse($number, $culture) }
                    if ($times[1] -gt $times[2] -or ($times -gt 360000000)) { throw 'Invalid timing triple.' }
                    $row[$phase] = $times
                    $index++
                }
                $durations[$row.layout] = $row
            } else {
                throw 'Malformed or unexpected probe marker.'
            }
            if (-not $seen.Add($key)) { throw 'Duplicate probe marker.' }
        }
    }
    # 4 layouts x (replay, feedback, build) + one PASS, then one result and one terminal.
    if (-not $finished) { throw 'Missing automation exit marker.' }
    foreach ($name in 'legacy', 'packed', 'stateless', 'split') { $durations[$name] }
}

# On Win64 keep the private job handle in the supervisor only. Closing it also
# cleans descendants that outlive Build.bat, UAT or a GUI/console launcher.
function Initialize-ProbeJob {
    if ('UERLProbeJob' -as [type]) { return }
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

public static class UERLProbeJob {
    [StructLayout(LayoutKind.Sequential)]
    struct ExtendedLimits {
        public long ProcessTime, JobTime;
        public uint Flags;
        public UIntPtr Minimum, Maximum;
        public uint Active;
        public UIntPtr Affinity;
        public uint Priority, Scheduling;
        public ulong Read, Write, Other, ReadBytes, WriteBytes, OtherBytes;
        public UIntPtr ProcessMemory, JobMemory, ProcessPeak, JobPeak;
    }
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern SafeFileHandle CreateJobObjectW(IntPtr security, IntPtr name);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool SetInformationJobObject(SafeFileHandle job, int kind, ref ExtendedLimits info, int size);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool AssignProcessToJobObject(SafeFileHandle job, SafeProcessHandle process);

    public static SafeFileHandle Own(SafeProcessHandle process) {
        var job = CreateJobObjectW(IntPtr.Zero, IntPtr.Zero);
        var limits = new ExtendedLimits { Flags = 0x2000 }; // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        if (job.IsInvalid || !SetInformationJobObject(job, 9, ref limits, Marshal.SizeOf<ExtendedLimits>())
            || !AssignProcessToJobObject(job, process)) {
            int error = Marshal.GetLastWin32Error();
            job.Dispose();
            throw new System.ComponentModel.Win32Exception(error);
        }
        return job;
    }
}
'@
}

function Invoke-BoundedProcess(
    [string]$Exe, [string[]]$Options, [string]$Log, [ValidateRange(1,1800)][int]$Seconds
) {
    # The child waits for ownership before launching anything. The pipeline waits
    # for GUI executables too. Draining inherited pipes happens *inside* the deadline;
    # the supervisor never waits for stdout/stderr after the lead process exits.
    if ($IsWindows) { Initialize-ProbeJob }
    $shell = if ($IsWindows) { 'pwsh.exe' } else { 'pwsh' }
    $start = [Diagnostics.ProcessStartInfo]::new((Join-Path $PSHOME $shell))
    $start.UseShellExecute = $false
    $start.RedirectStandardInput = $true
    $start.StandardInputEncoding = [Text.UTF8Encoding]::new($false)
    $start.WorkingDirectory = Split-Path -Parent $Exe
    $start.Environment['UERL_PROBE_STAGE'] = @{ exe = $Exe; argv = $Options; log = $Log } | ConvertTo-Json -Compress
    foreach ($option in '-NoProfile', '-NoLogo', '-NonInteractive', '-Command') { $start.ArgumentList.Add($option) }
    $start.ArgumentList.Add({
        $ErrorActionPreference = 'Stop'
        if ([Console]::ReadLine() -cne 'run') { exit 1 }
        $stage = $env:UERL_PROBE_STAGE | ConvertFrom-Json
        $env:UERL_PROBE_STAGE = $null
        $argv = [string[]]$stage.argv
        & $stage.exe @argv 2>&1 | Out-File -LiteralPath $stage.log -Encoding utf8
        exit $LASTEXITCODE
    }.ToString())

    $job = $null
    $process = [Diagnostics.Process]::Start($start)
    try {
        if ($IsWindows) { $job = [UERLProbeJob]::Own($process.SafeHandle) }
        $process.StandardInput.WriteLine('run')
        $process.StandardInput.Close()
        if (-not $process.WaitForExit($Seconds * 1000)) { throw "Stage exceeded $Seconds seconds." }
        if ($process.ExitCode -ne 0) { throw "Stage exited $($process.ExitCode)." }
    } finally {
        try {
            if ($job) { $job.Dispose() }
            elseif (-not $process.HasExited) { $process.Kill($true) }
            if (-not $process.WaitForExit(5000)) { throw 'Stage process did not exit after cleanup.' }
        } finally { $process.Dispose() }
    }
}

# Dot-sourcing is for test_uerl_port_probe.ps1 only: expose the exact parser and
# process supervisor without building any consumer, writing a summary or using UE.
if ($MyInvocation.InvocationName -eq '.') { return }

if ($SummaryPath -and (Test-Path -LiteralPath $SummaryPath)) { throw 'SummaryPath must be new.' }
if (-not $IsWindows -or -not [Environment]::Is64BitProcess -or -not $env:UE_ROOT) { throw 'Requires Win64 and UE_ROOT.' }

$root = (Resolve-Path "$PSScriptRoot/../..").Path
$engine = Join-Path $env:UE_ROOT 'Engine'
$version = Get-Content -LiteralPath "$engine/Build/Build.version" -Raw | ConvertFrom-Json
if ($version.MajorVersion -ne 5 -or $version.MinorVersion -ne 8) { throw 'Requires UE 5.8.' }
$sha = git -C $root rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $sha -ne $ExpectedSha) { throw "Wrong checkout: $sha" }
$changes = git -C $root status --porcelain
if ($LASTEXITCODE -ne 0 -or $changes) { throw 'Requires a clean, reviewed checkout.' }
$lfs = git -C $root lfs ls-files
if ($LASTEXITCODE -ne 0 -or -not $lfs -or ($lfs -match '^[a-f0-9]+ - ')) { throw 'Run git lfs pull first.' }

$id = [guid]::NewGuid().ToString('N')
$out = Join-Path $root ".scratch/port-probe/$id"
$cookDir = Join-Path $out "engine/Content/UERLPortProbe_$id"
$project = Join-Path $out 'engine/UERLHost.uproject'
$editor = Join-Path $engine 'Binaries/Win64/UnrealEditor-Cmd.exe'
$cases = Join-Path $root 'tests/parity/cases/uerl'
$fixtures = 'legacy.uerlpol', 'packed.onnx', 'stateless.onnx', 'split.onnx', 'probe.expected.json' |
    ForEach-Object { Join-Path $cases $_ }
New-Item -ItemType Directory -Path $out | Out-Null
Write-Host "Private Gate A evidence: .scratch/port-probe/$id"
$sources = Get-FileHash -LiteralPath ($fixtures + "$root/uv.lock") -Algorithm SHA256
@{
    sha = $sha; id = $id; engine = $version
    sources = $sources
} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath "$out/inputs.json"

# Never compile against the original project's plugin set, cached binaries or worker.
# Copy tracked files individually so even an ignored Intermediate/ tree cannot leak in.
$source = git -C $root ls-files -- engine/Source engine/Plugins/UERLEngine
if ($LASTEXITCODE -ne 0 -or -not $source) { throw 'Missing tracked consumer sources.' }
foreach ($path in $source) {
    $dest = Join-Path $out $path
    [void][System.IO.Directory]::CreateDirectory((Split-Path -Parent $dest))
    Copy-Item -LiteralPath (Join-Path $root $path) -Destination $dest
}
$descriptor = Get-Content -LiteralPath "$root/engine/UERLHost.uproject" -Raw | ConvertFrom-Json
$descriptor.Description = 'Isolated UERL Gate A consumer'
$descriptor.Plugins = @(
    @{Name = 'UERLEngine'; Enabled = $true}
    @{Name = 'NNERuntimeORT'; Enabled = $true}
    @{Name = 'UERLTraining'; Enabled = $false}
)
$descriptor | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $project
New-Item -ItemType Directory -Path "$out/engine/Config", "$out/engine/Content", "$out/tests/parity/cases/uerl" | Out-Null
$snapshot = "$out/tests/parity/cases/uerl"
foreach ($file in $sources) {
    $name = Split-Path -Leaf $file.Path
    if ($name -eq 'uv.lock') { continue }
    Copy-Item -LiteralPath $file.Path -Destination $snapshot
    if ((Get-FileHash -LiteralPath "$snapshot/$name").Hash -ne $file.Hash) { throw 'Fixture changed during copy.' }
    if ($name -eq 'probe.expected.json') { $goldenHash = $file.Hash }
}
@"
[/Script/UnrealEd.ProjectPackagingSettings]
+DirectoriesToAlwaysCook=(Path="/Game/UERLPortProbe_$id")
"@ | Set-Content -LiteralPath "$out/engine/Config/DefaultGame.ini"
@'
[/Script/EngineSettings.GameMapsSettings]
GameDefaultMap=/Engine/Maps/Entry
EditorStartupMap=/Engine/Maps/Entry

[/Script/Engine.PhysicsSettings]
bTickPhysicsAsync=False
bSubstepping=True
bSubsteppingAsync=False
MaxSubstepDeltaTime=0.005
MaxSubsteps=7
MaxPhysicsDeltaTime=0.033333
'@ | Set-Content -LiteralPath "$out/engine/Config/DefaultEngine.ini"
$verified = [System.Collections.Generic.List[string]]::new()
$timings = [System.Collections.Generic.List[object]]::new()

function Invoke-Probe([string]$Exe, [string]$Label, [string]$Context, [string]$AssetId, [bool]$Trace) {
    $log = Join-Path $out "$Label.log"
    $traceFile = Join-Path $out "$Label.utrace"
    $options = @('/Engine/Maps/Entry', '-unattended', '-nullrhi', '-nosound', '-NoSplash',
                 '-notraceserver', "-abslog=$log", '-ExecCmds=Automation RunTests UERL.Unit.Policy.PortProbe;Quit')
    if ($Context -eq 'Editor') { $options = @($project) + $options }
    if ($AssetId) { $options += "-UERLPortProbeId=$AssetId" }
    if ($Trace) {
        $options += '-trace=default,memory,bookmark,cpu', "-tracefile=$traceFile"
    } else {
        $options += '-trace=none', '-traceautostart=false'
    }
    Write-Host "Running $Label"
    "$Label $Exe $($options -join ' ')" | Add-Content -LiteralPath "$out/commands.txt"
    Invoke-BoundedProcess $Exe $options "$out/$Label.console.log" 360
    $rows = @(Assert-ProbeLog $log $Context $AssetId)
    if (-not $Trace) { $timings.AddRange($rows) }
    if ($Trace -and (Get-Item -LiteralPath $traceFile).Length -eq 0) { throw "Empty $Label trace" }
    $verified.Add($Label)
}

$buildArgs = @('UERLHostEditor', 'Win64', 'Development', $project, '-WaitMutex')
Invoke-BoundedProcess "$engine/Build/BatchFiles/Build.bat" $buildArgs "$out/build-editor.log" 900

Invoke-Probe $editor 'editor' 'Editor' '' $false
New-Item -ItemType Directory -Path $cookDir | Out-Null
Invoke-Probe $editor 'editor-alloc' 'Editor' $id $true
foreach ($stem in 'legacy', 'packed', 'stateless', 'split') {
    if ((Get-Item -LiteralPath "$cookDir/$stem.uasset").Length -eq 0) { throw "Empty $stem asset" }
}

# Build the Game target, not just the Editor or a plugin archive. Never use -iterate.
$cookArgs = @('BuildCookRun', "-project=$project", '-noP4', '-unattended', '-utf8output',
              '-platform=Win64', '-clientconfig=Development', '-build', '-cook', '-map=/Engine/Maps/Entry',
              '-stage', '-pak', '-package', '-archive', "-archivedirectory=$out/archive")
Invoke-BoundedProcess "$engine/Build/BatchFiles/RunUAT.bat" $cookArgs "$out/build-cook-stage.log" 1800

$files = Get-ChildItem -LiteralPath "$out/archive" -Recurse -File
$game = @($files | Where-Object { $_.FullName -match '\\UERLHost\\Binaries\\Win64\\UERLHost(-Win64-Development)?\.exe$' })
if ($game.Count -ne 1 -or -not ($files.Extension -contains '.pak')) { throw 'Missing or ambiguous packaged Game.' }
if ($files.Name -match '^(?:UERLTraining\.uplugin|python\d+\.dll)$') { throw 'Unexpected training or Python dependency.' }
if ($files.Extension -contains '.onnx' -or $files.Extension -contains '.uerlpol') { throw 'Unexpected loose source model.' }
$golden = Join-Path $game[0].DirectoryName 'probe.expected.json'
Copy-Item -LiteralPath "$snapshot/probe.expected.json" -Destination $golden
if ((Get-FileHash -LiteralPath $golden).Hash -ne $goldenHash) { throw 'Golden mismatch.' }
Get-FileHash -LiteralPath ($game[0].FullName, $golden) | ConvertTo-Json | Set-Content -LiteralPath "$out/game.json"
Invoke-Probe ($game[0].FullName) 'game' 'CookedGame' $id $false
Invoke-Probe ($game[0].FullName) 'game-alloc' 'CookedGame' $id $true
if ($SummaryPath) {
    # Allowlist new fields; never forward raw process output, exception text, host names or paths.
    if ($timings.Count -ne 8) { throw 'Missing untraced timings.' }
    $safe = [ordered]@{
        sha = $sha; engine = '5.8'; test = 'UERL.Unit.Policy.PortProbe'; consumer = 'UERLEngine-only'
        status = 'PASS'; runs = $verified.ToArray(); layouts = @('legacy', 'packed', 'stateless', 'split')
        frames = 64; passes = @('replay', 'feedback'); allocation_review = 'pending'
        timings = $timings.ToArray()
    } | ConvertTo-Json -Depth 5
    New-Item -ItemType File -Path $SummaryPath -Value $safe | Out-Null
}
Write-Host "Synthetic parity passed for $sha; performance and allocation review remain pending."
