[CmdletBinding(SupportsShouldProcess)]
param(
    [ValidateSet('Publish', 'Verify')][string]$Operation = 'Publish',
    [ValidatePattern('^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$')][string]$GitHubRepository = 'mg-chao/snow-shot',
    [string]$Version = '',
    [string]$BuildDirectory = 'build/snow-shot-msvc-release',
    [string]$Arm64BuildDirectory = 'build/snow-shot-msvc-arm64-release',
    [string]$Arm64OcrRuntimeArchive = '',
    [string]$NativeValidationDirectory = '',
    [switch]$SkipArm64NativeValidation,
    [string]$SigningKeyPath,
    [switch]$SkipBuild,
    [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9.-]*$')][string]$MacHost,
    [ValidatePattern('^[A-Za-z0-9_-]+$')][string]$MacUser,
    [ValidateRange(1, 65535)][int]$MacPort = 22,
    [string]$MacIdentityFile,
    [string]$MacKnownHostsFile,
    [string]$MacProjectDirectory,
    [ValidateNotNullOrEmpty()][ValidateSet('arm64', 'x64')][string[]]$MacArchitectures = @('arm64', 'x64'),
    [switch]$AuditOnly,
    [string]$ReleaseNotesPath,
    [switch]$SkipGitee,
    [switch]$DeployWebsite,
    [string]$WebsiteDirectory = 'D:/snow-apps-site',
    [ValidateRange(1, 256)][int]$Parallelism = 4
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ($AuditOnly -and $Operation -ne 'Publish') { throw 'AuditOnly can only be used with Publish.' }
. (Join-Path $PSScriptRoot 'snow-shot-github-release.ps1')
. (Join-Path $PSScriptRoot 'snow-shot-editions.ps1')
. (Join-Path $PSScriptRoot 'snow-shot-native-validation.ps1')
. (Join-Path $PSScriptRoot 'snow-build-environment.ps1')
$repo = Split-Path -Parent $PSScriptRoot
$buildDirectories = @{}
foreach ($architecture in @('x64', 'arm64')) {
    $directory = if ($architecture -eq 'x64') { $BuildDirectory } else { $Arm64BuildDirectory }
    if (-not [IO.Path]::IsPathRooted($directory)) { $directory = Join-Path $repo $directory }
    $buildDirectories[$architecture] = [IO.Path]::GetFullPath($directory)
}
$hostArchitecture = Get-SnowWindowsHostArchitecture
$publicKeys = Join-Path $repo 'snow_shot/rust/snow-shot-updater/resources/update-trusted-keys.json'
$sourceVersion = [regex]::Match((Get-Content -Raw (Join-Path $repo 'CMakeLists.txt')), 'set\(SNOW_SHOT_VERSION "([^"]+)"\)').Groups[1].Value
if (-not $Version) { $Version = $sourceVersion }
if ($Version -cne $sourceVersion) { throw 'The requested version must match SNOW_SHOT_VERSION in CMakeLists.txt.' }
if ($MacHost) {
    if (-not $MacProjectDirectory) { throw 'MacProjectDirectory is required with MacHost.' }
    if (-not $MacUser) { throw 'MacUser is required with MacHost.' }
    if ($MacProjectDirectory -notmatch '^/[A-Za-z0-9_./-]+$' -or $MacProjectDirectory.Contains('..')) {
        throw 'MacProjectDirectory must be an absolute POSIX path without spaces or traversal.'
    }
} elseif ($MacProjectDirectory) { throw 'MacHost is required with MacProjectDirectory.' }
$MacArchitectures = @($MacArchitectures | ForEach-Object { $_.ToLowerInvariant() })
if (@($MacArchitectures | Select-Object -Unique).Count -ne $MacArchitectures.Count) {
    throw 'MacArchitectures must not contain duplicate architectures.'
}
$macPackages = @(if ($MacHost) {
    foreach ($macArchitecture in $MacArchitectures) {
        $assetArchitecture = if ($macArchitecture -eq 'arm64') { 'arm64' } else { 'x86_64' }
        $products = if ($macArchitecture -eq 'arm64') { @('snow-shot', 'snow-shot-mini') } else { @('snow-shot') }
        foreach ($product in $products) {
            [pscustomobject]@{ Product = $product; Architecture = $macArchitecture; AssetArchitecture = $assetArchitecture }
        }
    }
})
$destinations = if ($SkipGitee -or $Operation -eq 'Verify') { 'GitHub' } else { 'GitHub and Gitee' }
if (-not $PSCmdlet.ShouldProcess("Snow Shot $Version on $destinations", $Operation)) {
        foreach ($architecture in @('x64', 'arm64')) {
        foreach ($edition in @('Full', 'Mini')) {
            $product = Get-SnowShotEdition $edition $architecture
            foreach ($variant in $product.Variants) {
                $base = "$($product.Product)-$Version-windows-$architecture-$variant"
                $suffixes = if ($variant -eq 'portable') { @('.zip', '.zip.sha256', '.manifest.json') }
                    else { @('.exe', '.exe.sha256', '.manifest.json', '-update.zip', '-update.zip.sha256', '-update.manifest.json') }
                $suffixes | ForEach-Object { Write-Output "$base$_" }
            }
            Write-Output $product.Feed
        }
        }
        foreach ($package in $macPackages) {
            $name = "$($package.Product)-$Version-macos-$($package.AssetArchitecture).dmg"
            Write-Output $name
            Write-Output "$name.sha256"
        }
        if ($MacHost) { Write-Output 'install-snow-shot-macos.sh' }
        if ($DeployWebsite -and $Operation -eq 'Publish' -and -not $AuditOnly) {
            Write-Output "Then commit/push, build and deploy website $Version from $WebsiteDirectory."
        }
    return
}
if ($Operation -eq 'Publish' -and -not $AuditOnly -and -not $SkipGitee) {
    if (-not $ReleaseNotesPath -or -not (Test-Path -LiteralPath $ReleaseNotesPath -PathType Leaf)) {
        throw 'ReleaseNotesPath is required to publish identical detailed notes on GitHub and Gitee.'
    }
    $ReleaseNotesPath = (Resolve-Path -LiteralPath $ReleaseNotesPath).Path
    & python (Join-Path $PSScriptRoot 'publish-snow-shot-gitee-release.py') --check-auth
    if ($LASTEXITCODE -ne 0) { throw 'Local Gitee authentication failed before packaging.' }
}
if ($Operation -eq 'Verify') {
        if (-not [IO.Path]::IsPathRooted($BuildDirectory)) { $BuildDirectory = Join-Path $repo $BuildDirectory }
        $release = Get-SnowGitHubRelease $GitHubRepository $Version
        if (-not $release -or $release.draft) { throw 'Expected a published GitHub release.' }
        $verifyDirectory = Join-Path $repo "artifacts/github-verify-$([guid]::NewGuid().ToString('N'))"
        $verifiedMacPackages = @{}
        foreach ($architecture in @(Get-SnowShotReleaseArchitectures $release $Version)) {
        foreach ($edition in @(Get-SnowShotReleaseEditions $release $Version)) {
            $product = Get-SnowShotEdition $edition $architecture
            $manifestPath = Get-SnowGitHubAsset $GitHubRepository $Version $product.Feed $verifyDirectory
            $helperName = if ($edition -eq 'Mini') { 'snow-shot-mini-updater' } else { 'snow-shot-updater' }
            $auditor = Join-Path $buildDirectories[$hostArchitecture] "$($product.Executable)/Release/$helperName.exe"
            & $auditor --verify-release --platform "windows-$architecture" --manifest $manifestPath
            if ($LASTEXITCODE -ne 0) { throw 'GitHub update signature verification failed.' }
            $envelope = Get-Content -Raw -LiteralPath $manifestPath | ConvertFrom-Json
            $payload = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($envelope.payload)) | ConvertFrom-Json
            if ($payload.version -cne $Version) { throw 'GitHub tag and signed version differ.' }
            foreach ($package in $payload.packages) {
                $name = $package.path.Replace("setup/$($product.Product)_", "$($product.Product)-$Version-")
                $download = Get-SnowGitHubAsset $GitHubRepository $Version $name $verifyDirectory
                if ((Get-Item $download).Length -ne $package.size -or
                    (Get-FileHash $download -Algorithm SHA256).Hash.ToLowerInvariant() -cne $package.sha256) {
                    throw "GitHub package failed signed verification: $name"
                }
            }
            foreach ($arch in @('arm64', 'x86_64')) {
                $name = "$($product.Product)-$Version-macos-$arch.dmg"
                if (@($release.assets | Where-Object { $_.name -ceq $name }).Count -eq 0) { continue }
                if ($verifiedMacPackages.ContainsKey($name)) { continue }
                $image = Get-SnowGitHubAsset $GitHubRepository $Version $name $verifyDirectory
                $checksum = Get-SnowGitHubAsset $GitHubRepository $Version "$name.sha256" $verifyDirectory
                $expected = ((Get-Content -Raw $checksum).Trim() -split '\s+')[0]
                if ($expected -notmatch '^[a-fA-F0-9]{64}$' -or
                    (Get-FileHash $image -Algorithm SHA256).Hash.ToLowerInvariant() -cne $expected.ToLowerInvariant()) {
                    throw "GitHub macOS checksum failed: $name"
                }
                $verifiedMacPackages[$name] = $true
            }
        }
        }
        Write-Output "Verified signed GitHub packages for $Version."
    return
}
if (-not $SigningKeyPath -or -not (Test-Path -LiteralPath $SigningKeyPath -PathType Leaf)) { throw 'A local release signing key is required.' }
# Online installations must be able to obtain the immutable runtime advertised by this
# source release. Fail before an expensive build if it is unavailable.
foreach ($architecture in @('x64', 'arm64')) {
    $descriptorPath = if ($architecture -eq 'x64') { 'snow_shot/packaging/snow-shot-ocr-asset-manifest.json' } else { 'snow_shot/packaging/snow-shot-ocr-asset-manifest-arm64.json' }
    if ($architecture -eq 'arm64' -and $Arm64OcrRuntimeArchive) {
        . (Join-Path $PSScriptRoot 'snow-shot-ocr-release-runtime.ps1')
        $descriptorPath = Resolve-SnowOcrAssetManifest -ArchivePath $Arm64OcrRuntimeArchive -Architecture arm64 `
            -PinnedManifestPath (Join-Path $repo $descriptorPath) `
            -OutputPath (Join-Path $buildDirectories.arm64 'snow-shot-ocr-asset-manifest-windows-arm64.json')
    } elseif ($architecture -eq 'arm64' -and -not (Test-Path -LiteralPath (Join-Path $repo $descriptorPath) -PathType Leaf)) {
        $descriptorPath = Join-Path $buildDirectories.arm64 'snow-shot-ocr-asset-manifest-windows-arm64.json'
    }
    if (-not [IO.Path]::IsPathRooted($descriptorPath)) { $descriptorPath = Join-Path $repo $descriptorPath }
$ocrManifest = Get-Content -Raw $descriptorPath | ConvertFrom-Json
$runtimePreflight = Join-Path ([IO.Path]::GetTempPath()) ("snow-shot-ocr-preflight-$([guid]::NewGuid().ToString('N')).zip")
try {
    $runtimeUri = [uri]$ocrManifest.runtime.archive.url
    if ($runtimeUri.Scheme -ne 'https' -or $runtimeUri.UserInfo) { throw 'The pinned OCR runtime must use HTTPS without credentials.' }
    Invoke-WebRequest -Uri $runtimeUri -OutFile $runtimePreflight -TimeoutSec 180 -MaximumRedirection 5
    if ((Get-Item -LiteralPath $runtimePreflight).Length -ne $ocrManifest.runtime.archive.size -or
        (Get-FileHash -LiteralPath $runtimePreflight -Algorithm SHA256).Hash.ToLowerInvariant() -cne $ocrManifest.runtime.archive.sha256) {
        throw 'The public OCR runtime does not match its immutable size/SHA-256.'
    }
} catch {
    throw "Release preflight failed: OCR runtime $($ocrManifest.runtime.version) is unavailable or differs from the checked-in manifest. Restore the exact approved asset or complete a separately authorized OCR release; do not replace pinned hashes to bypass this check. $($_.Exception.Message)"
} finally {
    if (Test-Path -LiteralPath $runtimePreflight -PathType Leaf) { Remove-Item -LiteralPath $runtimePreflight }
}
}
if (-not [IO.Path]::IsPathRooted($BuildDirectory)) { $BuildDirectory = Join-Path $repo $BuildDirectory }
$BuildDirectory = [IO.Path]::GetFullPath($BuildDirectory)
$transaction = [guid]::NewGuid().ToString('N')
$releaseDirectory = Join-Path $repo "artifacts/publish-$transaction"
$null = New-Item -ItemType Directory -Path (Join-Path $releaseDirectory 'setup')
$macJob = $null
try {
    if ($MacHost) {
        $macParameters = @{ MacHost = $MacHost; MacUser = $MacUser; MacPort = $MacPort;
            MacIdentityFile = $MacIdentityFile; MacKnownHostsFile = $MacKnownHostsFile;
            MacProjectDirectory = $MacProjectDirectory; Version = $Version; Parallelism = $Parallelism;
            OutputDirectory = (Join-Path $releaseDirectory 'setup'); SkipBuild = [bool]$SkipBuild }
        $macJob = Start-Job -ScriptBlock {
            param($script, $parameters, $architectures)
            $ErrorActionPreference = 'Stop'
            # The remote checkout serializes release builds. Keep both macOS
            # architectures inside one job while Windows packages concurrently.
            $source = $null
            foreach ($architecture in $architectures) {
                $parameters.Architecture = $architecture
                & $script @parameters
                $metadataBase = if ($architecture -eq 'arm64') { 'macos-build' } else { 'macos-x64-build' }
                $packaged = Get-Content -Raw (Join-Path $parameters.OutputDirectory "$metadataBase.json") | ConvertFrom-Json
                if ($source -and ($source.commit -cne $packaged.source.commit -or
                    $source.workingTreeSha256 -cne $packaged.source.workingTreeSha256)) {
                    throw 'macOS architectures were packaged from different source checkouts.'
                }
                $source = $packaged.source
            }
        } -ArgumentList (Join-Path $PSScriptRoot 'package-snow-shot-remote-macos.ps1'), $macParameters, $MacArchitectures
        Write-Output "macOS packaging ($($MacArchitectures -join ', ')) runs alongside Windows. Logs: $releaseDirectory/setup/macos*-build.log"
    }
    if (-not $SkipBuild) {
        foreach ($architecture in @('x64', 'arm64')) {
            $ocrArguments = if ($architecture -eq 'arm64' -and $Arm64OcrRuntimeArchive) { @{ OcrRuntimeArchive = $Arm64OcrRuntimeArchive } } else { @{} }
            & (Join-Path $PSScriptRoot 'package-snow-shot.ps1') -Architecture $architecture -BuildDirectory $buildDirectories[$architecture] -Parallelism $Parallelism @ocrArguments
            if ($LASTEXITCODE -ne 0) { throw "Packaging failed for $architecture." }
        }
    }
} finally {
    # Join even if Windows fails: do not leave an unattended SSH packaging process.
    if ($macJob) {
        try {
            $macJob | Wait-Job | Receive-Job -ErrorAction Stop
            if ($macJob.State -ne 'Completed') { throw "macOS packaging failed; see $releaseDirectory/setup/macos*-build.log" }
        } finally { Remove-Job $macJob }
    }
}
if ($MacHost) {
    # Normalize Git's Windows line endings: this file is executed by Apple's Bash.
    $installer = (Get-Content -Raw (Join-Path $PSScriptRoot 'install-snow-shot-macos.sh')).Replace("`r`n", "`n")
    [IO.File]::WriteAllText((Join-Path $releaseDirectory 'setup/install-snow-shot-macos.sh'), $installer, [Text.UTF8Encoding]::new($false))
}
$githubAssets = @{}
$sparkleReports = @()
$nativeValidation = @()
foreach ($architecture in @('x64', 'arm64')) {
    $BuildDirectory = $buildDirectories[$architecture]
    $releasePreset = (Get-SnowWindowsTarget -Architecture $architecture).ReleasePreset
foreach ($edition in @('Full', 'Mini')) {
    $product = Get-SnowShotEdition $edition $architecture
    $packages = @()
    foreach ($variant in $product.Variants) {
        $kinds = if ($variant -eq 'portable') { @('portable') } else { @('installer', 'update') }
        foreach ($kind in $kinds) {
            $suffix = if ($kind -eq 'installer') { '.exe' } elseif ($kind -eq 'update') { '-update.zip' } else { '.zip' }
            $base = "$($product.Product)-$Version-windows-$architecture-$variant"
            $source = Join-Path $BuildDirectory "$base$suffix"
            $manifestSuffix = if ($kind -eq 'update') { '-update.manifest.json' } else { '.manifest.json' }
            $manifest = Get-Content -Raw (Join-Path $BuildDirectory "$base$manifestSuffix") | ConvertFrom-Json
            if ($manifest.PackageVersion -cne $Version -or $manifest.Variant -cne $variant) { throw 'Mixed package versions or variants.' }
            if ($kind -eq 'installer' -and ($manifest.Preset -cne $releasePreset -or
                -not $manifest.StaticCrt -or -not $manifest.StaticQt -or $manifest.Architecture -cne $architecture)) {
                throw 'Only audited static Windows release installers may be published.'
            }
            $descriptor = if ($kind -eq 'installer') { $manifest.Installer } else { $manifest.Archive }
            $hash = (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($hash -cne $descriptor.Sha256 -or (Get-Item -LiteralPath $source).Length -ne $descriptor.Bytes) { throw 'Package audit manifest mismatch.' }
            $nativeValidation += Assert-SnowShotNativeValidation -Manifest $manifest -ArtifactPath $source -Platform "windows-$architecture" -ProofDirectory $NativeValidationDirectory -SkipArm64NativeValidation:$SkipArm64NativeValidation
            $path = "setup/$($product.Product)_windows-$architecture-$variant$suffix"
            Copy-Item -LiteralPath $source -Destination (Join-Path $releaseDirectory $path)
                $githubDirectory = Join-Path $releaseDirectory 'github-assets'
                $null = New-Item -ItemType Directory -Force -Path $githubDirectory
                $githubPackage = Join-Path $githubDirectory "$base$suffix"
                Copy-Item -LiteralPath (Join-Path $releaseDirectory $path) -Destination $githubPackage
                $githubAssets["$base$suffix"] = $githubPackage
                $manifestPath = Join-Path $BuildDirectory "$base$manifestSuffix"
                $githubManifest = Join-Path $githubDirectory "$base$manifestSuffix"
                Copy-Item -LiteralPath $manifestPath -Destination $githubManifest
                $githubAssets["$base$manifestSuffix"] = $githubManifest
                $sum = (Get-Content -Raw -LiteralPath "$source.sha256").Trim() -split '\s+'
                if ($sum[0].ToLowerInvariant() -cne $hash) { throw 'Package checksum sidecar mismatch.' }
                [IO.File]::WriteAllText("$githubPackage.sha256", "$hash  $base$suffix`n", [Text.UTF8Encoding]::new($false))
                $githubAssets["$base$suffix.sha256"] = "$githubPackage.sha256"
            $package = [ordered]@{ variant = $variant; kind = $kind; path = $path; size = $descriptor.Bytes; sha256 = $hash }
            if ($kind -ne 'installer') {
                $package.files = @($manifest.InstallFiles | ForEach-Object {
                    [ordered]@{ path = $_.Path.Replace('\', '/'); size = $_.Bytes; sha256 = $_.Sha256 }
                })
            }
            $packages += $package
        }
    }
    $payload = [Text.Encoding]::UTF8.GetBytes(([ordered]@{ schema = 1; product = $product.Product; version = $Version;
        publishedAt = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ'); platform = "windows-$architecture"; packages = $packages } |
        ConvertTo-Json -Depth 12 -Compress))
    $rsa = [Security.Cryptography.RSA]::Create()
    try {
        $rsa.ImportFromPem((Get-Content -Raw -LiteralPath $SigningKeyPath))
        $public = $rsa.ExportParameters($false)
        $modulus = [Convert]::ToBase64String($public.Modulus)
        $exponent = [Convert]::ToBase64String($public.Exponent)
        $key = @((Get-Content -Raw $publicKeys | ConvertFrom-Json).keys | Where-Object { $_.modulus -ceq $modulus -and $_.exponent -ceq $exponent })
        if ($rsa.KeySize -ne 3072 -or $key.Count -ne 1) { throw 'The signing key does not match an embedded public key.' }
        $signature = $rsa.SignData($payload, [Security.Cryptography.HashAlgorithmName]::SHA256, [Security.Cryptography.RSASignaturePadding]::Pss)
        if (-not $rsa.VerifyData($payload, $signature, [Security.Cryptography.HashAlgorithmName]::SHA256, [Security.Cryptography.RSASignaturePadding]::Pss)) { throw 'Signature self-verification failed.' }
        [ordered]@{ schema = 1; keyId = $key[0].id; payload = [Convert]::ToBase64String($payload); signature = [Convert]::ToBase64String($signature) } |
            ConvertTo-Json -Compress | Set-Content -LiteralPath (Join-Path $releaseDirectory $product.Feed) -Encoding utf8NoBOM
    } finally { $rsa.Dispose() }
    # PSS signatures contain random salt. Reuse the authenticated published envelope
    # when its version and complete package contract are identical, making retries idempotent.
    $published = $null
    # Prefer an existing GitHub envelope for retries; the compiled auditor below
    # authenticates it and the complete package contract before any upload.
    $githubRelease = Get-SnowGitHubRelease $GitHubRepository $Version
    if ($githubRelease -and @($githubRelease.assets | Where-Object { $_.name -ceq $product.Feed }).Count -eq 1) {
        $existing = Get-SnowGitHubAsset $GitHubRepository $Version $product.Feed (Join-Path $releaseDirectory "existing-github-$edition-$architecture")
        $published = [IO.File]::ReadAllBytes($existing)
    }
    if ($published) {
            $previousEnvelope = [Text.Encoding]::UTF8.GetString($published) | ConvertFrom-Json
            $previousPayload = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($previousEnvelope.payload)) | ConvertFrom-Json
            if ($previousPayload.version -cne $Version -or
                ($previousPayload.packages | ConvertTo-Json -Depth 12 -Compress) -cne ($packages | ConvertTo-Json -Depth 12 -Compress)) {
                throw 'This version is already published with different packages. Increase SNOW_SHOT_VERSION.'
            }
            # The compiled auditor below verifies this envelope before anything is uploaded.
            [IO.File]::WriteAllBytes((Join-Path $releaseDirectory $product.Feed), $published)
    }
    $helperName = if ($edition -eq 'Mini') { 'snow-shot-mini-updater' } else { 'snow-shot-updater' }
    $auditor = Join-Path $buildDirectories[$hostArchitecture] "$($product.Executable)/Release/$helperName.exe"
    $auditErrors = Join-Path $releaseDirectory "audit-errors-$edition-$architecture.log"
    $auditArguments = @('--audit-release', '--platform', "windows-$architecture", '--static-only')
    $audit = Start-Process -FilePath $auditor -ArgumentList ($auditArguments + @('--directory', "`"$releaseDirectory`"",
        '--manifest', "`"$(Join-Path $releaseDirectory $product.Feed)`"")) -WindowStyle Hidden -PassThru -RedirectStandardError $auditErrors
    if (-not $audit.WaitForExit(300000) -or $audit.ExitCode -ne 0) {
        if (-not $audit.HasExited) { $audit.Kill() }
        $detail = if (Test-Path -LiteralPath $auditErrors) { (Get-Content -LiteralPath $auditErrors -TotalCount 20) -join ' ' } else { '' }
        throw "The compiled updater rejected the release signature, archive, or startup probe. $detail"
    }
    $githubAssets[$product.Feed] = Join-Path $releaseDirectory $product.Feed
}
}
$auditor = Join-Path $buildDirectories[$hostArchitecture] 'snow_shot/Release/snow-shot-updater.exe'
$miniAuditor = Join-Path $buildDirectories[$hostArchitecture] 'snow_shot_mini/Release/snow-shot-mini-updater.exe'
if ($AuditOnly) {
    Write-Output "Audited Snow Shot $Version without staging or publishing. Signed release: $releaseDirectory"
    return
}
    if ($MacHost) {
        foreach ($package in $macPackages) {
            $prefix = $package.Product
            $assetArchitecture = $package.AssetArchitecture
            $name = "$prefix-$Version-macos-$assetArchitecture.dmg"
            $path = Join-Path $releaseDirectory $name
            Copy-Item -LiteralPath (Join-Path $releaseDirectory "setup/${prefix}_macos-$assetArchitecture.dmg") -Destination $path
            $hash = (Get-FileHash $path -Algorithm SHA256).Hash.ToLowerInvariant()
            [IO.File]::WriteAllText("$path.sha256", "$hash  $name`n", [Text.UTF8Encoding]::new($false))
            $sparkleReport = $path -replace '\.dmg$', '.sparkle.json'
            Copy-Item -LiteralPath (Join-Path $releaseDirectory "setup/${prefix}_macos-$assetArchitecture.sparkle.json") -Destination $sparkleReport
            $sparkleReports += $sparkleReport
            $githubAssets[$name] = $path
            $githubAssets["$name.sha256"] = "$path.sha256"
        }
        $githubAssets['install-snow-shot-macos.sh'] = Join-Path $releaseDirectory 'setup/install-snow-shot-macos.sh'
    }
    # The remote tag must refer to this checkout, including when reusing a CI draft.
    $head = (& git -C $repo rev-parse HEAD).Trim()
    if ($LASTEXITCODE -ne 0) { throw 'Cannot resolve source commit.' }
    $tag = "v${Version}_snow-shot"
    $tagCommit = (Invoke-SnowGitHub @('api', "repos/$GitHubRepository/commits/$tag", '--jq', '.sha')).Trim()
    if ($tagCommit -cne $head) { throw 'GitHub release tag does not match the audited source checkout.' }
    $localManifestPath = Join-Path $releaseDirectory 'local-release.json'
    if (-not $SkipGitee) {
        # Preserve every local audit input for retries. GitHub receives the full asset
        # set; the Gitee publisher selects only update and installer downloads.
        $sharedDirectory = Join-Path $releaseDirectory 'github-assets'
        $null = New-Item -ItemType Directory -Force -Path $sharedDirectory
        $descriptors = foreach ($name in $githubAssets.Keys) {
            $path = Join-Path $sharedDirectory $name
            if ([IO.Path]::GetFullPath($githubAssets[$name]) -cne [IO.Path]::GetFullPath($path)) {
                Copy-Item -LiteralPath $githubAssets[$name] -Destination $path
            }
            @{ name = $name; path = $path; size = (Get-Item -LiteralPath $path).Length;
                sha256 = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant() }
        }
        @{ schema = 1; tag = $tag; sourceCommit = $head; title = "Snow Shot $Version"; nativeValidation = $nativeValidation;
            body = [IO.File]::ReadAllText($ReleaseNotesPath); assets = @($descriptors); sparkleReports = @($sparkleReports) } |
            ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $localManifestPath -Encoding utf8NoBOM
        $validationArguments = @(if ($SkipArm64NativeValidation) { '--skip-arm64-native-validation' })
        & python (Join-Path $PSScriptRoot 'publish-snow-shot-gitee-release.py') --manifest $localManifestPath --auditor $auditor --mini-auditor $miniAuditor --prepare-homebrew @validationArguments
        if ($LASTEXITCODE -ne 0) { throw 'Local distribution preparation failed before publication.' }
        $localRelease = Get-Content -Raw -LiteralPath $localManifestPath | ConvertFrom-Json
        $githubAssets = @{}
        foreach ($asset in $localRelease.assets) { $githubAssets[$asset.name] = $asset.path }
    }
    Publish-SnowGitHubRelease $GitHubRepository $Version $githubAssets (Join-Path $releaseDirectory 'verify-github') -NotesPath $ReleaseNotesPath
    if ($sparkleReports.Count -gt 0) {
        $feedArguments = @($sparkleReports | ForEach-Object { '--report'; $_ })
        & python (Join-Path $PSScriptRoot 'publish-snow-shot-sparkle.py') --host github @feedArguments
        if ($LASTEXITCODE -ne 0) { throw 'GitHub Sparkle appcast publication failed after package verification.' }
    }
    if (-not $SkipGitee) {
        & python (Join-Path $PSScriptRoot 'publish-snow-shot-gitee-release.py') --manifest $localManifestPath --auditor $auditor --mini-auditor $miniAuditor @validationArguments
        if ($LASTEXITCODE -ne 0) { throw "Local Gitee publication failed. Retry with the audited manifest: $localManifestPath" }
    }
Write-Output "Published and verified Snow Shot $Version on $destinations."
if ($DeployWebsite) {
    & (Join-Path $PSScriptRoot 'publish-snow-shot-website.ps1') -Version $Version -WebsiteDirectory $WebsiteDirectory
}
