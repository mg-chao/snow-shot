#requires -Version 7.2
[CmdletBinding()]
param(
    [string]$QtBin = "",
    [string]$OutputDirectory = "",
    [int]$ScreenIndex = 0,
    [int]$Captures = 12,
    [int]$Launches = 1,
    [int]$SettleMilliseconds = 500,
    [int]$IdleMemoryMilliseconds = 2000,
    [int]$TimeoutMilliseconds = 30000,
    [ValidateSet("window_sub_element", "window", "disabled")][string]$SelectionMode = "window_sub_element",
    [switch]$GlobalShortcut,
    [ValidateSet("", "single-repaint", "posted-update", "native-update", "native-invalidate", "native-invalidate-suppressed")]
    [string]$RevealStrategy = "",
    [switch]$SkipBuild,
    [switch]$SelfTest,
    [ValidateSet("x64", "arm64")][string]$Architecture = "x64",
    [ValidateSet("auto", "gdi", "wgc", "dxgi")][string]$Backend = "auto",
    [ValidateRange(0, 2147483647)][int]$ExpectedDisplayCount = 0
)

$ErrorActionPreference = "Stop"

function Test-SnowCaptureBackendSample($Counters, [string]$Requested, [int]$DisplayCount) {
    if (!$Counters) { return $false }
    $total = $Counters["capture.display_count"]
    $observed = 0
    foreach ($api in "dxgi", "wgc", "gdi") {
        $count = $Counters["capture.backend.$api"]
        if ($null -eq $count -or $count -lt 0) { return $false }
        $observed += $count
    }
    if ($total -lt 1 -or $observed -ne $total -or ($DisplayCount -gt 0 -and $total -ne $DisplayCount)) {
        return $false
    }
    # Auto may legitimately mix APIs. An explicit run measures one API on every output.
    return $Requested -eq "auto" -or $Counters["capture.backend.$($Requested.ToLowerInvariant())"] -eq $total
}

function Test-SnowCaptureBackendValidation {
    $mixed = @{ "capture.display_count" = 2; "capture.backend.wgc" = 1
                "capture.backend.gdi" = 1; "capture.backend.dxgi" = 0; "capture.primary_backend" = 2 }
    $single = @{ "capture.display_count" = 1; "capture.backend.wgc" = 0
                 "capture.backend.gdi" = 0; "capture.backend.dxgi" = 1 }
    $mixed = ($mixed | ConvertTo-Json | ConvertFrom-Json -AsHashtable)
    if (!(Test-SnowCaptureBackendSample $mixed auto 2) -or
        (Test-SnowCaptureBackendSample $mixed wgc 2) -or
        (Test-SnowCaptureBackendSample $mixed auto 1) -or
        !(Test-SnowCaptureBackendSample $single dxgi 1) -or
        (Test-SnowCaptureBackendSample @{} auto 0)) {
        throw "Capture backend validation self-test failed."
    }
}

$shot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$workspace = (Resolve-Path (Join-Path $shot "..")).Path
. (Join-Path $PSScriptRoot "performance-environment.ps1")
$performanceTarget = Get-SnowPerformanceTarget -Architecture $Architecture -RequireNative
$performanceBuildDirectory = Join-Path $workspace "build/$($performanceTarget.Preset)"
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $shot ("build/capture-startup-perf/" + $(if ($Architecture -eq "arm64") { "windows-arm64/" } else { "" }) + (Get-Date -Format "yyyyMMdd-HHmmss"))
}
$OutputDirectory = [System.IO.Path]::GetFullPath($OutputDirectory)

