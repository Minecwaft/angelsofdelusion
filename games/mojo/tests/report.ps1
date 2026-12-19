$ErrorActionPreference = 'Stop'
$inputCue = (Get-Item -LiteralPath 'games/mojo/rom/Mojo! (USA).cue').FullName
$tool = './build/release/bin/mojo_disc.exe'
& "$PSScriptRoot/../../../cmake/with-test-output.ps1" -Name mojo-report -Test {
    param($scratch)
    $folder = $scratch
    function Confirm-MojoImage {
        & ./build/release/bin/norma_tool.exe hash $inputCue --physical --expect e7a984d318b291aa76c18be31fb79638
        if ($LASTEXITCODE) { throw 'Physical image mismatch' }
    }
    Confirm-MojoImage
    # Two identical neutral frames should compress to one run, then replay as two updates.
    $movie = Join-Path $folder.FullName 'neutral.p2m'
    $map = Join-Path $folder.FullName 'neutral.frames'
    $data = [byte[]]::new(570 + 2 * 36)
    $data[0] = 1
    $data[561] = 2
    foreach ($offset in 570,606) {
        ([byte[]](255,255,128,128,128,128)).CopyTo($data, $offset)
    }
    [IO.File]::WriteAllBytes($movie, $data)
    [IO.File]::WriteAllLines($map, [string[]]('0','1'))
    $runs = @(& $tool capture $movie --frames $map)
    if ($LASTEXITCODE -or $runs.Count -ne 2 -or $runs[1] -notmatch '^0 2 0 0000 ') { throw 'Capture conversion failed' }
    $updates = @(& $tool replay $inputCue $movie --frames $map --trace | ConvertFrom-Csv)
    if ($LASTEXITCODE -or $updates.Count -ne 2 -or $updates[0].frame -ne '0' -or $updates[1].tick -ne '2') {
        throw 'Replay trace failed'
    }
    $full = Join-Path $folder.FullName 'full.txt'
    $repeat = Join-Path $folder.FullName 'repeat.txt'
    foreach ($name in 'full','quick','research','repeat') {
        $file = Join-Path $folder.FullName "$name.txt"
        $command = if ($name -eq 'research') { 'research' } else { 'report' }
        $extra = @()
        if ($name -eq 'quick') { $extra += '--quick' }
        & $tool $command $inputCue --output $file @extra
        if ($LASTEXITCODE) { throw "Failed $name run" }
        $text = [IO.File]::ReadAllText($file)
        if (!$text.Contains('STATUS   COMPLETE') -or $text -match '(?m)^.{133}' -or
            [regex]::Matches($text,'(?m)^  RESOURCE_\d{4} ').Count -ne 3801 -or
            [regex]::Matches($text,'(?m)^  RESOURCE_\d{4}_CHILD_\d+').Count -ne 2779) {
            throw "Incomplete or misformatted $name"
        }
        if ($name -eq 'quick' -and ($text.Contains('metadata sample') -or $text.Contains('CONFIRMED ROLE'))) {
            throw 'Quick mode leaked revision-dependent results'
        }
    }
    if (![Linq.Enumerable]::SequenceEqual([IO.File]::ReadAllBytes($full),[IO.File]::ReadAllBytes($repeat))) {
        throw 'Repeated reports differ'
    }
    $text = [IO.File]::ReadAllText($full)
    $checks = @(
        '55,666 sectors','Logical 114,003,968   Physical 130,926,432','Verified copies\s+4','4,123 symbols read',
        '57\s+1\s+/SYSTEM\.CNF;1\s+Lookup[^\n]+\s+#1\s+LBA 23\.',
        '940,252\s+1\s+/SLUS_207\.41;1\s+Lookup[^\n]+\s+#1\s+LBA 24\.',
        '266,817\s+1\s+/IOPRP271\.IMG;1\s+Lookup[^\n]+\s+#1\s+LBA 484\.',
        '112,437,248\s+1\s+/RESOURCE\.REZ;1\s+Lookup[^\n]+\s+#1\s+LBA 615\.',
        'RESOURCE_0001\s+1\s+0\s+6,144\s+6,656[\s\S]{1,360}produced 6,641\s+consumed 4,269[\s\S]{1,120}c408a1b7d8fd02de6430ab3b3da6f5cc',
        'GROUP RESOURCE_0102\s+[^\n]*14 slots','RESOURCE_0102_CHILD_006\s+42\s+782,336',
        'RESOURCE_0102_CHILD_007\s+43\s+784,384','RESOURCE_0052_CHILD_007\s+43\s+432,128',
        '39 reviewed associations\s+0 conflicts','104 associations','19 original names',
        '262\s+child slots 2779\s+empty children 913\s+decoded 1853'
    )
    foreach ($pattern in $checks) {
        if ($text -cnotmatch $pattern) { throw "Missing evidence for $pattern" }
    }
    if ([regex]::Matches($text,'(?m)^      stored +[0-9a-f]{32}').Count -ne 2318 -or
        [regex]::Matches($text,'(?m)^      decoded +[0-9a-f]{32}').Count -ne 1853) {
        throw 'Missing payload checksums'
    }
    Confirm-MojoImage
    Write-Output 'Mojo reference inventory passed'

    function Invoke-MojoCheck {
        param([string]$Command,[string]$Destination,[string[]]$Options)
        & $tool $Command $inputCue --output (Join-Path $folder.FullName $Destination) @Options
        if ($LASTEXITCODE) { throw "$Command $Options failed" }
    }
    function Read-MojoReport([string]$Name) {
        $text = [IO.File]::ReadAllText((Join-Path $folder.FullName $Name))
        if ($text -notmatch 'STATUS   COMPLETE\s*$' -or $text -match '(?m)^.{133}') { throw "Incomplete $Name" }
        return $text
    }
    Invoke-MojoCheck stages stages.txt
    $stages = Read-MojoReport stages.txt
    if ([regex]::Matches($stages,'(?m)^\s*\d+\s+\d+\s+\d+ ').Count -ne 228 -or
        !$stages.Contains('World 1\Stage 1\Variation A')) { throw 'Stage replay mismatch' }
    foreach ($id in 50,51,52,102) {
        Invoke-MojoCheck stage "$id.txt" @('--group',"$id",'--gather')
        $group = Read-MojoReport "$id.txt"
        if ($id -eq 102 -and ($group -notmatch '13 x 13' -or $group -notmatch 'instances 3')) { throw 'Stage mismatch' }
    }
    foreach ($section in 'groups','names','taxonomy','unknown','validation','coverage') {
        Invoke-MojoCheck report "$section.txt" @('--section',$section)
        $null = Read-MojoReport "$section.txt"
    }
    Invoke-MojoCheck report gathered.txt @('--section','taxonomy','--gather')
    $tax = Read-MojoReport taxonomy.txt
    if ($tax -cne (Read-MojoReport gathered.txt) -or !$tax.Contains('2056 payloads   262 groups   913 empty slots')) {
        throw 'Read strategies disagree'
    }
    $expected = @(
        'c408a1b7d8fd02de6430ab3b3da6f5cc','d8080704659008500719cb429b181161',
        '0f4f7500f3e5374f61876c05d5e86a3e','ef5632ca50ce3f35342226a975e1af1c',
        'e01316b8cd7ce9ba597087d236376a30','680af335ef0a0cacdcbbaf6d4924533e',
        'd49377e0df00e3cd1e912603e3dbb5c8','7902e12e53668e81127b4c7860a9eb06'
    )
    foreach ($i in 1..8) {
        if ($tax -cnotmatch "(?m)^RESOURCE_000$i +1 .+$($expected[$i-1])$") { throw "Resource $i mismatch" }
    }
    $split = Join-Path $folder.FullName 'sections'
    & $tool report $inputCue --split $split
    if ($LASTEXITCODE) { throw 'Split report failed' }
    $index = Read-MojoReport 'sections/INDEX.txt'
    $parts = foreach ($n in 1..15) {
        $file = '{0:D2}.txt' -f $n
        $part = Read-MojoReport "sections/$file"
        $item = Get-Item -LiteralPath (Join-Path $split $file)
        $hash = ((& xxhsum -H128 ($item.FullName.Replace('\','/'))) -split ' ')[0]
        $lines = [regex]::Matches($part,"\n").Count
        if ($index -cnotmatch "$file +$lines rows +$($item.Length) bytes +$hash") { throw "Index mismatch $file" }
        $part.Replace("  STATUS   COMPLETE`n",'')
    }
    if (($parts -join '') -cne ($text -replace '  STATUS   COMPLETE +\|.*\s*$','')) { throw 'Split report differs' }
    Invoke-MojoCheck textures previews
    $manifest = Read-MojoReport 'previews/manifest.txt'
    if (!$manifest.Contains('893 payloads') -or (Get-ChildItem "$folder/previews/*.png").Count -ne 893) { throw 'Preview count' }
    $pngs = @(Get-ChildItem "$folder/previews/*.png")
    $seen = @{}
    foreach ($line in $manifest.Split([char]10)) {
        if ($line -cmatch '^(RESOURCE_\d+(?:_CHILD_\d+)?) .+ ([a-f0-9]{32})$') {
            $seen.Add($Matches[1],$Matches[2])
        }
    }
    if ($seen.Count -ne $pngs.Count) { throw 'Manifest count mismatch' }
    for ($offset=0; $offset -lt $pngs.Count; $offset+=64) {
        $batch = $pngs[$offset..([Math]::Min($offset+63,$pngs.Count-1))] | ForEach-Object { $_.FullName.Replace('\','/') }
        $rows = & xxhsum -H128 -- @batch
        if ($LASTEXITCODE -or $rows.Count -ne $batch.Count) { throw 'Cannot verify previews' }
        foreach ($row in $rows) {
            if ($row -cnotmatch '^([a-f0-9]{32})  .*/(RESOURCE_\d+(?:_CHILD_\d+)?)\.png$' -or
                $seen[$Matches[2]] -cne $Matches[1]) { throw "PNG checksum mismatch $row" }
        }
    }
    Invoke-MojoCheck texture single.png @('--group','50','--child','5')
    if (![Linq.Enumerable]::SequenceEqual([IO.File]::ReadAllBytes("$folder/single.png"),
        [IO.File]::ReadAllBytes("$folder/previews/RESOURCE_0050_CHILD_005.png"))) { throw 'Single texture mismatch' }
    Confirm-MojoImage
    Write-Output 'Mojo offline pipeline passed'
}
