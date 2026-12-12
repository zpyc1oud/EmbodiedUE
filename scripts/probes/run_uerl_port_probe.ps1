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

Nonzero exit, timeout, missing/duplicate test, missing model/fixture or trace, and any
failed parity comparison stop the run. Keep .scratch/port-probe/<id> private, including
archive, traces, and logs. Only -SummaryPath <new.json> is suitable for CI publication.
Use the untraced logs for timing. build_ms starts after asset I/O; replay step 0 is
first call, then use all 64 feedback steps for p50/p95. Pack starts at an existing raw
row; apply_sink ends at in-memory acceptance. Allocation review is separate: open
*.utrace in Memory Insights, filter by the UERLPortProbe layout/pass bookmarks and
UERLPortProbe_{Build,Pack,Infer,Apply} scopes; record count and bytes for the measured
interval. These are UE-visible allocations, not necessarily every native ORT allocation.
An existing trace is not proof of zero allocations or a performance pass.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^[0-9a-fA-F]{40}$')][string]$ExpectedSha,
    [ValidatePattern('\.json$')][string]$SummaryPath
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if ($SummaryPath -and (Test-Path -LiteralPath $SummaryPath)) { throw 'SummaryPath must be new.' }
if (-not $IsWindows -or -not $env:UE_ROOT) { throw 'Requires Win64 and UE_ROOT.' }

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
@{
    sha = $sha; id = $id; engine = $version
    sources = Get-FileHash -LiteralPath ($fixtures + "$root/uv.lock") -Algorithm SHA256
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
Copy-Item -LiteralPath $fixtures -Destination "$out/tests/parity/cases/uerl"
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

function Invoke-Probe([string]$Exe, [string]$Label, [string]$Context, [string]$AssetId, [bool]$Trace) {
    $log = Join-Path $out "$Label.log"
    $traceFile = Join-Path $out "$Label.utrace"
    $cmd = [System.Diagnostics.ProcessStartInfo]::new($Exe)
    $cmd.UseShellExecute = $false
    $cmd.RedirectStandardOutput = $true
    $cmd.RedirectStandardError = $true
    $cmd.WorkingDirectory = Split-Path -Parent $Exe
    if ($Context -eq 'Editor') { $cmd.ArgumentList.Add($project) }
    foreach ($option in @('/Engine/Maps/Entry', '-unattended', '-nullrhi', '-nosound', '-NoSplash',
                           '-notraceserver', "-abslog=$log", '-ExecCmds=Automation RunTests UERL.Unit.Policy.PortProbe;Quit')) {
        $cmd.ArgumentList.Add($option)
    }
    if ($AssetId) { $cmd.ArgumentList.Add("-UERLPortProbeId=$AssetId") }
    if ($Trace) {
        $cmd.ArgumentList.Add('-trace=default,memory,bookmark,cpu')
        $cmd.ArgumentList.Add("-tracefile=$traceFile")
    } else {
        $cmd.ArgumentList.Add('-trace=none')
        $cmd.ArgumentList.Add('-traceautostart=false')
    }
    Write-Host "Running $Label"
    $process = [System.Diagnostics.Process]::Start($cmd)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit(900000)) {
            $process.Kill($true)
            throw "$Label exceeded 900 seconds"
        }
        $stdout.Result | Set-Content -LiteralPath "$out/$Label.stdout.txt"
        $stderr.Result | Set-Content -LiteralPath "$out/$Label.stderr.txt"
        $code = $process.ExitCode
        "$Label exit=$code $Exe $($cmd.ArgumentList -join ' ')" | Add-Content -LiteralPath "$out/commands.txt"
        if ($code -ne 0) { throw "$Label exited $code" }
    } finally { $process.Dispose() }

    $text = Get-Content -LiteralPath $log -Raw
    $completed = [regex]::Matches($text, 'Test Completed\. Result=\{([^}]+)\} Name=\{[^}]*\} Path=\{UERL\.Unit\.Policy\.PortProbe\}')
    if ($completed.Count -ne 1 -or $completed[0].Groups[1].Value -ne 'Success' -or
        -not $text.Contains("UERLPortProbe PASS context=$Context id=$AssetId runtime=NNERuntimeORTCpu")) {
        throw "Missing or unsuccessful $Label probe"
    }
    foreach ($layout in 'legacy', 'packed', 'stateless', 'split') {
        foreach ($marker in 'replay n=64', 'feedback n=64', 'build_ms=') {
            if (-not $text.Contains("UERLPortProbe $layout $marker")) { throw "Missing $layout $marker in $Label" }
        }
    }
    if ($Trace -and (Get-Item -LiteralPath $traceFile).Length -eq 0) { throw "Empty $Label trace" }
    $verified.Add($Label)
}

