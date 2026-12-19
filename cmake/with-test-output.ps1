param(
    [Parameter(Mandatory)][ValidateSet('mojo-audio','mojo-launch','mojo-report','norma-cli','packaging','sources')][string]$Name,
    [Parameter(Mandatory)][scriptblock]$Test
)
$ErrorActionPreference = 'Stop'
$scratch = [IO.Directory]::CreateTempSubdirectory("aod-$Name-")
try {
    & $Test $scratch
} finally {
    $path = (Resolve-Path -LiteralPath $scratch.FullName).Path
    $parent = [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetTempPath())
    if ($path -ne $scratch.FullName -or $scratch.Parent.FullName -ne $parent -or
        (Get-Item -LiteralPath $path -Force).LinkType -or
        (Get-ChildItem -LiteralPath $path -Force -Recurse -Attributes ReparsePoint)) {
        throw "Unexpected temporary path $path"
    }
    Remove-Item -LiteralPath $path -Force -Recurse
}
