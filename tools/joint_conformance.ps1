#Requires -Version 7.2
<#
.SYNOPSIS
The joint test's first step: the web's own check of its API's promise, of the web release named, against the test wall.

.DESCRIPTION
    pwsh -File tools\joint_conformance.ps1 -Wall https://<the test wall>:8787 -TokenFile <a file holding a token>
        -Python <a python.exe with that web release installed> -Out <a new folder> [-CaFile <cert.pem>] [-Version 0.4.1]

Where a release's joint test is called for (the web's API changed since the last release), the web's
`python -P -m qkvm.conformance` of the web release it is tested with reads the test wall before the program is driven
against it: every promised read, with what it holds and of what kind, the refusals and their codes, by GET alone (it
adds, changes and presses nothing). The token is a viewer's or an operator's, made for this under Settings, Tokens on
the test wall, in a file; the checker reads it there and sends it to the wall alone. The Python is one the web release
is installed in (`python -m pip install qkvm==<version>`, in an environment of its own): this script asks it which
version it has, and runs the check only with the one named (-Version, 0.4.1 for qKVM Desktop 0.4.0), from an empty
folder, with -P, so that no qkvm folder beside it is read in its place.

Exit 0 only where the checker ended 0: the wall answered every promised read as promised. 1 where it did not, 2 where
it could not check (the wall out of reach, a certificate it does not trust, a token the wall does not take) or this
script could not run it (no such file, another version, a wall named with more than its address, an out folder or a
Python that could not be made ready or started). Anything but 0 is no
release: what was found is put right, or the release waits. What the checker said is kept in -Out as conformance.txt,
with conformance.json (the wall, the version, the exit code, when), and where that cannot be written the exit is 2,
whatever the checker said; the token is never on a command line, said, or kept (where the checker's words held it,
they are kept with it taken out).
#>
param(
    [Parameter(Mandatory)] [string] $Wall,
    [Parameter(Mandatory)] [string] $TokenFile,
    [Parameter(Mandatory)] [string] $Python,
    [Parameter(Mandatory)] [string] $Out,
    [string] $CaFile = '',
    [string] $Version = '0.4.1'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Stop-Unchecked([string] $Why) {
    Write-Host "Not checked: $Why No release until the check has ended 0."
    exit 2
}

# The wall by its address alone: http or https, a host and a port, nothing that signs in or names a page.
if ($Wall -cnotmatch '\Ahttps?://[A-Za-z0-9.\-\[\]:]+/?\z') {
    Stop-Unchecked 'Name the test wall by its address alone, as https://host:port (or http://), with no user, path or query.'
}
if ($Version -cnotmatch '\A\d+\.\d+\.\d+\z') { Stop-Unchecked "$Version is not a version (as 0.4.1)." }
# (What fails in making the check ready, or in starting the Python, is a check not made, exit 2, said as that: never
# the exit 1 of a terminating error, which says the wall did not answer as promised; the outside review of 0.4.0, F6.
# The checker's own exit is kept apart, in $ended, from when it ended.)
$ended = $null
try {
    if (-not (Test-Path -LiteralPath $TokenFile -PathType Leaf) -or (Get-Item -LiteralPath $TokenFile).Length -eq 0) {
        Stop-Unchecked 'The token file is not there, or is empty: make a token for a script (a viewer''s or an operator''s) under Settings, Tokens on the test wall, and put it in a file.'
    }
    $TokenFile = (Resolve-Path -LiteralPath $TokenFile).Path
    if ($CaFile -and -not (Test-Path -LiteralPath $CaFile -PathType Leaf)) { Stop-Unchecked "$CaFile is not there." }
    if ($CaFile) { $CaFile = (Resolve-Path -LiteralPath $CaFile).Path }
    if (-not (Test-Path -LiteralPath $Python -PathType Leaf)) { Stop-Unchecked "$Python is not there: name a python.exe with qkvm $Version installed." }
    $Python = (Resolve-Path -LiteralPath $Python).Path
    if ((Test-Path -LiteralPath $Out) -and @(Get-ChildItem -LiteralPath $Out -Force).Count) { Stop-Unchecked "$Out is not empty: name a new or empty folder." }
    $Out = (New-Item -ItemType Directory -Force -Path $Out).FullName
    Push-Location -LiteralPath $Out
} catch {
    Stop-Unchecked "The check could not be prepared ($($_.Exception.Message))."
}
try {
    try {
        # The version of the web release that Python has, as the checker itself reads it.
        $has = @(& $Python -P -c 'from qkvm._version import __version__; print(__version__)' 2>&1 | ForEach-Object { "$_" })
        $asked = $LASTEXITCODE
    } catch {
        Stop-Unchecked "$Python could not be started to say its version ($($_.Exception.Message))."
    }
    if ($asked -ne 0 -or $has.Count -ne 1 -or $has[0].Trim() -cne $Version) {
        Stop-Unchecked "$Python has qkvm $(if ($asked -eq 0 -and $has.Count -eq 1) { $has[0].Trim() } else { '(none it could say)' }), not ${Version}: install that version in it (python -m pip install qkvm==$Version)."
    }
    $arguments = @('-P', '-m', 'qkvm.conformance', $Wall, '--token-file', $TokenFile)
    if ($CaFile) { $arguments += @('--cafile', $CaFile) }
    try {
        $said = @(& $Python @arguments 2>&1 | ForEach-Object { "$_" })
        $ended = $LASTEXITCODE
    } catch {
        Stop-Unchecked "The checker could not be started ($($_.Exception.Message))."
    }
} finally {
    Pop-Location
}

# What it said, kept and shown; the token taken out wherever it was (the checker never says it: this holds where a
# later one would). What cannot be read or kept is said as that, exit 2, and not as the wall's failing a promise (1).
try {
    $token = [IO.File]::ReadAllText($TokenFile).Trim()
    if ($token) { $said = @($said | ForEach-Object { $_.Replace($token, '(the token)') }) }
    $token = $null
} catch {
    Stop-Unchecked "The token file could not be read again to take the token out of what the checker said ($($_.Exception.Message)), so nothing of it is shown or kept; run this again, naming a new or empty -Out."
}
try {
    [IO.File]::WriteAllLines((Join-Path $Out 'conformance.txt'), [string[]] $said)
    [ordered]@{ wall = $Wall; version = $Version; exit = $ended; at = (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ') } |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $Out 'conformance.json') -Encoding utf8
} catch {
    $said | ForEach-Object { Write-Host $_ }
    Stop-Unchecked "The checker ended $ended, but what it said could not be kept in $Out ($($_.Exception.Message)): if its disk is full, free room there; then run this again, naming a new or empty -Out."
}
$said | ForEach-Object { Write-Host $_ }
if ($ended -eq 0) {
    Write-Host "The test wall answered as qkvm $Version promises (exit 0). Kept in $Out."
    exit 0
}
$what = if ($ended -eq 1) { 'did not answer as qkvm ' + $Version + ' promises' } else { 'could not be checked' }
Write-Host "The test wall $what (the checker's exit $ended): no release. What it said is kept in $Out."
exit $(if ($ended -eq 1) { 1 } else { 2 })
