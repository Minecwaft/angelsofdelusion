param(
    [switch]$Compare,
    [string]$States = (Join-Path $PSScriptRoot '../out/reference/states'),
    [string]$Image = (Join-Path $PSScriptRoot '../rom/Mojo! (USA).cue')
)
$ErrorActionPreference = 'Stop'
$tool = Join-Path $PSScriptRoot '../../../build/release/bin/mojo_disc.exe'
$archives = @(Get-ChildItem -LiteralPath $States -Filter '*.p2s' -File | Sort-Object Name)
if (!$archives.Count) { throw "No save states in $States" }
foreach ($state in $archives) {
    Write-Output $state.Name
    if ($Compare) {
        & $tool compare-state $Image --file $state.FullName
    } else {
        & $tool state $Image --file $state.FullName --summary
    }
    if ($LASTEXITCODE) { throw "Unverified snapshot $($state.Name)" }
}
