param([Parameter(Mandatory)][string]$Objdump,[Parameter(Mandatory)][string]$Binary)
$ErrorActionPreference = 'Stop'
function Inspect-Loop([string]$Symbol) {
    $text = & $Objdump -d --no-show-raw-insn "--disassemble=$Symbol" $Binary 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0) { throw "objdump failed: $text" }
    $instructions = @()
    # objdump keeps printing the symbols that follow (as of binutils in UCRT64); stop at the
    # second symbol header so only the named function is inspected.
    $headers = 0
    foreach ($line in ($text -split "`r?`n")) {
        if ($line -match '^[0-9a-f]+ <.+>:$' -and ++$headers -gt 1) { break }
        if ($line -match '^\s*([0-9a-f]+):\s+(\w+)\s*([^\r\n]*)$') {
            $instructions += [pscustomobject]@{ Address=[Convert]::ToInt64($Matches[1],16); Op=$Matches[2]; Args=$Matches[3] }
        }
    }
    if (!$instructions.Count) { throw "$Symbol is missing from $Binary" }
    if (@($instructions | Where-Object { $_.Op -eq 'call' -and $_.Args -match '__cxa_(allocate_exception|free_exception|throw|rethrow|begin_catch|end_catch|call_terminate)|_Unwind_|std::terminate' }).Count) {
        throw "$Symbol calls into the exception runtime"
    }
    for ($i=0; $i -lt $instructions.Count; $i++) {
        $inst=$instructions[$i]
        if ($inst.Op -match '^j' -and $inst.Op -ne 'jmp' -and $inst.Args -match '^([0-9a-f]+)') {
            $dest=[Convert]::ToInt64($Matches[1],16)
            if ($dest -ge $inst.Address) { continue }
            $loop=@($instructions | Where-Object { $_.Address -ge $dest -and $_.Address -le $inst.Address })
            if ($loop.Count -lt 3 -or @($loop | Where-Object { $_.Op -match '^(call|rdts|syscall|jmp|lfence)' }).Count) { throw "$Symbol has an unexpected hot loop" }
            Write-Output $Symbol
            $loop | ForEach-Object { Write-Output ("  {0:x}  {1} {2}" -f $_.Address,$_.Op,$_.Args) }
            return
        }
    }
    throw "$Symbol has no observable counted loop"
}
Inspect-Loop 'madi_bench_asm_minimal'
Inspect-Loop 'madi_bench_asm_aggregate'
