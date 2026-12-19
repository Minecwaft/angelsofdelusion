param([switch]$Trace, [string]$Reference = (Join-Path $PSScriptRoot '../out/reference'))
$ErrorActionPreference = 'Stop'
$Reference = [IO.Path]::GetFullPath($Reference, $PWD.Path)
$converter = Join-Path $PSScriptRoot '../../../build/release/bin/mojo_disc.exe'
$missing = 0
$bad = 0
foreach ($run in 'clear','retry') {
    $movies = @(foreach ($extension in 'p2m2','p2m') {
        $candidate = Join-Path $Reference "$run.$extension"
        if (Test-Path -LiteralPath $candidate -PathType Leaf) { $candidate }
    })
    $map = Join-Path $Reference "$run.frames"
    if (!$movies.Count) {
        Write-Output "MISSING  $run.p2m2 or $run.p2m in $Reference"
        ++$missing
        continue
    }
    if ($movies.Count -gt 1) {
        Write-Output "CHECK  Both $run.p2m2 and $run.p2m exist. Keep only the intended movie in this folder."
        ++$bad
        continue
    }
    $movie = $movies[0]
    $name = [IO.Path]::GetFileName($movie)
    $file = [IO.File]::OpenRead($movie)
    try {
        $header = [byte[]]::new(570)
        if ($file.Length -lt 570 -or $file.Length -gt 64MB) {
            Write-Output "CHECK  $movie has an unsupported length. Keep the original."
            ++$bad
            continue
        }
        $file.ReadExactly($header,0,$header.Length)
        $count = [BitConverter]::ToUInt32($header,561)
        if ($header[0] -ne 1 -or $header[569] -gt 1 -or !$count -or
            ($file.Length - 570) % 36 -or $count * 36L -gt $file.Length - 570) {
            Write-Output "CHECK  $movie does not match the v1 layout. Stop recording in PCSX2 and check again."
            ++$bad
            continue
        }
        Write-Output "MOVIE OK  $name contains $count input frames"
        if ($Trace) {
            # Index the logical movie only. Frame zero may have uninitialized pad bytes.
            $row = [byte[]]::new(36)
            $previous = -1
            Write-Output 'frame held lx ly rx ry    (button or stick threshold change)'
            for ($i=0; $i -lt $count; ++$i) {
                $file.ReadExactly($row,0,36)
                if (!$i) { continue }
                $held = [BitConverter]::ToUInt16($row,0) -bxor 65535
                $mask = $held
                foreach ($j in 2..5) {
                    if ([math]::Abs([int]$row[$j] - 128) -ge 43) { $mask = $mask -bor (1 -shl (16+$j)) }
                }
                if ($mask -ne $previous) {
                    Write-Output ('{0,5} {1:x4} {2,3} {3,3} {4,3} {5,3}' -f $i,$held,$row[4],$row[5],$row[2],$row[3])
                }
                $previous = $mask
            }
        }
        if ($header[569]) {
            Write-Output "CHECK  Recording starts from a save state. Preserve its companion state and record from power-on for the fresh campaign."
            ++$bad
        }
    } finally {
        $file.Dispose()
    }
    if (!(Test-Path -LiteralPath $map -PathType Leaf)) {
        Write-Output "PENDING  $run.frames needs debugger timing. Keep $name intact."
        ++$missing
        continue
    }
    if (!(Test-Path -LiteralPath $converter -PathType Leaf)) {
        Write-Output 'PENDING  Build the converter from the repository root with cmake --build --preset mojo-disc'
        ++$missing
        continue
    }
    $result = & $converter capture $movie --frames $map
    if ($LASTEXITCODE) {
        Write-Output "CHECK  $run.frames failed conversion. $result"
        ++$bad
    } else {
        Write-Output "MAP OK  $run.frames passed the converter. Gameplay observations still need review."
    }
}
if ($bad) { exit 1 }
if ($missing) { Write-Output 'Incomplete evidence.' }