if (!$SkipBuild) {
    & (Join-Path $shot "scripts/configure-msvc-perf.ps1") -Fresh -QtBin $QtBin -Architecture $Architecture
    if ($LASTEXITCODE -ne 0) { throw "The performance configuration failed" }
    & cmake --build ($performanceBuildDirectory) --config Release --target `
        snow_shot snow-shot-capture-startup-performance-benchmark --parallel
    if ($LASTEXITCODE -ne 0) { throw "The capture startup benchmark build failed" }
}
else {
    Initialize-SnowPerformanceEnvironment -QtBin $QtBin -Architecture $Architecture
}

$release = Join-Path $performanceBuildDirectory "snow_shot/test-bin/Release"
$benchmark = Join-Path $release "snow-shot-capture-startup-performance-benchmark.exe"
$application = Join-Path $release "snow_shot.exe"
if (!(Test-Path $benchmark)) {
    $benchmark = Join-Path $performanceBuildDirectory "snow_shot/Release/snow-shot-capture-startup-performance-benchmark.exe"
}
if (!(Test-Path $benchmark)) {
    $benchmark = (Get-ChildItem -Path ($performanceBuildDirectory) -Recurse -Filter "snow-shot-capture-startup-performance-benchmark.exe" | Select-Object -First 1).FullName
}
if (!(Test-Path $application)) {
    $application = Join-Path $performanceBuildDirectory "snow_shot/Release/snow_shot.exe"
}
if (!(Test-Path $application)) {
    $application = (Get-ChildItem -Path ($performanceBuildDirectory) -Recurse -Filter "snow_shot.exe" | Select-Object -First 1).FullName
}
if (!(Test-Path $benchmark) -or !(Test-Path $application)) { throw "Expected benchmark binaries were not produced" }

Assert-SnowPerformanceExecutable -Path $benchmark -Architecture $Architecture
Assert-SnowPerformanceExecutable -Path $application -Architecture $Architecture
Add-Type -AssemblyName System.Windows.Forms
$qtRuntime = Set-SnowPerformanceQtRuntime -Architecture $Architecture
$savedTrace = $env:SNOW_SHOT_CAPTURE_PERF_TRACE; $cursor = [System.Windows.Forms.Cursor]::Position
try {
    New-Item -ItemType Directory -Force -Path $OutputDirectory | Out-Null
    if (!$SelfTest) {
        $fixture = Join-Path $OutputDirectory ([IO.Path]::GetRandomFileName())
        $profile = Join-Path $fixture "profile"
        New-Item -ItemType Directory -Force -Path $profile | Out-Null
        $applicationDirectory = Split-Path $application
        Get-ChildItem -LiteralPath $applicationDirectory -Filter "*.dll" -File |
            Copy-Item -Destination $fixture
        foreach ($runtime in @($application, "crashpad_handler.exe", "snow-shot-updater.exe", "snow-shot-mcp.exe")) {
            $runtimePath = if ([IO.Path]::IsPathFullyQualified($runtime)) { $runtime }
                else { Join-Path $applicationDirectory $runtime }
            if (Test-Path -LiteralPath $runtimePath -PathType Leaf) {
                Copy-Item -LiteralPath $runtimePath -Destination $fixture
            }
        }
        $application = Join-Path $fixture (Split-Path $application -Leaf)
        [IO.File]::WriteAllText((Join-Path $fixture "__data_directory"), "profile")
        $schemaSource = Join-Path $shot "src/storage/configurationschema.cpp"
        $schema = Select-String -LiteralPath $schemaSource -Pattern 'kConfigurationSchemaVersion\s*=\s*(\d+)\s*;' |
            Select-Object -First 1
        if (!$schema) { throw "The screenshot benchmark could not determine the settings schema version." }
        @{
            storage = @{ schema_version = [int]$schema.Matches[0].Groups[1].Value }
            system = @{ auto_start_at_boot = $false; context_menu_mode = "disabled" }
            updates = @{ mode = "manual" }
            global_shortcuts = @{ screenshot = @("F22") }
            screenshot = @{ api_mode = $Backend.ToLowerInvariant() }
            screenshot_selection = @{ smart_selection = $SelectionMode }
        } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $profile "config.json") -Encoding utf8
    }
    $arguments = @("--app", $application, "--output", $OutputDirectory,
        "--screen-index", $ScreenIndex.ToString(), "--captures", $Captures.ToString(),
        "--launches", $Launches.ToString(), "--settle-ms", $SettleMilliseconds.ToString(),
        "--idle-memory-ms", $IdleMemoryMilliseconds.ToString(),
        "--timeout-ms", $TimeoutMilliseconds.ToString(), "--selection-mode", $SelectionMode)
    if ($GlobalShortcut) { $arguments += "--global-shortcut" }
    if (![string]::IsNullOrWhiteSpace($RevealStrategy)) { $arguments += @("--reveal-strategy", $RevealStrategy) }
    if ($SelfTest) {
        Test-SnowCaptureBackendValidation
        $arguments += "--self-test"
    } else {
        Write-Host "The benchmark controls the mouse cursor; do not touch the machine while it runs."
    }
    & $benchmark @arguments; $exitCode = $LASTEXITCODE
    if (!$SelfTest -and $exitCode -eq 0) {
        $sample = 0
        foreach ($line in Get-Content -LiteralPath (Join-Path $OutputDirectory "raw.jsonl")) {
            $sample++
            $counters = ($line | ConvertFrom-Json -AsHashtable)["counters"]
            if (!(Test-SnowCaptureBackendSample $counters $Backend $ExpectedDisplayCount)) {
                throw "Sample $sample failed display or backend validation for $Backend. Inspect capture.display_count and capture.backend.* in raw.jsonl."
            }
        }
        if ($sample -ne $Captures * $Launches) { throw "Unexpected sample count in raw.jsonl ($sample)." }
    }
}
finally {
    if (!$SelfTest) { [System.Windows.Forms.Cursor]::Position = $cursor }
    Restore-SnowPerformanceQtRuntime -Snapshot $qtRuntime
    $env:SNOW_SHOT_CAPTURE_PERF_TRACE = $savedTrace
}
if (!$SelfTest) { Write-Host "Capture startup performance JSON: $(Join-Path $OutputDirectory 'report.json')"; Write-Host "Capture startup performance HTML: $(Join-Path $OutputDirectory 'report.html')" }
exit $exitCode
