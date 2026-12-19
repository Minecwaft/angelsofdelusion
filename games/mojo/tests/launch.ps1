$ErrorActionPreference = 'Stop'
$game = (Get-Item -LiteralPath "$PSScriptRoot/../../../build/release/bin/mojo_main.exe").FullName
& "$PSScriptRoot/../../../cmake/with-test-output.ps1" -Name mojo-launch -Test {
    param($scratch)
    $bin = $scratch.CreateSubdirectory('Game folder')
    $exe = Join-Path $bin.FullName 'mojo.exe'
    Copy-Item -LiteralPath $game -Destination $exe
    $cue = Join-Path $bin.FullName 'Mojo! (USA).cue'
    $log = Join-Path $scratch.FullName 'startup.txt'
    function Confirm-MojoExit([int]$Expected, [string]$Message, [string]$Argument) {
        $options = @{}
        if ($Argument) { $options.ArgumentList = $Argument }
        $process = Start-Process -FilePath $exe -WorkingDirectory $scratch.FullName -WindowStyle Hidden -Wait -PassThru @options -RedirectStandardOutput $log
        $text = [IO.File]::ReadAllText($log)
        if ($process.ExitCode -ne $Expected -or $text -notmatch $Message) {
            throw "Unexpected launch result for '$Argument' ($($process.ExitCode)) $text"
        }
    }
    foreach ($arg in '--cook','--help','--silent','--validate','--disc missing.cue','--headless','--stage 1 1','unexpected') {
        Confirm-MojoExit 2 'no launch arguments' $arg
    }

    $pack = Join-Path $bin.FullName 'mojo.aod'
    [IO.File]::WriteAllText((Join-Path $scratch.FullName 'mojo.aod'), 'invalid')
    [IO.File]::WriteAllText($cue, 'invalid')
    Confirm-MojoExit 1 'mojo.aod +missing'
    if (Test-Path -LiteralPath $pack) { throw 'Game created a pack' }
    [IO.File]::WriteAllText($pack, 'invalid')
    Confirm-MojoExit 1 'mojo.aod +corrupt'
    if ([IO.File]::ReadAllText($pack) -cne 'invalid') { throw 'Game modified a pack' }
    if ((Test-Path -LiteralPath "$bin/saves") -or (Test-Path -LiteralPath "$scratch/saves")) {
        throw 'Failed startup created a save directory'
    }
    Write-Output 'Mojo startup rejection and executable-relative media checks passed'
}
