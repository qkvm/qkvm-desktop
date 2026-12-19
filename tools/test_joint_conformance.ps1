#Requires -Version 7.2
<#
tools/joint_conformance.ps1 with a made-up Python that stands in for the web's checker: it says the version it is
asked for, notes how it was run, and ends as the case says. The release goes on only where the checker ended 0; a
wall named with more than its address, a missing token, another version of the checker, an out folder in use are each
refused with nothing run; the token is never on the checker's command line and never kept. Every failed check is a
"FAIL:" line, and the script then fails.
#>
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$failures = 0
function Check([bool] $Condition, [string] $Message) {
    if (-not $Condition) { Write-Host "FAIL: $Message"; $script:failures++ }
}
$work = Join-Path (Split-Path -Parent $PSScriptRoot) "build/joint-tests/$([guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Force -Path $work | Out-Null
$script = Join-Path $PSScriptRoot 'joint_conformance.ps1'
$pwsh = (Get-Process -Id $PID).Path

# The made-up Python: a batch file that hands its arguments to a PowerShell script, which reads what the case wants
# from the environment (QKVM_FAKE_VERSION, QKVM_FAKE_EXIT, QKVM_FAKE_SAY) and writes its arguments, one a line, to
# QKVM_FAKE_NOTES.
$fake = Join-Path $work 'fake.ps1'
[IO.File]::WriteAllText($fake, @'
$notes = $env:QKVM_FAKE_NOTES
Add-Content -LiteralPath $notes -Value ("run in " + (Get-Location).Path)
foreach ($each in $args) { Add-Content -LiteralPath $notes -Value $each }
if ($args -contains '-c') { Write-Output $env:QKVM_FAKE_VERSION; exit 0 }
Write-Output 'qKVM conformance check, reading only'
# (A folder where what it said is to be kept: that file cannot be written, as on a full disk.)
if ($env:QKVM_FAKE_BLOCK) { New-Item -ItemType Directory -Path (Join-Path (Get-Location).Path $env:QKVM_FAKE_BLOCK) | Out-Null }
if ($env:QKVM_FAKE_SAY) { Write-Output $env:QKVM_FAKE_SAY }
exit [int] $env:QKVM_FAKE_EXIT
'@)
$python = Join-Path $work 'python.cmd'
[IO.File]::WriteAllText($python, "@echo off`r`n`"$pwsh`" -NoProfile -NonInteractive -File `"$fake`" %*`r`nexit /b %ERRORLEVEL%`r`n")
$tokenText = 'qkvm_made_up_token_0123456789abcdef'
$token = Join-Path $work 'token.txt'
[IO.File]::WriteAllText($token, "$tokenText`n")

function Invoke-Joint([string] $Name, [hashtable] $Fake = @{}, [hashtable] $Given = @{}) {
    $out = Join-Path $work "$Name-out"
    $notes = Join-Path $work "$Name-notes.txt"
    $env:QKVM_FAKE_NOTES = $notes
    $env:QKVM_FAKE_VERSION = if ($Fake.Contains('Version')) { $Fake.Version } else { '0.4.1' }
    $env:QKVM_FAKE_EXIT = if ($Fake.Contains('Exit')) { $Fake.Exit } else { '0' }
    $env:QKVM_FAKE_SAY = if ($Fake.Contains('Say')) { $Fake.Say } else { '' }
    $env:QKVM_FAKE_BLOCK = if ($Fake.Contains('Block')) { $Fake.Block } else { '' }
    $arguments = [ordered]@{ Wall = 'https://wall.example:8787'; TokenFile = $token; Python = $python; Out = $out }
    foreach ($key in $Given.Keys) { $arguments[$key] = $Given[$key] }
    $line = @('-NoProfile', '-NonInteractive', '-File', $script)
    foreach ($key in $arguments.Keys) { $line += @("-$key", $arguments[$key]) }
    $said = @(& $pwsh @line 2>&1 | ForEach-Object { "$_" })
    $ended = $LASTEXITCODE
    $ran = if (Test-Path -LiteralPath $notes) { @(Get-Content -LiteralPath $notes) } else { @() }
    return [pscustomobject]@{ Ended = $ended; Said = ($said -join "`n"); Ran = $ran; Out = $out }
}
function Test-Kept($Result) {
    @(Get-ChildItem -LiteralPath $Result.Out -File -ErrorAction SilentlyContinue | ForEach-Object { [IO.File]::ReadAllText($_.FullName) }) -join "`n"
}

# --- A wall that answers as promised: the release goes on.
$good = Invoke-Joint 'good'
Check ($good.Ended -eq 0) "a wall the checker passes lets the release go on (exit $($good.Ended): $($good.Said))"
$asChecker = @($good.Ran | Where-Object { $_ -ceq '-m' }).Count -eq 1
Check $asChecker "the checker is run as a module (ran: $($good.Ran -join ' | '))"
$checkerLine = ($good.Ran -join ' ')
Check ($checkerLine.Contains("-P -m qkvm.conformance https://wall.example:8787 --token-file $token")) "the checker is run with -P, the wall and the token's file (ran: $checkerLine)"
Check ($checkerLine.Contains('-P -c')) "its version is asked with -P too (ran: $checkerLine)"
Check (@($good.Ran | Where-Object { $_ -like 'run in *' } | Where-Object { $_ -cne "run in $($good.Out)" }).Count -eq 0) "the checker runs in the empty out folder alone (ran: $checkerLine)"
Check (-not $checkerLine.Contains($tokenText)) 'the token itself is never on its command line'
Check (-not $checkerLine.Contains('--cafile')) 'no certificate is named where none is given'
Check ((Test-Kept $good).Contains('qKVM conformance check, reading only')) 'what the checker said is kept'
$kept = Get-Content -LiteralPath (Join-Path $good.Out 'conformance.json') -Raw | ConvertFrom-Json
Check ($kept.exit -eq 0 -and $kept.version -ceq '0.4.1' -and $kept.wall -ceq 'https://wall.example:8787') "its record names the wall, the version and the exit ($($kept | ConvertTo-Json -Compress))"

$ca = Join-Path $work 'cert.pem'
[IO.File]::WriteAllText($ca, 'made-up certificate')
$withCa = Invoke-Joint 'with-ca' -Given @{ CaFile = $ca }
Check ($withCa.Ended -eq 0 -and ($withCa.Ran -join ' ').Contains("--cafile $ca")) "a certificate to trust goes to the checker (exit $($withCa.Ended): $($withCa.Ran -join ' '))"

# --- Anything but 0 is no release.
$not = Invoke-Joint 'not-as-promised' -Fake @{ Exit = '1' }
Check ($not.Ended -eq 1 -and $not.Said -match 'did not answer as qkvm 0\.4\.1 promises .*no release') "a wall that did not answer as promised stops the release (exit $($not.Ended): $($not.Said))"
$unchecked = Invoke-Joint 'not-checked' -Fake @{ Exit = '2' }
Check ($unchecked.Ended -eq 2 -and $unchecked.Said -match 'could not be checked .*no release') "a wall that could not be checked stops it too (exit $($unchecked.Ended): $($unchecked.Said))"
$crashed = Invoke-Joint 'crashed' -Fake @{ Exit = '7' }
Check ($crashed.Ended -eq 2 -and $crashed.Said -match 'no release') "a checker that ended any other way stops it (exit $($crashed.Ended))"
# What it said that cannot be kept is no failed promise (1) but a check not made whole (2), whatever the checker said,
# and says so; what it said is shown all the same (the outside review of 0.4.0's release tools, F13).
foreach ($kept in 'conformance.txt', 'conformance.json') {
    foreach ($exit in '0', '1') {
        $blocked = Invoke-Joint "blocked-$($kept.Replace('.', '-'))-$exit" -Fake @{ Exit = $exit; Block = $kept }
        Check ($blocked.Ended -eq 2 -and $blocked.Said -match "checker ended $exit, but what it said could not be kept" -and
            $blocked.Said.Contains('qKVM conformance check, reading only')) "a $kept that cannot be written after a checker's exit $exit is exit 2, said (exit $($blocked.Ended): $($blocked.Said))"
    }
}

# --- Refused with nothing run.
function Expect-Refused($Result, [string] $Words, [string] $Message) {
    $checked = @($Result.Ran | Where-Object { $_ -ceq 'qkvm.conformance' }).Count
    Check ($Result.Ended -eq 2 -and $Result.Said -match $Words -and $checked -eq 0) "$Message (exit $($Result.Ended), ran $($Result.Ran -join ' '): $($Result.Said))"
}
Expect-Refused (Invoke-Joint 'old-checker' -Fake @{ Version = '0.4.0' }) 'has qkvm 0\.4\.0, not 0\.4\.1' 'a checker of another version is refused'
Expect-Refused (Invoke-Joint 'no-checker' -Fake @{ Version = '' }) 'not 0\.4\.1' 'a Python without the checker is refused'
foreach ($wall in 'https://anna:pw@wall.example:8787', 'https://wall.example:8787/api/v1/wall', 'https://wall.example:8787/?token=x',
    'ftp://wall.example', 'wall.example:8787', "https://wall.example`n:8787") {
    Expect-Refused (Invoke-Joint "wall-$([Math]::Abs($wall.GetHashCode()))" -Given @{ Wall = $wall }) 'by its address alone' "a wall named as $($wall.Replace("`n", '\n')) is refused"
}
Expect-Refused (Invoke-Joint 'no-token' -Given @{ TokenFile = (Join-Path $work 'none.txt') }) 'token file is not there' 'a missing token file is refused'
$empty = Join-Path $work 'empty.txt'
[IO.File]::WriteAllText($empty, '')
Expect-Refused (Invoke-Joint 'empty-token' -Given @{ TokenFile = $empty }) 'token file is not there, or is empty' 'an empty token file is refused'
Expect-Refused (Invoke-Joint 'no-ca' -Given @{ CaFile = (Join-Path $work 'none.pem') }) 'none\.pem is not there' 'a certificate that is not there is refused'
$used = Join-Path $work 'used-out'
New-Item -ItemType Directory -Force -Path $used | Out-Null
[IO.File]::WriteAllText((Join-Path $used 'old.txt'), 'an earlier run')
Expect-Refused (Invoke-Joint 'used' -Given @{ Out = $used }) 'is not empty' 'an out folder in use is refused'
Expect-Refused (Invoke-Joint 'no-python' -Given @{ Python = (Join-Path $work 'none.exe') }) 'none\.exe is not there' 'a Python that is not there is refused'
# A check that could not be prepared (its out folder cannot be made: a file stands where its folder above would be) is
# one not made (2), said as that, never a failed promise (1): the outside review of 0.4.0, F6.
$inTheWay = Join-Path $work 'a-file'
[IO.File]::WriteAllText($inTheWay, 'not a folder')
Expect-Refused (Invoke-Joint 'unprepared' -Given @{ Out = (Join-Path $inTheWay 'out') }) 'could not be prepared' 'an out folder that cannot be made is a check not made'

# --- The token is never kept, even where the checker's words held it.
$told = Invoke-Joint 'told' -Fake @{ Say = "token was $tokenText" }
Check ($told.Ended -eq 0 -and -not (Test-Kept $told).Contains($tokenText) -and (Test-Kept $told).Contains('token was (the token)')) "the token is taken out of what is kept ($(Test-Kept $told))"
Check (-not $told.Said.Contains($tokenText)) 'and out of what is said'

Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
if ($failures) { Write-Host "$failures check(s) failed."; exit 1 }
Write-Host 'joint_conformance.ps1: every check held.'
