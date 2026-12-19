param([Parameter(Mandatory)][string]$Executable)
$ErrorActionPreference='Stop'

function Run-Test([string[]]$Arguments=@(),[string[]]$Flags=@(),[long]$Expected=0,[switch]$Stdout){
  $start=[Diagnostics.ProcessStartInfo]::new($Executable)
  $start.UseShellExecute=$false;$start.RedirectStandardOutput=$true;$start.RedirectStandardError=$true
  foreach($arg in $Arguments){[void]$start.ArgumentList.Add($arg)}
  foreach($key in [Environment]::GetEnvironmentVariables().Keys){if("$key".StartsWith('MADI_TEST_')){$start.Environment.Remove("$key")|Out-Null}}
  foreach($flag in $Flags){$start.Environment["MADI_TEST_$flag"]='1'}
  $process=[Diagnostics.Process]::new();$process.StartInfo=$start
  [void]$process.Start();$out=$process.StandardOutput.ReadToEndAsync();$err=$process.StandardError.ReadToEndAsync()
  if(!$process.WaitForExit(60000)){ $process.Kill($true);throw "madi_tests timed out: $Arguments" }
  $text=($(if($Stdout){$out}else{$err})).GetAwaiter().GetResult().Replace("`r`n","`n")
  $code=[long]([uint64]([long]$process.ExitCode -band 0xffffffffL))
  if($code -ne $Expected){throw "Expected exit $Expected, got $code for '$Arguments' $Flags. $($text.Substring(0,[Math]::Min(1500,$text.Length)))"}
  return $text
}
function Require([string]$Text,[string[]]$Needles,[string]$What){
  foreach($needle in $Needles){if(!$Text.Contains($needle)){throw "$What is missing: $needle`n$($Text.Substring(0,[Math]::Min(1500,$Text.Length)))"}}
}
function Count([string]$Text,[string]$Needle){ return $Text.Split($Needle).Count-1 }

$original=@('--exclude-tag','feature')
foreach($reporter in @('stderr')){
  $base=$original+@('--reporter',$reporter)
  $normal=Run-Test $base
  if($normal -notmatch 'passed=7 failed=0' -or @($normal.TrimEnd() -split "`n").Count -ne 1){throw "${reporter}: normal summary mismatch"}
  $verbose=Run-Test ($base+'--verbose')
  $starts=@($verbose -split "`n"|Where-Object{$_ -match 'LogTestStart '}|ForEach-Object{($_ -split 'LogTestStart ',2)[1]})
  if($starts.Count -ne 7 -or (($starts -join "`n") -cne (@($starts|Sort-Object -CaseSensitive) -join "`n")) -or "$starts" -notmatch 'name=runner_case' -or "$starts" -match 'Hidden'){throw "${reporter}: verbose suite listing mismatch"}
  if((Count $verbose 'LogTestEnd ') -ne 7){throw "${reporter}: verbose end records missing"}

  $failures=Run-Test $base -Flags @('FAILURES') -Expected 1
  Require $failures @('passed=3 failed=4 failed_assertions=3 exceptions=2','owned exception text','unknown C++ exception') "${reporter} failures"
  Require (Run-Test $base -Flags @('FAILURES') -Expected 1 -Stdout) @('continued after EXPECT') "${reporter} continues after EXPECT"
  Require $failures @('LogTestValues left=1 right=9','LogTestValues left=1 right=42') "${reporter} failure values"
  $source=Get-Content -LiteralPath (Join-Path $PSScriptRoot 'cases.cppm') -Raw
  $expressions=@('n  /* spelling */ ==  9',"(n ==`n            42)")
  $expressions+="match(frame) {`n        case {Snapshot: [auto tick, _]} if (tick > 100) => true;`n        case _ => false;`n    }"
  foreach($expression in $expressions){
    $position=$source.IndexOf('madi::EXPECT!('+$expression,[StringComparison]::Ordinal)
    if($position -lt 0){throw "test expression absent from source: $expression"}
    $line=1+($source.Substring(0,$position).Split("`n").Count-1)
    $location="cases.cppm line=$line expression="
    Require $failures @($location,($location+$expression+"`n")) "${reporter} exact expression"
  }

  $burst=Run-Test $base -Flags @('BURST') -Expected 1
  if((Count $burst 'LogTestFail ') -ne 3600 -or !$burst.Contains('failed_assertions=3600') -or $burst.Contains('doro dropped') -or $burst.Contains('dropped_worker_assertions')){throw "${reporter}: burst assertions did not drain correctly"}
  if((Run-Test $base -Flags @('COMBINED') -Expected 1) -notmatch 'passed=6 failed=1 failed_assertions=1 exceptions=1'){throw "${reporter}: combined case mismatch"}
  if((Run-Test $base -Flags @('FAULT') -Expected 0xc0000005L) -match 'LogTestSummary'){throw "${reporter}: fault case unexpectedly logged a summary"}
}

