param([switch]$Preview)
$ErrorActionPreference = 'Stop'
$cue = (Get-Item -LiteralPath 'games/mojo/rom/Mojo! (USA).cue').FullName
$bin = (Get-Item -LiteralPath 'build/release/bin').FullName
& "$PSScriptRoot/../../../cmake/with-test-output.ps1" -Name mojo-launch -Test {
    param($scratch)
    $dir = $scratch.CreateSubdirectory('Mojo test Ω').FullName
    $tool = Join-Path $dir 'koyuki.exe'
    $pack = Join-Path $dir 'mojo.aod'
    Copy-Item -LiteralPath "$bin/koyuki.exe" -Destination $tool
    & $tool mojo $cue
    if ($LASTEXITCODE -or !(Test-Path -LiteralPath $pack -PathType Leaf)) { throw 'Default cook failed' }
    $stamp = [IO.File]::GetLastWriteTimeUtc($pack)
    & $tool mojo $cue
    if ($LASTEXITCODE -ne 1) { throw 'Existing pack was not protected' }
    & $tool mojo $pack --output $pack --overwrite
    if ($LASTEXITCODE -ne 2) { throw 'Input and output collision accepted' }
    & $tool mojo "$dir/missing.cue" --overwrite
    if ($LASTEXITCODE -ne 1 -or [IO.File]::GetLastWriteTimeUtc($pack) -ne $stamp) { throw 'Failed cook modified pack' }
    & $tool mojo $cue --overwrite --output $pack
    if ($LASTEXITCODE) { throw 'Explicit recook failed' }
    Push-Location -LiteralPath $dir
    try {
        & "$bin/mojo_bench.exe" --pack-cost
        if ($LASTEXITCODE) { throw 'Mapped stream or allocation check failed' }
        & "$bin/mojo_bench.exe" --pack-parity
        if ($LASTEXITCODE) { throw 'Serial reference mismatch' }
        if ($Preview) {
            & "$bin/mojo_frame_bench.exe" startup $pack
            if ($LASTEXITCODE) { throw 'Movie to title startup failed' }
            foreach ($scene in 'title','stage-idle','debug','golf-tee') {
                $world = if ($scene -eq 'golf-tee') { 11 } else { 1 }
                & "$bin/mojo_frame_bench.exe" preview $pack --output "$dir/$scene.png" --stage $world 1 --scene $scene
                if ($LASTEXITCODE) { throw "Pack preview failed for $scene" }
            }
        }
    } finally { Pop-Location }
}
