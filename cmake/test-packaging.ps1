#requires -Version 7.0
using namespace System.IO
using namespace System.IO.Compression

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
& "$PSScriptRoot/with-test-output.ps1" -Name packaging -Test {
    param($scratch)
    $root = [Directory]::CreateDirectory((Join-Path $scratch.FullName 'package tests')).FullName
    $launcher = Join-Path $root 'package.ps1'
    Copy-Item -LiteralPath "$repo/package.ps1" -Destination $launcher
    $presets = Get-Content -Raw -LiteralPath "$repo/CMakePresets.json" | ConvertFrom-Json
    @{
        version = $presets.version
        configurePresets = @(@{name='release'; generator='Ninja'; binaryDir='${sourceDir}/build/release'})
        buildPresets = @($presets.buildPresets | Where-Object name -In 'package','package-all')
    } | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath "$root/CMakePresets.json"

    # Imported executables exercise registration without building any workspace title.
    $project = @'
cmake_minimum_required(VERSION 4.4)
project(package_test LANGUAGES NONE)
find_program(POWERSHELL7_EXECUTABLE NAMES pwsh REQUIRED)
find_program(CMAKE_STRIP NAMES strip REQUIRED)
include("@MODULE@")
foreach(id IN ITEMS alpha beta cooker)
  add_executable(${id}_main IMPORTED)
  set_property(TARGET ${id}_main PROPERTY IMPORTED_LOCATION "${CMAKE_STRIP}")
endforeach()
stack_game_package(beta DISPLAY_NAME "Beta!" TARGET beta_main)
stack_game_package(alpha DISPLAY_NAME "Alpha Game" TARGET alpha_main TOOLS cooker_main
  FILES "notices/a.txt" "${CMAKE_SOURCE_DIR}/notice.txt")
stack_package_catalog()
'@
    $project = $project.Replace('@MODULE@',"$PSScriptRoot/packaging.cmake".Replace('\','/'))
    [File]::WriteAllText("$root/CMakeLists.txt",$project)
    [File]::WriteAllText("$root/notice.txt",'first')
    $catalog = @(& $launcher -List)
    if ($catalog.Count -ne 2 -or ($catalog.Id -join ',') -cne 'alpha,beta' -or (Test-Path "$root/dist")) {
        throw 'Catalog discovery failed'
    }
    $invalid = & pwsh -NoProfile -File $launcher unknown 2>&1
    if (!$LASTEXITCODE -or "$invalid" -notmatch 'alpha, beta' -or (Test-Path "$root/dist")) {
        throw "Unknown game selection failed: $invalid"
    }

    $selection = '1' | & pwsh -NoProfile -File $launcher
    $dir = "$root/dist/alpha"
    $portable = "$dir/portable"
    $archive = "$dir/alpha.zip"
    if ($LASTEXITCODE -or ![File]::Exists($archive) -or [Directory]::Exists("$root/dist/beta")) {
        throw "Picker packaged the wrong set: $selection"
    }
    [void][Directory]::CreateDirectory("$portable/saves")
    [File]::WriteAllText("$portable/saves/slot.bin",'progress')
    [File]::WriteAllText("$portable/disc.cue",'local disc')
    [File]::WriteAllText("$portable/alpha.aod",'local pack')
    [File]::WriteAllText("$portable/local.txt",'keep')
    [File]::WriteAllText("$root/notice.txt",'updated')
    & $launcher -All
    if (![File]::Exists("$root/dist/beta/beta.zip") -or [File]::ReadAllText("$portable/notices/a.txt") -cne 'updated') {
        throw 'Aggregate packaging did not refresh both titles'
    }
    $zip = [ZipFile]::OpenRead($archive)
    try {
        if (($zip.Entries.FullName | Sort-Object) -join ',' -cne 'alpha.exe,cooker_main.exe,notices/a.txt') {
            throw 'ZIP differs from declared files'
        }
    } finally { $zip.Dispose() }

    $manifest = "$root/build/release/alpha-package.tsv"
    $original = [File]::ReadAllText($manifest)
    $before = [File]::ReadAllBytes($archive)
    $binary = [File]::ReadAllBytes("$portable/alpha.exe")
    $tool = (Get-Command strip.exe).Source
    function Assert-PackageFailure([string]$Entries,[string]$ToolPath) {
        [File]::WriteAllText($manifest,$Entries)
        $result = & pwsh -NoProfile -File "$PSScriptRoot/package-game.ps1" -Game alpha -Manifest $manifest `
            -Strip $ToolPath -Distribution "$root/dist" 2>&1
        if (!$LASTEXITCODE) { throw "Unexpected package success: $result" }
        if (![Linq.Enumerable]::SequenceEqual($before,[File]::ReadAllBytes($archive)) -or
            ![Linq.Enumerable]::SequenceEqual($binary,[File]::ReadAllBytes("$portable/alpha.exe")) -or
            [File]::ReadAllText("$portable/notices/a.txt") -cne 'updated' -or
            (Get-ChildItem -LiteralPath $dir -Force -Filter '.package-*' -Directory)) {
            throw "Failed publication damaged the previous package: $result"
        }
    }
    foreach ($dest in '../escape','local.txt','notices/A.txt','saves/slot.bin','other.aod','game.cue','track.bin','game.iso') {
        Assert-PackageFailure "$original$dest`t$root/notice.txt`n" $tool
    }
    Assert-PackageFailure "${original}missing`t$root/absent`n" $tool
    Assert-PackageFailure "alpha.exe`t$root/notice.txt`n" $tool
    $locked = [File]::Open($archive,[FileMode]::Open,[FileAccess]::Read,[FileShare]::Read)
    try { Assert-PackageFailure "${original}new.txt`t$root/notice.txt`n" $tool }
    finally { $locked.Dispose() }
    if ([File]::Exists("$portable/new.txt")) { throw 'Rollback left an unpublished file' }

    # Changing the registration must refresh the catalog and retire obsolete owned files.
    [File]::WriteAllText("$root/CMakeLists.txt",$project.Replace('notices/a.txt','license.txt'))
    & $launcher alpha
    if ([File]::Exists("$portable/notices/a.txt") -or ![File]::Exists("$portable/license.txt") -or
        [File]::ReadAllText("$portable/local.txt") -cne 'keep' -or
        [File]::ReadAllText("$portable/saves/slot.bin") -cne 'progress' -or
        [File]::ReadAllText("$portable/alpha.aod") -cne 'local pack' -or
        [File]::ReadAllText("$portable/disc.cue") -cne 'local disc') { throw 'Portable refresh failed' }
    Write-Output 'Packaging regression checks passed'
}
