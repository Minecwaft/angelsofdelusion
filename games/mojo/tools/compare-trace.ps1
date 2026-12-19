param(
    [Parameter(Mandatory)][ValidateSet('clear','retry')][string]$Run,
    [string]$Reference = (Join-Path $PSScriptRoot '../out/reference'),
    [string]$Image = (Join-Path $PSScriptRoot '../rom/Mojo! (USA).cue')
)
$ErrorActionPreference = 'Stop'
$tool = Join-Path $PSScriptRoot '../../../build/release/bin/mojo_disc.exe'
$movie = @(foreach ($suffix in 'p2m2','p2m') {
    $path = Join-Path $Reference "$Run.$suffix"
    if (Test-Path -LiteralPath $path -PathType Leaf) { $path }
})
if ($movie.Count -ne 1) { throw "Expected one $Run movie" }
$map = Join-Path $Reference "$Run.frames"
$samples = Get-Item -LiteralPath (Join-Path $Reference "$Run.csv")
if ($samples.Length -gt 8MB) { throw 'Checkpoint file exceeds 8 MiB' }
$rows = @(& $tool replay $Image $movie[0] --frames $map --trace | ConvertFrom-Csv)
if ($LASTEXITCODE -or !$rows.Count) { throw 'Replay failed or ended before the last mapped input' }
function Read-Number([string]$Value) {
    $v = [double]::Parse($Value,[Globalization.NumberStyles]::Float,[Globalization.CultureInfo]::InvariantCulture)
    if (![double]::IsFinite($v)) { throw "Invalid measurement $Value" }
    return $v
}
$count = 0
$prior = 0
$maxError = 0
foreach ($sample in Import-Csv -LiteralPath $samples.FullName) {
    $tick = [uint32]::Parse($sample.tick)
    if ($tick -le $prior -or $tick -gt $rows.Count) { throw "Unexpected checkpoint tick $tick" }
    $prior = $tick
    $row = $rows[$tick-1]
    foreach ($key in 'frame','ms','red','restart','clear') {
        if ([uint32]::Parse($sample.$key) -ne [uint32]$row.$key) {
            throw "Tick $tick $key expected $($sample.$key), got $($row.$key)"
        }
    }
    $square = 0
    foreach ($key in 'x','y','z') {
        $diff = (Read-Number $sample.$key) - (Read-Number $row.$key)
        $square += $diff*$diff
    }
    $distance = [math]::Sqrt($square)
    if ($distance -gt 0.192) { throw "Tick $tick position error $distance exceeds 1% of radius" }
    $maxError = [math]::Max([double]$maxError,$distance)
    ++$count
}
if (!$count) { throw 'No reference observations' }
Write-Output "$count checkpoints matched, maximum center error $maxError. Review missing events and camera separately."
