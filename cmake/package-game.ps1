#requires -Version 7.0
using namespace System.IO
using namespace System.IO.Compression

param(
    [Parameter(Mandatory)][ValidatePattern('^[a-z][a-z0-9_-]*$')][string]$Game,
    [Parameter(Mandatory)][string]$Manifest,
    [Parameter(Mandatory)][string]$Strip,
    [Parameter(Mandatory)][string]$Distribution
)
$ErrorActionPreference = 'Stop'

function Assert-PackagePath([string]$Name) {
    foreach ($part in $Name.Split('/')) {
        if (!$part -or $part.EndsWith('.') -or $part.EndsWith(' ') -or
            $part.IndexOfAny([Path]::GetInvalidFileNameChars()) -ge 0 -or
            $part -match '^(CON|AUX|NUL|PRN|COM[0-9]|LPT[0-9])(\.|$)') {
            throw "Invalid package path: $Name"
        }
    }
}

function Assert-NoLink([string]$Path) {
    $attributes = [FileInfo]::new($Path).Attributes
    if ($attributes -ne -1 -and ($attributes -band [FileAttributes]::ReparsePoint)) {
        throw "Refusing linked package path: $Path"
    }
}

function Get-PortablePath([string]$Name) {
    Assert-PackagePath $Name
    $path = $portable
    foreach ($part in $Name.Split('/')) {
        $path = [Path]::Combine($path,$part)
        Assert-NoLink $path
    }
    if ([Directory]::Exists($path)) { throw "Expected a file: $path" }
    return $path
}

Assert-PackagePath $Game
$root = [Path]::GetFullPath([Path]::Combine($Distribution,$Game))
$portable = [Path]::Combine($root,'portable')
$archive = [Path]::Combine($root,"$Game.zip")
$ownership = [Path]::Combine($root,'.package-files.txt')
$lockPath = [Path]::Combine($root,'.package.lock')
foreach ($path in $Distribution,$root,$portable,$archive,$ownership,$lockPath) { Assert-NoLink $path }

$files = [ordered]@{}
foreach ($line in [File]::ReadAllLines($Manifest)) {
    $name,$source = $line.Split("`t")
    Assert-PackagePath $name
    if ($name -match '\.(aod|cue|iso|bin)$' -or $source -match '\.(aod|cue|iso|bin)$') {
        throw "Local media cannot be packaged: $name"
    }
    if ($files.Contains($name)) { throw "Duplicate destination: $name" }
    if (![File]::Exists($source)) { throw "Missing package input: $source" }
    $files[$name] = $source
}
$exe = "$Game.exe"
if (!$files.Contains($exe) -or ![File]::Exists($Strip)) { throw "Missing executable or strip tool for $Game" }

[void][Directory]::CreateDirectory($root)
$lock = [FileStream]::new($lockPath,[FileMode]::CreateNew,[FileAccess]::Write,
    [FileShare]::None,4096,[FileOptions]::DeleteOnClose)
$work = [Path]::Combine($root,".package-$([guid]::NewGuid())")
$retain = $false
try {
    $old = @()
    if ([File]::Exists($ownership)) {
        $old = [File]::ReadAllLines($ownership)
        if ($exe -notin $old) { throw "Invalid ownership manifest: $ownership" }
    } elseif ([File]::Exists($archive)) {
        throw "Unmanaged archive already exists: $archive"
    }
    foreach ($name in $old) { [void](Get-PortablePath $name) }
    foreach ($name in $files.Keys) {
        $path = Get-PortablePath $name
        if ([File]::Exists($path) -and $name -notin $old) { throw "Unmanaged file already exists: $path" }
    }

    # Stage on the destination volume. Never enumerate the player's portable folder.
    $stage = [Path]::Combine($work,'payload')
    $zip = [Path]::Combine($work,'new.zip')
    $next = [Path]::Combine($work,'files.txt')
    foreach ($name in $files.Keys) {
        $dest = [Path]::Combine($stage,$name)
        [void][Directory]::CreateDirectory([Path]::GetDirectoryName($dest))
        if ([Path]::GetExtension($name) -eq '.exe') {
            & $Strip --strip-all -o $dest $files[$name]
            if ($LASTEXITCODE -or !(Test-Path -LiteralPath $dest -PathType Leaf) -or !([FileInfo]::new($dest).Length)) {
                throw "Failed to strip $name"
            }
        } else {
            [File]::Copy($files[$name],$dest)
        }
    }
    [File]::WriteAllLines($next,[string[]]$files.Keys)
    [ZipFile]::CreateFromDirectory($stage,$zip,[CompressionLevel]::Optimal,$false)
    $check = [ZipFile]::OpenRead($zip)
    try {
        if ($check.Entries.Count -ne $files.Count) { throw 'Unexpected archive contents' }
        foreach ($name in $files.Keys) {
            $entry = $check.GetEntry($name)
            if (!$entry -or $entry.Length -ne [FileInfo]::new([Path]::Combine($stage,$name)).Length) {
                throw "Invalid archive entry: $name"
            }
        }
    } finally { $check.Dispose() }

    # Retain the previous managed files until the final ZIP rename succeeds.
    $saved = @{}
    $installed = [Collections.Generic.List[string]]::new()
    try {
        foreach ($name in $old) {
            $path = Get-PortablePath $name
            if ([File]::Exists($path)) {
                $backup = [Path]::Combine($work,"old-$($saved.Count)")
                [File]::Move($path,$backup)
                $saved[$path] = $backup
            }
        }
        foreach ($name in $files.Keys) {
            $path = Get-PortablePath $name
            [void][Directory]::CreateDirectory([Path]::GetDirectoryName($path))
            [File]::Move([Path]::Combine($stage,$name),$path)
            $installed.Add($path)
        }
        if ([File]::Exists($ownership)) {
            $backup = [Path]::Combine($work,'old.txt')
            [File]::Move($ownership,$backup)
            $saved[$ownership] = $backup
        }
        [File]::Move($next,$ownership)
        $installed.Add($ownership)
        [File]::Move($zip,$archive,$true)
    } catch {
        try {
            foreach ($path in $installed) { [File]::Delete($path) }
            foreach ($path in $saved.Keys) { [File]::Move($saved[$path],$path) }
        } catch {
            $retain = $true
            throw "Could not restore all files. Backups remain in $work. $_"
        }
        throw
    }
    Write-Output "$archive ($([FileInfo]::new($archive).Length) bytes)"
    Write-Output $portable
} finally {
    $lock.Dispose()
    if (!$retain -and [Directory]::Exists($work)) {
        Assert-NoLink $work
        [Directory]::Delete($work,$true)
    }
}