& "$engine/Build/BatchFiles/Build.bat" UERLHostEditor Win64 Development $project -WaitMutex 2>&1 |
    Out-File -LiteralPath "$out/build-editor.log"
if ($LASTEXITCODE -ne 0) { throw "Editor build failed: $LASTEXITCODE" }

Invoke-Probe $editor 'editor' 'Editor' '' $false
New-Item -ItemType Directory -Path $cookDir | Out-Null
Invoke-Probe $editor 'editor-alloc' 'Editor' $id $true
foreach ($stem in 'legacy', 'packed', 'stateless', 'split') {
    if ((Get-Item -LiteralPath "$cookDir/$stem.uasset").Length -eq 0) { throw "Empty $stem asset" }
}

# Build the Game target, not just the Editor or a plugin archive. Never use -iterate.
$cookArgs = @('BuildCookRun', "-project=$project", '-noP4', '-unattended', '-utf8output',
              '-platform=Win64', '-clientconfig=Development', '-build', '-cook', '-map=/Engine/Maps/Entry',
              "-cookdir=$cookDir", '-stage', '-pak', '-package', '-archive', "-archivedirectory=$out/archive")
& "$engine/Build/BatchFiles/RunUAT.bat" @cookArgs 2>&1 |
    Out-File -LiteralPath "$out/build-cook-stage.log"
if ($LASTEXITCODE -ne 0) { throw "BuildCookRun failed: $LASTEXITCODE" }

$files = Get-ChildItem -LiteralPath "$out/archive" -Recurse -File
$game = @($files | Where-Object { $_.FullName -match '\\UERLHost\\Binaries\\Win64\\UERLHost(-Win64-Development)?\.exe$' })
if ($game.Count -ne 1 -or -not ($files.Extension -contains '.pak')) { throw 'Missing or ambiguous packaged Game.' }
if ($files.Name -match '^(?:UERLTraining\.uplugin|python\d+\.dll)$') { throw 'Unexpected training or Python dependency.' }
if ($files.Extension -contains '.onnx' -or $files.Extension -contains '.uerlpol') { throw 'Unexpected loose source model.' }
$golden = Join-Path $game[0].DirectoryName 'probe.expected.json'
Copy-Item -LiteralPath "$cases/probe.expected.json" -Destination $golden
if ((Get-FileHash $golden).Hash -ne (Get-FileHash "$cases/probe.expected.json").Hash) { throw 'Golden mismatch.' }
Get-FileHash -LiteralPath ($game[0].FullName, $golden) | ConvertTo-Json | Set-Content -LiteralPath "$out/game.json"
Invoke-Probe ($game[0].FullName) 'game' 'CookedGame' $id $false
Invoke-Probe ($game[0].FullName) 'game-alloc' 'CookedGame' $id $true
if ($SummaryPath) {
    # Allowlist new fields; never forward raw process output, exception text, host names or paths.
    $safe = [ordered]@{
        sha = $sha; engine = '5.8'; test = 'UERL.Unit.Policy.PortProbe'; consumer = 'UERLEngine-only'
        status = 'PASS'; runs = $verified.ToArray(); layouts = @('legacy', 'packed', 'stateless', 'split')
        frames = 64; passes = @('replay', 'feedback'); allocation_review = 'pending'
    } | ConvertTo-Json
    New-Item -ItemType File -Path $SummaryPath -Value $safe | Out-Null
}
Write-Host "Synthetic Gate A parity passed for $sha; timings and allocation review remain separate."
