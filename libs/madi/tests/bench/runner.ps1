param([Parameter(Mandatory)][string]$Executable)
$ErrorActionPreference = 'Stop'
$expected = @('alloc/heap','alloc/none','local/plain','math/dependent','math/shift(1, 3)','math/shift(2, 5)','math/typed<double>','math/typed<float>','memory/sum','memory/sum twice')
$separator = [Environment]::NewLine
function Invoke-Runner([string[]]$Arguments, [int]$ExpectedCode = 0) {
    $lines = @(& $Executable @Arguments 2>&1 | ForEach-Object { "$_" })
    $actualCode = $LASTEXITCODE
    if ($actualCode -ne $ExpectedCode) { throw "runner $Arguments exit $actualCode, expected $ExpectedCode. Output: $($lines -join $separator)" }
    return ,$lines
}
if (((Invoke-Runner @('--list')) -join $separator) -cne ($expected -join $separator)) { throw 'runner list differs from expected cases' }
$all = @((Invoke-Runner @()) | Where-Object { $_ -notlike '#*' } | ForEach-Object { ($_ -split '\s{2,}')[0] } | Sort-Object)
if (($all -join $separator) -cne (@($expected | Sort-Object) -join $separator)) { throw "runner failed to run every case: $all" }
$one = @((Invoke-Runner @('--case',$expected[4])) | Where-Object { $_ -notlike '#*' } | ForEach-Object { ($_ -split '\s{2,}')[0] })
if ($one.Count -ne 1 -or $one[0] -cne $expected[4]) { throw 'runner exact case selection failed' }
Invoke-Runner @('--case','math') 2 | Out-Null
Invoke-Runner @('--case','') 2 | Out-Null
Invoke-Runner @('--bogus') 2 | Out-Null
Invoke-Runner @('--reporter','absent') 2 | Out-Null
Invoke-Runner @('--list','--case',$expected[0]) 2 | Out-Null
Invoke-Runner @('--profile','absent','1') 2 | Out-Null
Invoke-Runner @('--profile',$expected[1],'0') 2 | Out-Null
$worker = Invoke-Runner @('--profile',$expected[1],'2048')
if ($worker.Count -ne 1 -or $worker[0] -notmatch '^MADI_BENCH_WORKER \d+ \d+ \d+ \d+$') { throw "profile run did not identify its worker: $worker" }
$fast = @('--min-time','50','--epochs','5')
$tagged = Invoke-Runner @('--list','--tag','memory')
if (($tagged -join ',') -cne 'memory/sum,memory/sum twice') { throw "--tag selected: $tagged" }
$untagged = Invoke-Runner @('--list','--exclude-tag','memory')
if ($untagged.Count -ne $expected.Count - 2 -or ($untagged -match '^memory/')) { throw "--exclude-tag selected: $untagged" }
$sum = @((Invoke-Runner (@('--case','memory/sum') + $fast)) | Where-Object { $_ -notlike '#*' })
if ($sum.Count -ne 1 -or $sum[0] -notmatch 'items/s  [\d.]+ [kMGT]?B/s$') { throw "throughput not reported: $sum" }
$paired = Invoke-Runner (@('--case','memory/sum twice') + $fast)
if (-not ($paired -cmatch '^memory/sum twice  .*median .+ (ns|us|ms|s)/op')) { throw "subject timing missing: $paired" }
if (-not ($paired -cmatch '^#   Baseline memory/sum  .+median .+ (ns|us|ms|s)/op')) { throw "baseline timing missing: $paired" }
if (-not ($paired -cmatch '^#   Paired time change: (\d+\.\d+% (less|more) time|same time at displayed precision) \(\d+\.\d+x baseline rate per call\)')) {
    throw "plain-language time change missing: $paired"
}
$worker = Invoke-Runner @('--profile','memory/sum twice','256')
if ($worker.Count -ne 1 -or $worker[0] -notmatch '^MADI_BENCH_WORKER ') { throw "profile of a relative case failed: $worker" }
function Measured([string[]]$Arguments, [int]$ExpectedCode = 0) {
    return ,@((Invoke-Runner $Arguments $ExpectedCode) | Where-Object { $_ -notlike '#*' })
}
if ((Invoke-Runner @('--help'))[0] -notlike 'usage: runner*') { throw '--help did not print the usage' }
$header = (Invoke-Runner (@('--case','local/plain') + $fast))[0]
if ($header -notmatch '^# .+ \| .+ \| (tsc|qpc) [\d.]+ GHz') { throw "environment header missing: $header" }
$globbed = Invoke-Runner @('--list','--filter','math/typed<*>')
if (($globbed -join ',') -cne 'math/typed<double>,math/typed<float>') { throw "--filter selected: $globbed" }
$excluded = Invoke-Runner @('--list','--filter','-math/*')
if ($excluded -match '^math/') { throw "--filter exclusion selected: $excluded" }
$repeated = Measured (@('--case','local/plain','--repeat','3') + $fast)
if ($repeated.Count -ne 3) { throw "--repeat ran $($repeated.Count) times" }
$fixed = Measured @('--case','math/dependent','--iterations','1000')
if ($fixed.Count -ne 1 -or $fixed[0] -notmatch ' 1000 measured calls') { throw "--iterations did not fix the count: $fixed" }
Invoke-Runner @('--cpu','99','--case','local/plain') 2 | Out-Null
$counted = Measured (@('--case','local/plain','--counters') + $fast)
if ($counted[0] -notmatch '  ctx \d+  [\d.]+ [kMGT]?cycles$') { throw "--counters not reported: $counted" }
# A relative pair bills only the subject: the allocating baseline's calls stay off its row.
$pairCounted = Measured (@('--case','alloc/none','--counters') + $fast)
if ($pairCounted[0] -notmatch '^alloc/none  .*  allocs 0 \(') { throw "--counters billed the baseline to the subject: $pairCounted" }
$heapCounted = Measured (@('--case','alloc/heap','--counters') + $fast)
if ($heapCounted[0] -notmatch '  allocs [1-9]\d* \(') { throw "--counters missed the baseline's allocations: $heapCounted" }
$csv = @((Invoke-Runner (@('--filter','math/shift*','--reporter','csv') + $fast)) | Where-Object { $_ -notlike '#*' })
$columns = ($csv[0] -split ',').Count
if ($csv[0] -notlike 'name,ns_per_op,*' -or $csv.Count -ne 3) { throw "csv output: $csv" }
# Quoted names (the args rows contain ", ") must not add fields.
foreach ($row in $csv[1..2]) {
    if ((($row -replace '"[^"]*"', 'x') -split ',').Count -ne $columns) { throw "csv row width differs: $row" }
}
$dir = Join-Path ([IO.Path]::GetTempPath()) "madi.bench-runner-$PID"
[IO.Directory]::CreateDirectory($dir) | Out-Null
try {
    $report = Join-Path $dir 'report-測試.csv'
    $quiet = Invoke-Runner (@('--case','local/plain','--reporter','csv','--output',$report) + $fast)
    if ($quiet.Count -or (Get-Content -LiteralPath $report).Count -ne 3) { throw '--output did not redirect the report' }
    $saved = Join-Path $dir 'base-é-測試.bin'
    Invoke-Runner (@('--filter','math/*','--save-baseline',$saved) + $fast) | Out-Null
    $size = (Get-Item -LiteralPath $saved).Length
    if ($size -ne 16 + 5 * 240 + 16) { throw "baseline size $size" }
    $compared = @(& $Executable (@('--filter','math/*','--baseline',$saved) + $fast) 2>&1)
    if ($LASTEXITCODE -notin 0, 1) { throw "baseline comparison exit $LASTEXITCODE" }
    if (@($compared | Where-Object { $_ -match '^#   Saved baseline [\d.]+ (ns|us|ms|s)/op  \|  .+  \|  (unchanged|faster|slower)$' }).Count -ne 5) { throw "baseline verdicts: $compared" }
    $missing = Invoke-Runner (@('--case','memory/sum','--baseline',$saved) + $fast)
    if (-not ($missing -cmatch '^#   Saved baseline missing for this case$')) { throw "missing baseline not reported: $missing" }
    Set-Content -LiteralPath (Join-Path $dir 'bad.bin') -Value 'not a baseline' -NoNewline
    Invoke-Runner @('--case','local/plain','--baseline',(Join-Path $dir 'bad.bin')) 2 | Out-Null
    # A flipped record byte fails the checksum.
    $bytes = [IO.File]::ReadAllBytes($saved)
    $bytes[40] = $bytes[40] -bxor 1
    [IO.File]::WriteAllBytes((Join-Path $dir 'flipped.bin'), $bytes)
    Invoke-Runner @('--case','local/plain','--baseline',(Join-Path $dir 'flipped.bin')) 2 | Out-Null
} finally {
    Remove-Item -LiteralPath $dir -Recurse -Force
}
# runner.commands: subcommands run before the runner parses its own options.
& $Executable --echo-count a b | Out-Null
if ($LASTEXITCODE -ne 4) { throw "--echo-count exit $LASTEXITCODE, expected 4" }
& $Executable --answer | Out-Null
if ($LASTEXITCODE -ne 42) { throw "--answer exit $LASTEXITCODE, expected 42" }
