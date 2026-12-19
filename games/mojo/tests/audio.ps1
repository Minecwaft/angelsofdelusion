$ErrorActionPreference = 'Stop'
$cue = (Get-Item -LiteralPath 'games/mojo/rom/Mojo! (USA).cue').FullName
$bin = './build/release/bin'
& "$PSScriptRoot/../../../cmake/with-test-output.ps1" -Name mojo-audio -Test {
    param($scratch)
    $out = $scratch.FullName
    function Confirm-AudioImage {
        & "$bin/norma_tool.exe" hash $cue --physical --expect e7a984d318b291aa76c18be31fb79638
        if ($LASTEXITCODE) { throw 'Physical disc mismatch' }
    }
    function Get-AudioDigest([string]$Path) {
        $row = & xxhsum -H128 -- ($Path.Replace('\','/'))
        if ($LASTEXITCODE) { throw 'Checksum failed' }
        return ($row -split ' ')[0]
    }
    Confirm-AudioImage
    & "$bin/mojo_disc.exe" audio $cue --verify --output "$out/verify.txt"
    if ($LASTEXITCODE) { throw 'Audio verification failed' }
    $report = Get-Content -Raw "$out/verify.txt"
    foreach ($pair in @(@('flags  0 ',35),@('flags  1 ',33),@('flags 17 ',18),@('CONFIRMED music',12),@('pitch 1877/4096',86))) {
        if ([regex]::Matches($report,$pair[0]).Count -ne $pair[1]) { throw "Corpus mismatch $pair" }
    }
    $expected = @{3501='f279a65da73e2c48816bd6fa547a2c21';3513='87de8402134d84ae6c21d5261df2540b';3570='e759e5ecc9dce47709bcb24f70d0195f'}
    foreach ($id in $expected.Keys) {
        if ($report -cnotmatch "(?m)^RESOURCE_$id +.*?(\d+) ch .*?(\d+) frames .*\n.*pcm $($expected[$id]) +wav ([a-f0-9]{32})") { throw "Decode mismatch $id" }
        $channels = [int]$Matches[1]
        $frames = [long]$Matches[2]
        $hash = $Matches[3]
        $path = "$out/$id.wav"
        & "$bin/mojo_disc.exe" audio $cue --resource $id --output $path
        if ($LASTEXITCODE -or (Get-AudioDigest $path) -cne $hash) { throw "WAV mismatch $id" }
        $bytes = [IO.File]::ReadAllBytes($path)
        if ([Text.Encoding]::ASCII.GetString($bytes,0,4) -cne 'RIFF' -or
            [Text.Encoding]::ASCII.GetString($bytes,8,8) -cne 'WAVEfmt ' -or
            [Text.Encoding]::ASCII.GetString($bytes,36,4) -cne 'data' -or
            [BitConverter]::ToUInt32($bytes,4) -ne $bytes.Length-8 -or
            [BitConverter]::ToUInt32($bytes,40) -ne $bytes.Length-44 -or
            [BitConverter]::ToUInt16($bytes,20) -ne 1 -or [BitConverter]::ToUInt16($bytes,34) -ne 16 -or
            [BitConverter]::ToUInt32($bytes,24) -ne 48000 -or [BitConverter]::ToUInt16($bytes,22) -ne $channels -or
            $bytes.Length -ne 44+2*$channels*[Math]::Ceiling($frames*4096/1877)) { throw "Invalid WAV $id" }
    }
    $tracks = @(& "$bin/mojo_audio_demo.exe" $cue --list-tracks)
    if ($LASTEXITCODE -or $tracks.Count -ne 12) { throw 'Music list mismatch' }
    foreach ($id in 3570,3575,3581,3578,3576,3582,3579,3577,3583,3580,3572,3574) {
        if ($tracks -cnotcontains "music $id" -or $report -cnotmatch "(?m)^RESOURCE_$id +CONFIRMED music +flags 17 ") {
            throw "Missing music reference $id"
        }
    }
    & "$bin/mojo_disc.exe" audio $cue --resource 3513 --source-rate --output "$out/source.wav"
    if ($LASTEXITCODE) { throw 'Source export failed' }
    $source = [IO.File]::ReadAllBytes("$out/source.wav")
    if ($source.Length -ne 44+14812*2 -or [BitConverter]::ToUInt32($source,24) -ne 21996) {
        throw 'Source WAV rate or length mismatch'
    }
    foreach ($n in 1,2) {
        $stats = & "$bin/mojo_audio_demo.exe" $cue --track 3570 --scenario comparison --duration 30 --offline "$out/mix$n.wav" --check-stages --stats
        if ($LASTEXITCODE -or $stats[-1] -notmatch '^frames 1440000 .* rejected 0 late 0 stale 0 missing frames 0 .* lost replies 0 tail overflow 0$') {
            throw 'Offline render failed or lost input'
        }
        $stats
    }
    if ((Get-AudioDigest "$out/mix1.wav") -cne (Get-AudioDigest "$out/mix2.wav")) { throw 'Mixes differ' }
    Confirm-AudioImage
    Write-Output "Verified all 86 sounds and repeated 30-second mix"
}