$largeStderr=Run-Test ($original+@('--reporter','stderr')) -Flags @('LARGE') -Expected 1
Require $largeStderr @('passed=5 failed=2 failed_assertions=1 exceptions=1',('exception='+('x'*150000)+"`n"),('expression=false && "'+('z'*70000)+'"')) 'stderr large fields'

Run-Test @('--unknown') -Expected 2|Out-Null
Run-Test @('--reporter','nope') -Expected 2|Out-Null
Run-Test @('--repeat','0') -Expected 2|Out-Null
$list=Run-Test @('--list') -Stdout
$names=@($list.TrimEnd() -split "`n")
if($names.Count -ne 28 -or !$list.Contains("Features/add(1, 2, 3) [feature]`n") -or !$list.Contains("Network/Rollback`n") -or !$list.Contains("Features/width<short int> [feature]`n")){throw "list mismatch`n$list"}
if((Run-Test @('--reporter','stderr','--filter','Features/add*')) -notmatch 'passed=2 failed=0'){throw 'filter mismatch'}
if((Run-Test @('--reporter','stderr','--filter','-Features/*')) -notmatch 'passed=7 failed=0'){throw 'exclusion filter mismatch'}
if((Run-Test @('--reporter','stderr','--filter','Features/positive\(1\)')) -notmatch 'passed=1 failed=0'){throw 'escaped filter mismatch'}
if((Run-Test @('--reporter','stderr','--tag','feature','--exclude-tag','feature')) -notmatch 'passed=0 failed=0'){throw 'tag mismatch'}
if((Run-Test ($original+@('--reporter','stderr','--repeat','3'))) -notmatch 'passed=21 failed=0'){throw 'repeat mismatch'}
$order={param($t) @($t -split "`n"|Where-Object{$_ -match 'LogTestStart '}) -join "`n"}
$shuffledA=Run-Test ($original+@('--reporter','stderr','--verbose','--shuffle','--seed','7'))
$shuffledB=Run-Test ($original+@('--reporter','stderr','--verbose','--shuffle','--seed','7'))
if((& $order $shuffledA) -cne (& $order $shuffledB) -or !$shuffledA.Contains('seed=7')){throw 'shuffle is not reproducible from its seed'}
if((& $order $shuffledA) -ceq (& $order (Run-Test ($original+@('--reporter','stderr','--verbose'))))){throw 'shuffle did not change the order'}

Require (Run-Test @('--help') -Stdout) @('usage: runner','--filter PATTERN','--shard INDEX/COUNT') 'help'
$feature=@('--tag','feature','--reporter','stderr')
if((Run-Test $feature) -notmatch 'passed=21 failed=0 failed_assertions=0 exceptions=0'){throw 'feature suite did not pass'}
$values=Run-Test ($feature+@('--filter','Features/decompose','--filter','Features/require','--filter','Features/match')) -Flags @('VALUES') -Expected 1
Require $values @(
  'passed=0 failed=3 failed_assertions=10 exceptions=0',
  "expression=n + 1 == 42`nLogTestValues left=2 right=42`n",
  'LogTestValues left="abc" right="ab\"d"',
  'LogTestValues left=Snapshot{tick=3, unused=4} right=Snapshot{tick=1, unused=2}',
  'LogTestValues left=Color::red right=Color::blue',
  'LogTestValues left=1 right=5',
  'LogTestValues left=[1, 2, 3] right=[1, 2]',
  'LogTestValues left=nullopt right=optional(7)',
  'LogTestMatch pattern={.value: _} value=error(errc::no_such_file_or_directory)'
) 'decomposed values'
if($values.Contains('expression=calls == 1') -or $values.Contains('after REQUIRE')){throw 'decomposition evaluated twice or REQUIRE continued'}

$deaths=Run-Test ($feature+@('--filter','Features/wrong death')) -Flags @('DEATHS') -Expected 1
Require $deaths @('LogTestDeath suite=Features name=wrong death expected=exit:4 actual=0','passed=0 failed=1') 'wrong death'
$timeout=Run-Test ($feature+@('--filter','Features/timeout')) -Flags @('TIMEOUT') -Expected 1
Require $timeout @('LogTestTimeout suite=Features name=timeout ms=3000','timeouts=1') 'timeout'
$overflow=Run-Test ($feature+@('--filter','Features/overflow')) -Flags @('OVERFLOW') -Expected 1
Require $overflow @('failed_assertions=5000','dropped_worker_assertions=904') 'worker overflow'
$contract=Run-Test ($feature+@('--filter','Features/contract','--isolate')) -Flags @('CONTRACT') -Expected 1
Require $contract @('LogTestContract suite=Features name=contract','predicate=x > 0','LogTestFault suite=Features name=contract status=0xC0000409') 'contract violation'

