# The review follow-up guards (tools/test_review_guards.ps1) run as the gate runs them, as a test of every build.
#
#   tools\test_review_guards_as_gate.ps1
#
# tools/check.ps1 runs the guards at its step 'review follow-up guards', after `. "$PSScriptRoot\common.ps1"`, which sets
# Set-StrictMode -Version Latest and $ErrorActionPreference Stop for the whole check. CTest's own test_review_guards runs
# the guard by itself, under neither, so that a property read that strict mode refuses passed every build and stopped the
# gate (box31, 2026-11-28: a block with no traps has $null for its traps, and `.Traps.Count` threw there; the exception
# ended the whole check at that step).
# Here the step runs in check.ps1 itself, cut to that step, in a PowerShell of its own started as the box's gate starts
# the check (gate-box.ps1: `& ./tools/check.ps1 2>&1; exit $LASTEXITCODE` by -Command, in the desktop folder). The cut
# copy is check.ps1's own text, written to a folder of its own under the temporary folder, with only these changed:
#  - $PSScriptRoot, where it stands, is check.ps1's folder written out (the copy stands elsewhere);
#  - Enter-BuildEnvironment is left out (the guard's form that the gate runs reads the tree's files and runs no tool of
#    the build, and the build's environment changes only the path);
#  - $Kept is a file of that folder (the check's own build\check.txt is the gate's to write);
#  - in its block of steps, the step 'review follow-up guards' is the only Step left (with the block's own assignments
#    before it, $parts, $cpp and $qml, and the lines that say the steps at its end); the check that every step it must
#    have ran is left out, as the others did not run.
# So the guard sees what it sees in the gate, and nothing of this test: common.ps1 and its strict mode, check.ps1's own
# names and its own Step (a review of 0.2.1: run in this test's own scope, the guard could read a variable
# this test had set, $top or $said, which in the gate is not set and throws).
# It passes where that copy ended 0 and said the step passed. It fails where the copy ended otherwise (a throw ends the
# whole check there, as it ended box31's), with what it said. And first, the same way, three steps of its own in the
# guard's place: one that reads a count of nothing as box31's did must end the check unpassed, for that count, one whose
# last command ends 1 must fail, each of these two with an exit code other than 0, and one that ends 0 must pass, or this
# form is blind and says so.
$ErrorActionPreference = 'Stop'
function Invoke-AsGate {
    $tools = $PSScriptRoot
    $desktop = Split-Path -Parent $tools
    $problems = [Collections.Generic.List[string]]::new()
    $errors = $null
    $ast = [System.Management.Automation.Language.Parser]::ParseFile((Join-Path $tools 'check.ps1'), [ref] $null, [ref] $errors)
    if ($errors -and $errors.Count) { return @("FAIL! tools/check.ps1 does not parse: $($errors[0])") }
    $text = $ast.Extent.Text
    # (Where the guards' step and the block of steps stand, by the syntax tree.)
    $guardSteps = @($ast.FindAll({ param($n) $n -is [System.Management.Automation.Language.CommandAst] -and [string] $n.GetCommandName() -ceq 'Step' -and
                $n.CommandElements.Count -eq 3 -and $n.CommandElements[1] -is [System.Management.Automation.Language.StringConstantExpressionAst] -and
                $n.CommandElements[1].Value -ceq 'review follow-up guards' -and $n.CommandElements[2] -is [System.Management.Automation.Language.ScriptBlockExpressionAst] }, $true))
    if ($guardSteps.Count -ne 1) { return @("FAIL! tools/check.ps1 holds Step 'review follow-up guards' { ... } $($guardSteps.Count) times, not once.") }
    $block = $guardSteps[0].Parent
    while ($block -and $block -isnot [System.Management.Automation.Language.NamedBlockAst]) { $block = $block.Parent }
    $statements = @($block.Statements)
    $guardAt = @(0..($statements.Count - 1) | Where-Object { [object]::ReferenceEquals($statements[$_], $guardSteps[0].Parent) })
    if ($guardAt.Count -ne 1) { return @("FAIL! tools/check.ps1's step 'review follow-up guards' is not a statement of its block of steps.") }
    $enters = @($ast.EndBlock.Statements | Where-Object { $_.Extent.Text -ceq 'Enter-BuildEnvironment' })
    $kept = @($ast.EndBlock.Statements | Where-Object { $_ -is [System.Management.Automation.Language.AssignmentStatementAst] -and $_.Left.Extent.Text -ceq '$Kept' })
    if ($kept.Count -ne 1) { return @("FAIL! tools/check.ps1 sets `$Kept $($kept.Count) times at its top, not once.") }
    # (The cuts, each a stretch of check.ps1's text and what stands there instead, made from the end back.)
    $cuts = [Collections.Generic.List[object]]::new()
    foreach ($e in $enters) { $cuts.Add(@($e.Extent.StartOffset, $e.Extent.EndOffset, '# (Enter-BuildEnvironment left out)')) }
    $cuts.Add(@($kept[0].Right.Extent.StartOffset, $kept[0].Right.Extent.EndOffset, 'KEPT_HERE'))
    $isStep = { param($s) @($s.FindAll({ param($n) $n -is [System.Management.Automation.Language.CommandAst] -and [string] $n.GetCommandName() -ceq 'Step' }, $true)).Count -gt 0 }
    $isMust = { param($s) $s -is [System.Management.Automation.Language.ForEachStatementAst] -and $s.Extent.Text -match '\Aforeach \(\$must in ' }
    for ($i = 0; $i -lt $statements.Count; $i++) {
        $s = $statements[$i]
        if ($i -eq $guardAt[0]) { continue }
        if ((& $isStep $s) -or (& $isMust $s)) { $cuts.Add(@($s.Extent.StartOffset, $s.Extent.EndOffset, '')) }
    }
    $guardBlock = $guardSteps[0].CommandElements[2]
    $cuts.Add(@($guardBlock.Extent.StartOffset, $guardBlock.Extent.EndOffset, 'GUARD_BLOCK'))
    # ($PSScriptRoot written out: inside a string of its own as the string's text, elsewhere as a quoted one.)
    $root = { param($V) if ($V.Parent -is [System.Management.Automation.Language.ExpandableStringExpressionAst]) { $tools.Replace('`', '``').Replace('$', '`$').Replace('"', '`"') } else { "'$($tools.Replace("'", "''"))'" } }
    $isRoot = { param($n) $n -is [System.Management.Automation.Language.VariableExpressionAst] -and $n.VariablePath.UserPath -ceq 'PSScriptRoot' }
    foreach ($v in @($ast.FindAll($isRoot, $true))) {
        $inCut = @($cuts | Where-Object { $v.Extent.StartOffset -ge $_[0] -and $v.Extent.EndOffset -le $_[1] }).Count
        if (-not $inCut) { $cuts.Add(@($v.Extent.StartOffset, $v.Extent.EndOffset, (& $root $v))) }
    }
    $cut = $text
    foreach ($c in @($cuts | Sort-Object { $_[0] } -Descending)) { $cut = $cut.Substring(0, $c[0]) + $c[2] + $cut.Substring($c[1]) }
    # (The guard's own block, as check.ps1 has it, with its $PSScriptRoot check.ps1's folder.)
    $guardText = $guardBlock.Extent.Text
    foreach ($v in @($guardBlock.FindAll($isRoot, $true) | Sort-Object { $_.Extent.StartOffset } -Descending)) {
        $at = $v.Extent.StartOffset - $guardBlock.Extent.StartOffset
        $guardText = $guardText.Substring(0, $at) + (& $root $v) + $guardText.Substring($at + $v.Extent.Text.Length)
    }
    $folder = Join-Path ([IO.Path]::GetTempPath()) "qkvm-as-gate-$([guid]::NewGuid().ToString('N'))"
    New-Item -ItemType Directory -Path $folder | Out-Null
    try {
        $run = {
            param([string] $Block)
            $copy = Join-Path $folder 'check-cut.ps1'
            $keptFile = Join-Path $folder 'check.txt'
            [IO.File]::WriteAllText($copy, $cut.Replace('KEPT_HERE', "'$($keptFile.Replace("'", "''"))'").Replace('GUARD_BLOCK', $Block), [Text.UTF8Encoding]::new($false))
            $psi = [Diagnostics.ProcessStartInfo]::new((Get-Process -Id $PID).Path)
            $command = '[Console]::OutputEncoding = [Text.Encoding]::UTF8; [Console]::InputEncoding = [Text.Encoding]::UTF8; ' +
                "& '$($copy.Replace("'", "''"))' 2>&1; exit `$LASTEXITCODE"
            foreach ($a in '-NoProfile', '-NonInteractive', '-Command', $command) { $psi.ArgumentList.Add($a) }
            $psi.WorkingDirectory = $desktop
            $psi.UseShellExecute = $false
            $psi.CreateNoWindow = $true
            $psi.RedirectStandardOutput = $true
            $psi.RedirectStandardError = $true
            $psi.StandardOutputEncoding = [Text.Encoding]::UTF8
            $psi.StandardErrorEncoding = [Text.Encoding]::UTF8
            $child = [Diagnostics.Process]::Start($psi)
            $errText = $child.StandardError.ReadToEndAsync()
            $outText = $child.StandardOutput.ReadToEnd()
            $child.WaitForExit()
            $said = @(($outText + "`n" + $errText.GetAwaiter().GetResult()) -split '\r?\n' | Where-Object { $_.Trim() })
            [pscustomobject]@{ Exit = $child.ExitCode; Said = $said; Passed = $child.ExitCode -eq 0 -and ($said -ccontains '  review follow-up guards: passed')
                Failed = @($said | Where-Object { $_ -clike '  review follow-up guards: failed*' }).Count -gt 0 }
        }
        # (Each of the three run whatever common.ps1 says: where it set no strict mode, the first passes, and this form is
        # blind to box31's throw and says so. And each judged by the copy's exit code as well as by its words: one that
        # failed or ended unpassed and ended 0 is one the gate, which goes by the exit code, takes for passed. Outside
        # review of 0.2.1, 5.5: the first ran only where common.ps1 set strict mode, while what this said claimed it,
        # and the two that must not pass were judged by their words alone.)
        $tries = @(
            @{ Name = 'a count of nothing read, as box31''s guard read one'; Block = '{ $o = [pscustomobject]@{ Traps = $null }; if ($o.Traps.Count) { } }'; Want = 'unpassed'; Says = "'Count'" }
            @{ Name = 'a step whose last command ends 1'; Block = '{ $global:LASTEXITCODE = 1 }'; Want = 'failed'; Says = '' }
            @{ Name = 'a step whose last command ends 0'; Block = '{ $global:LASTEXITCODE = 0 }'; Want = 'passed'; Says = '' }
        )
        foreach ($try in $tries) {
            $r = & $run $try.Block
            # (A step that failed is unpassed too; a throw ends the check before it says how its steps went.)
            $got = if ($r.Passed) { 'passed' } elseif ($r.Exit -eq 0) { 'ended 0, unpassed' } elseif ($r.Failed) { 'failed' } else { 'unpassed' }
            $why = -not $try.Says -or (($r.Said -join ' ').Contains($try.Says))
            if (-not ($got -ceq $try.Want -and $why)) {
                $problems.Add("FAIL! this form is blind: $($try.Name) $got here$(if (-not $why) { ", not for $($try.Says)" }), as check.ps1 runs it (exit $($r.Exit); $(@($r.Said | Select-Object -Last 3) -join ' / ')).")
            }
        }
        if ($problems.Count) { return @($problems) }
        $r = & $run $guardText
        $r.Said | ForEach-Object { "  | $_" }
        if (-not $r.Passed) {
            return @("FAIL! the gate's step 'review follow-up guards' did not pass in check.ps1 cut to it, as the gate runs the check (exit $($r.Exit)$(if (-not $r.Failed) { ': it ended the check before the steps were said, as a throw does' })).")
        }
        "The gate's step 'review follow-up guards' passed in check.ps1 cut to it, run as the gate runs the check, under common.ps1's strict mode (and this form ended unpassed at a count of nothing, failed a step that failed, each with an exit code other than 0, and passed one that passed)."
    } finally {
        Remove-Item -LiteralPath $folder -Recurse -Force -ErrorAction SilentlyContinue
    }
}
$said = @(Invoke-AsGate)
$said | Write-Output
exit [int] (@($said | Where-Object { "$_" -like 'FAIL! *' }).Count -gt 0)
