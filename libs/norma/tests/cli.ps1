$ErrorActionPreference='Stop'
& "$PSScriptRoot/../../../cmake/with-test-output.ps1" -Name norma-cli -Test {
    param($scratch)
    $root = $scratch.FullName
    $tool='./build/release/bin/norma_tool.exe'
    & ./build/release/bin/norma_verify.exe --fixtures $root
    if ($LASTEXITCODE -or (Test-Path "$root/partial*")) { throw 'Fixture publication failed' }

    function Test-CommandResult([int]$status,[string[]]$arguments) {
        $value=& $tool --json @arguments 2> "$root/stderr.log"
        if ($LASTEXITCODE -ne $status -or !$value) { throw "Unexpected result for $arguments ($LASTEXITCODE) $value" }
        $value | ConvertFrom-Json
    }

    $iso="$root/test.iso"
    $cue="$root/test.cue"
    $dest=Join-Path $root ('output '+[char]0x65E5+'.bin')
    $original=[IO.File]::ReadAllBytes($iso)
    $expected=(Test-CommandResult 0 @('hash',$iso,'--physical')).xxh128
    if ($expected -cnotmatch '^[0-9a-f]{32}$') { throw 'Invalid digest' }
    $a=Test-CommandResult 0 @('hash',$iso,'--physical','--expect',$expected.ToUpperInvariant())
    $b=Test-CommandResult 0 @('hash',$cue,'--logical')
    if ($a.xxh128 -ne $b.xxh128) { throw 'Logical hashes disagree' }
    foreach ($image in $iso,$cue) {
        foreach ($op in 'tree','list','info') { $null=Test-CommandResult 0 @($op,$image) }
        $null=Test-CommandResult 0 @('verify',$image,'--full')
        $entry=Test-CommandResult 0 @('stat',$image,'sub/a.bin')
        if ($entry[0].bytes -ne 2050 -or $entry[0].extents -ne 2) { throw 'Incorrect virtual file' }
    }
    foreach ($ext in 'tm2','vag','elf') { $null=Test-CommandResult 0 @('inspect',"$root/test.$ext") }
    $hash=Test-CommandResult 0 @('hash',$cue,'--file','sub/a.bin')
    $null=Test-CommandResult 0 @('extract',$cue,'sub/a.bin','--output',$dest)
    $null=Test-CommandResult 1 @('extract',$cue,'sub/a.bin','--output',$dest)
    $null=Test-CommandResult 1 @('extract',$iso,'sub/a.bin','--output',$iso)
    $null=Test-CommandResult 1 @('info',"$root/absent.iso")
    $null=Test-CommandResult 2 @('hash',$iso)
    $null=Test-CommandResult 3 @('inspect',$iso)
    $null=Test-CommandResult 4 @('stat',$iso,'../a')
    $null=Test-CommandResult 5 @('hash',$iso,'--physical','--expect',('0'*32))
    $null=Test-CommandResult 2 @('hash',$iso,'--physical','--expect',('0'*64))
    $null=Test-CommandResult 2 @('hash',$iso,'--physical','--expect',('x'*32))
    Set-Content "$root/large.cue" ('x'*65537) -Encoding ascii
    $null=Test-CommandResult 6 @('info',"$root/large.cue")
    [byte[]]$payload=$original[(21*2048)..(22*2048-1)] + $original[(23*2048)..(23*2048+1)]
    if (![Linq.Enumerable]::SequenceEqual($original,[IO.File]::ReadAllBytes($iso)) -or
        $hash.xxh128 -ne (Test-CommandResult 0 @('hash',$iso,'--file','sub/a.bin')).xxh128 -or
        ![Linq.Enumerable]::SequenceEqual($payload,[IO.File]::ReadAllBytes($dest)) -or
        (Test-Path "$root/*.norma-part")) { throw 'Publication or cleanup failure' }
    Write-Output 'Norma CLI verification passed'

    $id1=Test-CommandResult 0 @('fingerprint',$iso)
    $id2=Test-CommandResult 0 @('fingerprint',$cue)
    if ($id1.digest -ne $id2.digest -or $id1.components -ne 1) { throw 'Incorrect metadata sample' }
    $null=Test-CommandResult 4 @('verify',$cue,'--path-tables')

    $report=Join-Path $root ('inventory '+[char]0x65E5+'.txt')
    $null=Test-CommandResult 0 @('report',$iso,'--output',$report)
    $full=[IO.File]::ReadAllText($report)
    $null=Test-CommandResult 1 @('report',$iso,'--output',$report)
    $null=Test-CommandResult 0 @('report',$iso,'--output',$report,'--overwrite')
    if ($full -cne [IO.File]::ReadAllText($report) -or !$full.Contains('STATUS   COMPLETE') -or
        !$full.Contains('Single owner 47,104   Shared 0   Unreferenced 2,048   Logical 49,152   Physical 49,152') -or
        ($full.Split([char]10) | Where-Object { $_.Length -gt 132 })) { throw 'Full report mismatch' }
    $null=Test-CommandResult 0 @('report',$cue,'--quick','--output',$report,'--overwrite')
    $quick=[IO.File]::ReadAllText($report)
    if ($quick.Contains('metadata sample') -or !$quick.Contains('metadata only') -or
        !$quick.Contains('example data.bin')) { throw 'Quick report mismatch' }
    $null=Test-CommandResult 2 @('report',$iso,'--quick','--quick','--output',$report)
    foreach ($item in $cue,"$root/example data.bin") {
        $bytes=[IO.File]::ReadAllBytes($item)
        $null=Test-CommandResult 1 @('report',$cue,'--output',$item,'--overwrite')
        if (![Linq.Enumerable]::SequenceEqual($bytes,[IO.File]::ReadAllBytes($item))) { throw 'Source replaced' }
    }
    $null=Test-CommandResult 1 @('report',$iso,'--output',$iso,'--overwrite')
    if ((Test-Path "$root/*.norma-part") -or ![Linq.Enumerable]::SequenceEqual($original,[IO.File]::ReadAllBytes($iso))) {
        throw 'Report publication failure'
    }
    Write-Output 'Report generation and source protection passed'

    # A malformed recognized container must produce a partial report and keep unrelated rows.
    $damaged=Join-Path $root 'damaged.iso'
    $modified=$original.Clone()
    [Text.Encoding]::ASCII.GetBytes('TIM2').CopyTo($modified,21*2048)
    $modified[21*2048+4]=4
    [IO.File]::WriteAllBytes($damaged,$modified)
    $null=Test-CommandResult 4 @('report',$damaged,'--output',$report,'--overwrite')
    $partial=[IO.File]::ReadAllText($report)
    if (!$partial.Contains('STATUS   PARTIAL') -or !$partial.Contains('/B.;2')) { throw 'Missing partial inventory' }
}