foreach($mode in @(@('--isolate'),@('--isolate=each'),@('--jobs','4'))){
  if((Run-Test (@('--reporter','stderr')+$mode)) -notmatch 'passed=28 failed=0'){throw "$mode did not run every case"}
  $fault=Run-Test ($original+@('--reporter','stderr')+$mode) -Flags @('FAULT') -Expected 1
  Require $fault @('LogTestFault suite=General name=evaluation status=0xC0000005','passed=6 failed=1','faults=1') "$mode fault resume"
}
# Without isolation a native fault keeps its status, and failures buffered before it still
# reach stderr through the unhandled-exception filter.
$crash=Run-Test @('--reporter','stderr','--filter','Features/decompose','--filter','General/evaluation') -Flags @('VALUES','FAULT') -Expected 0xc0000005L
Require $crash @('LogTestValues left=nullopt right=optional(7)') 'crash flush'
$total=0
foreach($i in 0..2){
  $shard=Run-Test @('--reporter','stderr','--shard',"$i/3")
  if($shard -notmatch 'passed=(\d+) failed=0'){throw "shard $i failed"}
  $total+=[int]$Matches[1]
}
if($total -ne 28){throw "shards ran $total cases, not 28"}

$junitDir=Join-Path ([IO.Path]::GetTempPath()) ("madi-junit-"+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $junitDir|Out-Null
try{
  function Read-Junit([string]$Name){
    $path=Join-Path $junitDir $Name
    if(!(Test-Path -LiteralPath $path)){throw "junit file $Name was not written"}
    return [xml](Get-Content -LiteralPath $path -Raw -Encoding utf8)
  }
  Run-Test ($original+@('--reporter','junit','--output',(Join-Path $junitDir 'pässed-測試.xml')))|Out-Null
  $doc=Read-Junit 'pässed-測試.xml'
  $root=$doc.testsuites
  if($root.tests -ne '7' -or $root.failures -ne '0' -or $root.errors -ne '0'){throw "junit passing totals: $($root.OuterXml)"}
  if(@($root.testsuite).Count -ne 4 -or @($root.testsuite.testcase).Count -ne 7 -or !(@($root.testsuite.testcase.name) -contains 'runner_case')){throw 'junit passing structure mismatch'}

  Run-Test ($original+@('--reporter','junit','--output',(Join-Path $junitDir 'failed.xml'))) -Flags @('FAILURES') -Expected 1|Out-Null
  $root=(Read-Junit 'failed.xml').testsuites
  if($root.tests -ne '7' -or $root.failures -ne '2' -or $root.errors -ne '2'){throw "junit failure totals: tests=$($root.tests) failures=$($root.failures) errors=$($root.errors)"}
  $evaluation=@($root.testsuite.testcase|Where-Object{$_.name -eq 'evaluation'})[0]
  if(@($evaluation.failure).Count -ne 2 -or !$evaluation.failure[0].'#text'.Contains("left=1`nright=9") -or $evaluation.failure[0].message -ne 'n  /* spelling */ ==  9'){throw 'junit failure details mismatch'}
  if(!(@($root.testsuite.testcase.error.message) -contains 'owned exception text')){throw 'junit exception text missing'}

  # Death and timeout cases still run alone in a child; the verdicts land in the file.
  Run-Test @('--tag','feature','--reporter','junit','--output',(Join-Path $junitDir 'features.xml'))|Out-Null
  $root=(Read-Junit 'features.xml').testsuites
  if($root.tests -ne '21' -or $root.failures -ne '0' -or $root.errors -ne '0'){throw "junit feature totals: $($root.tests)/$($root.failures)/$($root.errors)"}
  Run-Test @('--tag','feature','--reporter','junit','--output',(Join-Path $junitDir 'death.xml'),'--filter','Features/wrong death') -Flags @('DEATHS') -Expected 1|Out-Null
  $death=(Read-Junit 'death.xml').testsuites.testsuite.testcase
  if($death.failure.type -ne 'death' -or $death.failure.message -ne 'expected exit:4, actual 0'){throw 'junit wrong death mismatch'}

  Require (Run-Test @('--reporter','junit','--isolate') -Expected 2) @('cannot run under --isolate') 'junit isolation refusal'
}finally{ Remove-Item -LiteralPath $junitDir -Recurse -Force }
Write-Host 'madi behavior checks passed'
