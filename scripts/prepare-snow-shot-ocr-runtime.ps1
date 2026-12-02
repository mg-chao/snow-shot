[CmdletBinding()]
param(
    [string]$BuildDirectory,
    [ValidateSet('x64', 'arm64')][string]$Architecture = 'x64',
    [ValidateRange(1, 256)][int]$Parallelism = 4,
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'snow-build-environment.ps1')
. (Join-Path $PSScriptRoot 'snow-shot-ocr-release-runtime.ps1')
. (Join-Path $PSScriptRoot 'snow-shot-ocr-native-validation.ps1')
$target = Get-SnowWindowsTarget -Architecture $Architecture
if (-not $BuildDirectory) { $BuildDirectory = "build/$($target.ReleasePreset)" }
Set-SnowBuildEnvironment -Preset $target.ReleasePreset | Out-Null
$buildRoot = if ([IO.Path]::IsPathRooted($BuildDirectory)) {
    [IO.Path]::GetFullPath($BuildDirectory)
} else {
    [IO.Path]::GetFullPath((Join-Path $repoRoot $BuildDirectory))
}
$artifactRoot = Join-Path $repoRoot $(if ($Architecture -eq 'x64') { 'artifacts' } else { 'artifacts/windows-arm64' })
if (-not $SkipBuild) {
    $configureArguments = @(Get-SnowConfigureArguments -Preset $target.ReleasePreset `
        -BuildDirectory $buildRoot)
    & cmake @configureArguments
    if ($LASTEXITCODE -ne 0) { throw 'OCR Release configuration failed.' }
    & cmake --build $buildRoot --config Release --target snow_ocr_process_build --parallel $Parallelism
    if ($LASTEXITCODE -ne 0) { throw 'OCR Release build failed.' }
}

# Runtime-only preparation intentionally has no dependency on the application,
# updater, installer, translations, or application symbol bundles.
$cache = Get-Content -LiteralPath (Join-Path $buildRoot 'CMakeCache.txt')
if (-not ($cache -cmatch "^SNOW_WINDOWS_ARCHITECTURE:(?:STRING|INTERNAL)=$Architecture$") -or
    -not ($cache -cmatch "^VCPKG_TARGET_TRIPLET:(?:STRING|INTERNAL)=$([regex]::Escape($target.Triplet))$")) {
    throw 'Configured OCR target architecture/triplet differs.'
}
$cargoTargetEntry = $cache -cmatch '^SNOW_RUST_CARGO_TARGET_DIR:[^=]+=' | Select-Object -First 1
if ($cargoTargetEntry -cnotmatch '^SNOW_RUST_CARGO_TARGET_DIR:[^=]+=(.+)$') {
    throw 'Configured OCR Cargo target directory was not found.'
}
$executable = Join-Path $Matches[1] "$($target.RustTarget)/release/snow-ocr-process.exe"
$cargoManifest = Get-Content -LiteralPath (Join-Path $repoRoot 'snow-crates/crates/snow-ocr-process/Cargo.toml') -Raw
if ($cargoManifest -cnotmatch '(?m)^version\s*=\s*"(\d+\.\d+\.\d+)"\s*$') { throw 'OCR package version was not found.' }
$runtimeVersion = $Matches[1]
$nativeTarget = $target.HostArchitecture -ceq $Architecture
$nativeProbePassed = $false
if ($nativeTarget) {
    $version = (& $executable --version 2>$null)
    $workerArchitecture = if ($Architecture -eq 'arm64') { 'aarch64' } else { 'x86_64' }
    if ($LASTEXITCODE -ne 0 -or $version -cne "snow-ocr-process $runtimeVersion windows-$workerArchitecture protocol 8") {
        throw "Unexpected OCR runtime identity: $version"
    }
    $nativeProbePassed = $true
}
$platform = $target.Platform
$runtimeName = "snow-ocr-process-$runtimeVersion-$platform.exe"
$archiveName = "snow-ocr-runtime-$runtimeVersion-$platform.zip"
$uploadUrl = "https://www.modelscope.cn/models/mgchao/SnowShotOCR/resolve/master/runtime/$runtimeVersion/$platform/$archiveName"
$dumpbin = (Get-Command dumpbin.exe -ErrorAction Stop).Source
foreach ($binary in @($executable)) {
    Assert-SnowPeArchitecture -Path $binary -Architecture $Architecture
    $imports = @(& $dumpbin /nologo /dependents $binary 2>&1)
    if ($LASTEXITCODE -ne 0) { throw "Cannot inspect OCR runtime dependencies: $binary" }
    foreach ($line in $imports) {
        if ($line -notmatch '^\s+([A-Za-z0-9_.-]+\.dll)\s*$') { continue }
        $dependency = $Matches[1]
        if ($dependency -match '^(?:api|ext)-ms-') { continue }
        if (-not (Test-Path -LiteralPath (Join-Path $env:SystemRoot "System32/$dependency") -PathType Leaf) -or
            $dependency -match '^(?:directml|onnxruntime|Qt\d|vcruntime|msvcp)') {
            throw "Unbundled OCR runtime dependency: $dependency"
        }
    }
}

function Get-RuntimeFile([string]$Path, [string]$Name) {
    $file = Get-Item -LiteralPath $Path
    return [ordered]@{ name = $Name; size = $file.Length; sha256 = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }
}

$stage = Join-Path $buildRoot "ocr-runtime-prepare-$([guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Path $stage | Out-Null
Copy-Item -LiteralPath $executable -Destination (Join-Path $stage $runtimeName)
$payload = @(
    (Get-RuntimeFile (Join-Path $stage $runtimeName) $runtimeName)
)
$runtimeManifest = Join-Path $stage 'runtime-manifest.json'
[ordered]@{ schema = 1; version = $runtimeVersion; platform = $platform; protocol = 8; files = $payload } |
    ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $runtimeManifest -Encoding utf8
$files = @($payload) + @((Get-RuntimeFile $runtimeManifest 'runtime-manifest.json'))
$stagedArchive = Join-Path $buildRoot "$archiveName.pending"
$stream = [IO.File]::Open($stagedArchive, [IO.FileMode]::Create)
try {
    $zip = [IO.Compression.ZipArchive]::new($stream, [IO.Compression.ZipArchiveMode]::Create, $true)
    try {
        foreach ($name in @($files.name | Sort-Object -CaseSensitive)) {
            $entry = $zip.CreateEntry($name, [IO.Compression.CompressionLevel]::Optimal)
            $entry.LastWriteTime = [DateTimeOffset]::new(2000, 1, 1, 0, 0, 0, [TimeSpan]::Zero)
            $entry.ExternalAttributes = 0
            $input = [IO.File]::OpenRead((Join-Path $stage $name))
            $output = $entry.Open()
            try { $input.CopyTo($output) } finally { $input.Dispose(); $output.Dispose() }
        }
    } finally { $zip.Dispose() }
} finally { $stream.Dispose() }
$archive = Get-RuntimeFile $stagedArchive $archiveName
$archive.url = $uploadUrl
$publishedMarker = Join-Path $artifactRoot "$archiveName.published.sha256"
if ((Test-Path -LiteralPath $publishedMarker) -and
    (Get-Content -LiteralPath $publishedMarker -Raw).Trim().ToLowerInvariant() -cne $archive.sha256) {
    throw 'This runtime version was already published with different bytes. Increment its version.'
}

# Verify the entire generated archive using the same importer as application releases.
$verified = Join-Path $stage 'verified'
New-Item -ItemType Directory -Path $verified | Out-Null
. (Join-Path $PSScriptRoot 'snow-shot-ocr-release-runtime.ps1')
Expand-PinnedSnowOcrRuntime -ArchivePath $stagedArchive -Runtime ([pscustomobject]@{
    version = $runtimeVersion; platform = $platform; archive = $archive; files = $files
}) -Destination $verified
$destination = Join-Path $artifactRoot "snow-ocr-runtime-$runtimeVersion"
New-Item -ItemType Directory -Path $destination -Force | Out-Null
foreach ($name in $files.name) { Copy-Item -LiteralPath (Join-Path $verified $name) -Destination (Join-Path $destination $name) -Force }
$archivePath = Join-Path $buildRoot $archiveName
Copy-Item -LiteralPath $stagedArchive -Destination $archivePath -Force
Copy-Item -LiteralPath $stagedArchive -Destination (Join-Path $artifactRoot $archiveName) -Force
"$($archive.sha256)  $archiveName" | Set-Content -LiteralPath "$archivePath.sha256" -Encoding ascii
$manifestPath = Join-Path $buildRoot "snow-ocr-runtime-$runtimeVersion-$platform.manifest.json"
New-SnowOcrRuntimeReleaseReport -RuntimeVersion $runtimeVersion -Architecture $Architecture `
    -ArchivePath $archivePath -UploadUrl $uploadUrl -Files $files -NativeProbePassed $nativeProbePassed |
    ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $manifestPath -Encoding utf8
Write-Output "OCR runtime upload artifact: $archivePath"
Write-Output "OCR runtime checksum: $archivePath.sha256"
Write-Output "OCR runtime manifest: $manifestPath"
$assetManifest = Join-Path $buildRoot "snow-shot-ocr-asset-manifest-$platform.json"
$null = New-SnowOcrAssetManifest -ArchivePath $archivePath -Architecture $Architecture -OutputPath $assetManifest
Write-Output "Trusted OCR asset manifest: $assetManifest"
if (-not $nativeTarget) { Write-Output "Native $platform runtime validation is required before publication." }
