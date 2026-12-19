param(
    [Parameter(Mandatory)][ValidatePattern('^[a-zA-Z0-9_-]+$')][string]$Name,
    [switch]$Reuse
)
$ErrorActionPreference = 'Stop'
$parent = (Resolve-Path -LiteralPath "$PSScriptRoot/..").Path
foreach ($component in '.local','runs',$Name) {
    $path = Join-Path $parent $component
    $exists = Test-Path -LiteralPath $path
    if (!$exists) { [void][IO.Directory]::CreateDirectory($path) }
    $item = Get-Item -LiteralPath $path -Force
    if (!$item.PSIsContainer -or $item.LinkType -or $item.Parent.FullName -ne $parent) {
        throw "Expected a local output directory at $path"
    }
    $parent = $item.FullName
}
$marker = Join-Path $path '.disposable'
if (!$exists) {
    [IO.File]::WriteAllText($marker, $Name)
} elseif (!(Test-Path -LiteralPath $marker -PathType Leaf) -or [IO.File]::ReadAllText($marker) -cne $Name) {
    throw "Refusing to reuse an unmarked directory at $path"
}
$files = @(Get-ChildItem -LiteralPath $path -Force)
foreach ($file in $files) {
    if ($file.PSIsContainer -or $file.LinkType -or
        ($file.Name -ne '.disposable' -and $file.Extension -notin '.md','.csv','.log','.txt','.err','.json','.asm')) {
        throw "Unexpected item in generated results at $($file.FullName)"
    }
}
if (!$Reuse) {
    foreach ($file in $files) {
        if ($file.Name -ne '.disposable') { Remove-Item -LiteralPath $file.FullName }
    }
}
$path
