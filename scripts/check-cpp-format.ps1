[CmdletBinding()]
param(
    [switch]$Fix
)

$ErrorActionPreference = "Stop"
$workspaceRoot = Split-Path -Parent $PSScriptRoot
$projects = @(
    "ant_design_qt",
    "snow-crates",
    "snow-draw-engine",
    "snow_draw_qt",
    "snow_image",
    "snow_shot"
)
$extensions = @(".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".mm")
$files = foreach ($project in $projects) {
    # Enumerate each project in its own Git context, including the drawing submodules.
    $projectRoot = Join-Path $workspaceRoot $project
    git -C $projectRoot ls-files --cached --others --exclude-standard -- . |
        Where-Object { $extensions -contains [System.IO.Path]::GetExtension($_).ToLowerInvariant() } |
        ForEach-Object { Join-Path $projectRoot $_ }
    if ($LASTEXITCODE -ne 0) {
        throw "Unable to enumerate tracked C and C++ files in $project."
    }
}

foreach ($file in $files) {
    if ($Fix) {
        clang-format -i --style=file $file
    } else {
        clang-format --dry-run --Werror --style=file $file
    }
    if ($LASTEXITCODE -ne 0) {
        throw "clang-format failed for $file"
    }
}
