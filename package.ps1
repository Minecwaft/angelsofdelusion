#requires -Version 7.0
[CmdletBinding(DefaultParameterSetName='Select')]
param(
    [Parameter(Position=0,ParameterSetName='Select')][string]$Game,
    [Parameter(Mandatory,ParameterSetName='List')][switch]$List,
    [Parameter(Mandatory,ParameterSetName='All')][switch]$All
)

$ErrorActionPreference = 'Stop'
Push-Location -LiteralPath $PSScriptRoot
try {
    if (!(Test-Path -LiteralPath 'build/release/build.ninja')) {
        & cmake --preset release | Out-Host
        if ($LASTEXITCODE) { throw 'Release configuration failed' }
    }
    if (!$All) {
        # Let Ninja regenerate stale CMake metadata before reading the catalog.
        $log = & cmake --build --preset package
        if ($LASTEXITCODE) { throw "Could not list packages`n$($log -join [Environment]::NewLine)" }
        $games = @(Import-Csv -LiteralPath 'build/release/games/packages.tsv' -Delimiter "`t" -Header Id,Name)
        if (!$games.Count) { throw 'No playable games registered' }
        if ($List) { $games; return }
        if (!$Game) {
            for ($i=0; $i -lt $games.Count; ++$i) {
                Write-Host ("{0}. {1} ({2})" -f ($i+1),$games[$i].Name,$games[$i].Id)
            }
            Write-Host "$($games.Count+1). All"
            $Game = (Read-Host 'Select game').Trim()
        }
        $index = 0
        if ([int]::TryParse($Game,[ref]$index)) {
            if ($index -eq $games.Count+1) { $Game='all' }
            elseif ($index -ge 1 -and $index -le $games.Count) { $Game=$games[$index-1].Id }
        }
        if ($Game -eq 'all') { $All=$true }
        elseif ($Game -notin $games.Id) { throw "Unknown selection '$Game'. Choose $($games.Id -join ', ') or -All." }
    }
    if ($All) { & cmake --build --preset package-all }
    else { & cmake --build --preset package --target "package_$($Game.ToLowerInvariant())" }
    if ($LASTEXITCODE) { throw "Packaging failed with exit code $LASTEXITCODE" }
} finally {
    Pop-Location
}
