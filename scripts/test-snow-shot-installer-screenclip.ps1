# SPDX-License-Identifier: GPL-3.0-or-later
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$compiler = "${env:ProgramFiles(x86)}\NSIS\makensis.exe"
$fixture = Join-Path $repo 'snow_shot\tests\installer_screenclip_tests.nsi'
$build = Join-Path $repo 'build\installer-screenclip-plugins'
& cmake -S (Join-Path $repo 'snow_shot\packaging\folder-picker') -B $build -G 'Visual Studio 18 2026' -A Win32
if ($LASTEXITCODE -ne 0) { throw 'Could not configure the installer registration plug-in.' }
& cmake --build $build --config Release --target SnowShotProtocol
if ($LASTEXITCODE -ne 0) { throw 'Could not build the installer registration plug-in.' }
foreach ($edition in @(
    @{ Key = 'SnowShot'; Name = 'Snow Shot'; Exe = 'snow_shot' },
    @{ Key = 'SnowShotMini'; Name = 'Snow Shot Mini'; Exe = 'snow_shot_mini' }
)) {
    $id = [guid]::NewGuid().ToString('N')
    $output = Join-Path $repo "build\installer-screenclip-$id.exe"
    & $compiler /V2 "/DPLUGIN_DIR=$build\Release" "/DOUTPUT=$output" "/DTEST_ID=$id" "/DSNOW_SHOT_SCREENCLIP_KEY=$($edition.Key)" `
        "/DSNOW_SHOT_INSTALLER_PRODUCT_NAME=$($edition.Name)" "/DSNOW_SHOT_INSTALLER_EXECUTABLE=$($edition.Exe)" $fixture
    if ($LASTEXITCODE -ne 0) { throw 'Screen clipping installer fixture failed to compile.' }
    $test = Start-Process -FilePath $output -WindowStyle Hidden -Wait -PassThru
    if ($test.ExitCode -ne 0) { throw "$($edition.Name) registration failed at step $($test.ExitCode)." }
    Remove-Item -LiteralPath $output
    Write-Output "$($edition.Name) registration, relocation and cleanup passed."
}
