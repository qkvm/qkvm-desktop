# Review-follow-up policy checks: synthetic evidence, no profile or network access.
#
#   tools\test_review_guards.ps1
#       What the files say: the gate's retry runs one program at a time, the gate and every build run
#       these guards and the margin step, the documents name the Credential Manager boundary, the
#       WebRTC receiver calls its library only with none of its own locks held (M-D4), and every licence of
#       the parts of other projects inside Qt has its text with a copy of the program.
#   tools\test_review_guards.ps1 -BuildDir <build folder> -Config <configuration> -Ctest <ctest>
#       All of the above, and what a build does (L-3): the limits CTest itself will apply there, and that
#       it runs the programs judged by the clock alone, read from CTest. CTest runs this in every preset
#       (CMakeLists.txt, test_review_guards, with these three arguments, which the first form holds), so
#       taking the guard step out of the gate is seen by every build's own tests, and a limit or a
#       RUN_SERIAL that a later line changes, which the text never shows, is seen too.
#       A -BuildDir given is a build folder (its CTestTestfile.cmake there), or the guard fails: CTest gives
#       an empty one where CMAKE_BINARY_DIR is shadowed or misspelt where the guard is registered, and the
#       build part would be skipped without a word.
param([string] $BuildDir = '', [string] $Config = '', [string] $Ctest = 'ctest')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$problems = [Collections.Generic.List[string]]::new()
. "$PSScriptRoot/ctest_list.ps1"
# (The review of 0.2.1: an empty -BuildDir is said here, not taken for the first form.)
if ($PSBoundParameters.ContainsKey('BuildDir') -and
    (-not $BuildDir -or -not (Test-Path -LiteralPath (Join-Path $BuildDir 'CTestTestfile.cmake') -PathType Leaf))) {
    $problems.Add("L-3: -BuildDir '$BuildDir' is not a build folder (no CTestTestfile.cmake there): CMakeLists.txt gives test_review_guards an empty or another folder (CMAKE_BINARY_DIR shadowed or misspelt), and its build part would not run.")
}

# (Read with its block comments taken out: a line inside <# ... #> runs nothing. A line inside a branch
# that never runs, such as if ($false), is beyond what text can tell; every build's own test run is what
# sees the guards run at all.)
$gate = (Get-Content -LiteralPath "$root/tools/check.ps1" -Raw) -replace '(?s)<#.*?#>', ''
# The first run's results are new for each run: deleted before CTest writes them, and read by the margin
# step only where written after the run began (round 3, M1).
if ($gate -notmatch '(?m)^\s*Remove-Item -LiteralPath \$first -ErrorAction Ignore\s*$' -or
    $gate -notmatch '(?m)^\s*\$script:testsBegan = Get-Date\s*$' -or
    $gate -notmatch '(?m)^\s*ctest --preset \$preset --output-junit \$first\s*$') {
    $problems.Add('L-1: tools/check.ps1 no longer writes each run''s first results anew.')
}
# clang-tidy looks at each file once, and at one that a switch of the program's own turns into another file twice: by a
# list made next to the build's own (common.ps1, Write-CommandsOnce), here from a made-up one.
if ($gate -notmatch '(?m)^\s*Write-CommandsOnce ''build\\debug\\compile_commands\.json'' ''build\\tidy\\compile_commands\.json''\s*$' -or
    $gate -notmatch '(?m)^\s*\$said = clang-tidy -p build\\tidy --quiet \$_ 2>&1\s*$') {
    $problems.Add('tools/check.ps1 no longer has clang-tidy look at each file once, by the list Write-CommandsOnce makes.')
}
$once = Join-Path ([IO.Path]::GetTempPath()) "qkvm-commands-$PID"
try {
    New-Item -ItemType Directory -Path $once | Out-Null
    $made = @(
        @{ directory = 'C:/b'; command = 'cl -DQKVM_NAMED="a" -c C:/s/twice.cpp'; file = 'C:/s/twice.cpp'; output = '1' }
        @{ directory = 'C:/b'; command = 'cl -DQKVM_NAMED="b" -DQT_LIB -c C:\s\twice.cpp'; file = 'C:\s\twice.cpp'; output = '2' }
        @{ directory = 'C:/b'; command = 'cl -c C:/s/switched.cpp'; file = 'C:/s/switched.cpp'; output = '3' }
        @{ directory = 'C:/b'; command = 'cl -DQKVM_SWITCH -c C:/s/switched.cpp'; file = 'C:/s/switched.cpp'; output = '4' }
        @{ directory = 'C:/b'; command = 'cl -DQKVM_SWITCH -DQT_LIB -c C:/s/switched.cpp'; file = 'C:/s/switched.cpp'; output = '5' })
    ConvertTo-Json -InputObject $made | Set-Content -LiteralPath "$once/made.json" -Encoding utf8
    $kept = & {
        . "$root/tools/common.ps1"
        Write-CommandsOnce "$once/made.json" "$once/tidy/compile_commands.json" | Out-Null
        @(Get-Content -LiteralPath "$once/tidy/compile_commands.json" -Raw | ConvertFrom-Json)
    }
    if ((@($kept | ForEach-Object { $_.output }) -join ',') -cne '1,3,4' -or $kept[2].command -cne $made[3].command) {
        $problems.Add("tools/common.ps1, Write-CommandsOnce: of five made-up entries, two files and a switch, 1, 3 and 4 are to be kept, and $(@($kept | ForEach-Object { $_.output }) -join ', ') were.")
    }
} catch {
    $problems.Add("tools/common.ps1, Write-CommandsOnce: $_")
} finally {
    Remove-Item -LiteralPath $once -Recurse -Force -ErrorAction Ignore
}
# -j1 as an option of its own: -j16 is not it (L-3, G2).
if ($gate -notmatch '(?m)^\s*ctest --preset \$preset --rerun-failed --output-on-failure -j1(?![\w])') {
    $problems.Add('T-1: a retry must explicitly use -j1 even when CTEST_PARALLEL_LEVEL is 4.')
}
# The test step ends as its first run ended, whatever a second run says: the first run's code is kept as it ends, set
# nowhere again after the second run, and is the step's own just before its finally (the owner's word of 2026-11-25; the
# outside review of 0.2.1: a test that failed at the first run and passed alone passed the gate).
# Read by the syntax tree (the outside review of 0.2.1: the text's pattern watched from the second run on
# and needed its spaces, so that `$ended = 0` in the branch where the first run named no test, or `$ended=0` anywhere,
# passed it). The step is `Step "test $preset" { Use-FastCores 6>&1; try { ... } finally { ... } }` and nothing more:
# the statement right after the first run is `$ended = $LASTEXITCODE`, the last of its try is
# `$global:LASTEXITCODE = $ended`, the try has no catch and no trap, and its finally is, word for word,
# `$ended = $LASTEXITCODE`, `Use-FastCores -Not`, `$global:LASTEXITCODE = $ended`. Between the first run and the try's
# last statement, in any scope and with any spacing, nothing
# - sets $ended or $LASTEXITCODE again: an assignment of any kind, ++ or --, a foreach's variable, [ref], a parameter;
# - names either as a word, which is how a command of variables takes it by any name or alias (Set-Variable, sv, set,
#   nv, clv, rv, Get-Variable and its .Value, gv), how -OutVariable and its kind take it, and PSVariable.Set, or a path
#   of the variable drive;
# - runs text as code (Invoke-Expression, iex, [scriptblock]::Create, InvokeScript, NewScriptBlock);
# - leaves the step before its end: a return of the step's own script block, an exit, or a break or continue that no
#   loop or switch of that stretch takes (one in a script block of its own goes on to whatever loop called the step).
# (The outside review of 0.2.1: `; return` after a second run that passed ended the step with that run's 0,
# and the finally was not read, so `$ended = 0` after Use-FastCores -Not passed; nor were foreach ($ended in 0),
# -OutVariable ended, the alias sv, (Get-Variable ended).Value and PSVariable.Set.)
# (How many a list of the syntax tree holds: a block with no traps has no list at all, $null and not an empty one, whose
# .Count throws under Set-StrictMode, as tools/check.ps1 runs this guard (common.ps1 sets it), and @() of which counts
# one. Gate box31 stopped there, at a step that every CTest run had passed: CTest runs this without strict mode, and
# test_review_guards_as_gate runs it as the gate does.)
function Get-Many($List) { if ($null -eq $List) { 0 } else { $List.Count } }
function Find-FirstRunKept([string] $Text) {
    $tree = [System.Management.Automation.Language.Parser]::ParseInput($Text, [ref] $null, [ref] $null)
    $isOurs = { param([string] $Path) $Path -match '\A\+?((global|script|local|private|variable):[\\/]?)?(ended|LASTEXITCODE)\z' }
    $firstRun = @($tree.FindAll({ param($n) $n -is [System.Management.Automation.Language.PipelineAst] -and
                ($n.Extent.Text -replace '\s+', ' ').Trim() -ceq 'ctest --preset $preset --output-junit $first' }, $true))
    if ($firstRun.Count -ne 1) { return 'its first run (ctest --preset $preset --output-junit $first) is not there once' }
    $block = $firstRun[0].Parent
    $statements = @($block.Statements)
    $at = [array]::IndexOf($statements, $firstRun[0])
    $kept = if ($at -ge 0 -and $at + 1 -lt $statements.Count) { $statements[$at + 1] } else { $null }
    if ($kept -isnot [System.Management.Automation.Language.AssignmentStatementAst] -or ($kept.Extent.Text -replace '\s+', '') -cne '$ended=$LASTEXITCODE') {
        return 'the statement right after its first run is not $ended = $LASTEXITCODE'
    }
    $try = $block.Parent
    if ($try -isnot [System.Management.Automation.Language.TryStatementAst] -or -not $try.Finally -or -not [object]::ReferenceEquals($try.Body, $block)) {
        return 'its first run is not in a try that has a finally'
    }
    if ((Get-Many $try.CatchClauses) -or (Get-Many $block.Traps)) { return 'its try has a catch or a trap, which can end it otherwise than as its first run ended' }
    $last = $statements[-1]
    if ($last -isnot [System.Management.Automation.Language.AssignmentStatementAst] -or ($last.Extent.Text -replace '\s+', '') -cne '$global:LASTEXITCODE=$ended') {
        return 'the last statement of its try is not $global:LASTEXITCODE = $ended'
    }
    # (Statement by statement: `$ended = $LASTEXITCODE | Use-FastCores -Not` is one, which sets $ended to nothing.)
    $finally = @($try.Finally.Statements | ForEach-Object { $_.Extent.Text -replace '\s+', '' })
    if ($finally.Count -ne 3 -or $finally[0] -cne '$ended=$LASTEXITCODE' -or $finally[1] -cne 'Use-FastCores-Not' -or $finally[2] -cne '$global:LASTEXITCODE=$ended' -or
        (Get-Many $try.Finally.Traps)) {
        return 'its finally is not, word for word, $ended = $LASTEXITCODE, Use-FastCores -Not, $global:LASTEXITCODE = $ended'
    }
    $stepBlock = $try.Parent
    $stepScript = if ($stepBlock) { $stepBlock.Parent } else { $null }
    $stepCall = if ($stepScript -and $stepScript.Parent) { $stepScript.Parent.Parent } else { $null }
    if ($stepBlock -isnot [System.Management.Automation.Language.NamedBlockAst] -or $stepScript -isnot [System.Management.Automation.Language.ScriptBlockAst] -or
        $stepScript.Parent -isnot [System.Management.Automation.Language.ScriptBlockExpressionAst] -or
        $stepCall -isnot [System.Management.Automation.Language.CommandAst] -or [string] $stepCall.GetCommandName() -cne 'Step') {
        return 'its try is not in the script block a Step is given'
    }
    # (And no block but its end block: PowerShell 7.3's clean block runs after the end block in the same scope, so that
    # `clean { $global:LASTEXITCODE = 0 }` ended the step with 0 after a first run that failed; the outside review of
    # 0.2.1. PowerShell before 7.3 has no CleanBlock, and parses no clean block: there it is asked of nothing,
    # as strict mode would throw at a property that is not there.)
    $own = @($stepBlock.Statements | ForEach-Object { $_.Extent.Text -replace '\s+', '' })
    $clean = if ($stepScript.PSObject.Properties['CleanBlock']) { $stepScript.CleanBlock } else { $null }
    if ($own.Count -ne 2 -or $own[0] -cne 'Use-FastCores6>&1' -or -not [object]::ReferenceEquals($stepBlock.Statements[1], $try) -or (Get-Many $stepBlock.Traps) -or
        $stepScript.ParamBlock -or $stepScript.DynamicParamBlock -or $stepScript.BeginBlock -or $stepScript.ProcessBlock -or $clean) {
        return 'its Step''s script block is not Use-FastCores 6>&1 and the try alone'
    }
    $from = $kept.Extent.EndOffset
    $to = $last.Extent.StartOffset
    $inRange = { param($n) $n.Extent.StartOffset -ge $from -and $n.Extent.EndOffset -le $to }
    $said = { param([object[]] $Nodes) @($Nodes | ForEach-Object { ($_.Extent.Text -split '\r?\n')[0].Trim() }) -join ' / ' }
    $sets = @($block.FindAll({ param($n)
                (& $inRange $n) -and (
                    ($n -is [System.Management.Automation.Language.AssignmentStatementAst] -and
                     @($n.Left.FindAll({ param($v) $v -is [System.Management.Automation.Language.VariableExpressionAst] -and (& $isOurs $v.VariablePath.UserPath) }, $true)).Count) -or
                    ($n -is [System.Management.Automation.Language.UnaryExpressionAst] -and $n.TokenKind -in 'PlusPlus', 'MinusMinus', 'PostfixPlusPlus', 'PostfixMinusMinus' -and
                     $n.Child -is [System.Management.Automation.Language.VariableExpressionAst] -and (& $isOurs $n.Child.VariablePath.UserPath)) -or
                    ($n -is [System.Management.Automation.Language.ForEachStatementAst] -and (& $isOurs $n.Variable.VariablePath.UserPath)) -or
                    ($n -is [System.Management.Automation.Language.ParameterAst] -and (& $isOurs $n.Name.VariablePath.UserPath)) -or
                    ($n -is [System.Management.Automation.Language.ConvertExpressionAst] -and $n.Type.TypeName.FullName -match '\A(ref|System\.Management\.Automation\.PSReference)\z' -and
                     $n.Child -is [System.Management.Automation.Language.VariableExpressionAst] -and (& $isOurs $n.Child.VariablePath.UserPath))) }, $true))
    if ($sets.Count) { return "between its first run and its end it sets `$ended or `$LASTEXITCODE again: $(& $said $sets)" }
    $named = @($block.FindAll({ param($n) (& $inRange $n) -and $n -is [System.Management.Automation.Language.StringConstantExpressionAst] -and (& $isOurs $n.Value) }, $true))
    if ($named.Count) { return "between its first run and its end it names `$ended or `$LASTEXITCODE as a word, as a command of variables or -OutVariable takes it: $(& $said $named)" }
    $asCode = @($block.FindAll({ param($n) (& $inRange $n) -and (
                    ($n -is [System.Management.Automation.Language.CommandAst] -and [string] $n.GetCommandName() -match '\A((Microsoft\.PowerShell\.Utility\\)?Invoke-Expression|iex)\z') -or
                    ($n -is [System.Management.Automation.Language.InvokeMemberExpressionAst] -and $n.Member -is [System.Management.Automation.Language.StringConstantExpressionAst] -and
                     ($n.Member.Value -in 'InvokeScript', 'NewScriptBlock' -or ($n.Member.Value -eq 'Create' -and $n.Expression -is [System.Management.Automation.Language.TypeExpressionAst] -and
                      $n.Expression.TypeName.FullName -match '\A(scriptblock|System\.Management\.Automation\.ScriptBlock)\z')))) }, $true))
    if ($asCode.Count) { return "between its first run and its end it runs text as code: $(& $said $asCode)" }
    $scriptOf = { param($n) $p = $n.Parent; while ($null -ne $p -and $p -isnot [System.Management.Automation.Language.ScriptBlockAst]) { $p = $p.Parent }; $p }
    $takenHere = { param($n)
        $p = $n.Parent
        while ($null -ne $p -and $p -isnot [System.Management.Automation.Language.ScriptBlockAst] -and (& $inRange $p)) {
            if ($p -is [System.Management.Automation.Language.LoopStatementAst] -or $p -is [System.Management.Automation.Language.SwitchStatementAst]) {
                if ($null -eq $n.Label) { return $true }
                if ($n.Label -is [System.Management.Automation.Language.StringConstantExpressionAst] -and $p.Label -and $p.Label -eq $n.Label.Value) { return $true }
            }
            $p = $p.Parent
        }
        return $false
    }
    $leaves = @($block.FindAll({ param($n) (& $inRange $n) -and (
                    $n -is [System.Management.Automation.Language.ExitStatementAst] -or
                    ($n -is [System.Management.Automation.Language.ReturnStatementAst] -and [object]::ReferenceEquals((& $scriptOf $n), $stepScript)) -or
                    (($n -is [System.Management.Automation.Language.BreakStatementAst] -or $n -is [System.Management.Automation.Language.ContinueStatementAst]) -and -not (& $takenHere $n))) }, $true))
    if ($leaves.Count) { return "between its first run and its end it leaves the step: $(& $said $leaves)" }
    return ''
}
$keptWhy = Find-FirstRunKept $gate
if ($keptWhy) {
    $problems.Add("L4: tools/check.ps1's test step no longer ends as its first run ended ($keptWhy): a test that failed at the first run and passed at a second would pass the gate.")
}
# (And that check itself, on texts of its own: the step as it is passes, with a loop's own continue and a return of a
# script block of its own, and each way of setting the code again or leaving early is seen: at MARK_A and MARK_B, the
# two branches after a first run that failed; at MARK_F, in the finally; at MARK_T, after the try. The step stands in a
# loop over the presets, as in the gate, which a break in it would leave for.)
$stepSample = @'
foreach ($preset in $Presets) {
    Step "test $preset" {
        Use-FastCores 6>&1
        try {
            ctest --preset $preset --output-junit $first
            $ended = $LASTEXITCODE
            if ($ended -ne 0) {
                $again | ForEach-Object { if (-not $_) { return } }
                if (-not $again.Count) {
                    Write-Output 'named none'MARK_A
                } else {
                    ctest --preset $preset --rerun-failed --output-on-failure -j1
                    if ($LASTEXITCODE -eq 0) {
                        foreach ($name in $again) { if (-not $name) { continue }; $secondRun.Add($name) }MARK_B
                    }
                }
            }
            $global:LASTEXITCODE = $ended
        } finally {
            $ended = $LASTEXITCODE
            Use-FastCores -NotMARK_F
            $global:LASTEXITCODE = $ended
        }MARK_T
    }
}
'@
$unmarked = { param([string] $Text) $Text.Replace('MARK_A', '').Replace('MARK_B', '').Replace('MARK_F', '').Replace('MARK_T', '') }
if (Find-FirstRunKept (& $unmarked $stepSample)) {
    $problems.Add("L4: the check of the test step's first run refuses a step that keeps it ($(Find-FirstRunKept (& $unmarked $stepSample))).")
}
$inBranches = @("`n`$ended = 0", "`n`$ended=0", "`n`$script:ended = 0", "`n`$global:LASTEXITCODE = 0", "`n`$ended++", "`nSet-Variable -Name ended -Value 0", "; `$ended  +=  1",
    "; return", "`nreturn", "`nexit 0", "`nbreak", "`ncontinue", "`n`$again | ForEach-Object { break }", "`nbreak outer", "`nforeach (`$ended in 0) {}",
    "`nWrite-Output 0 -OutVariable ended", "`nWrite-Output 0 -ov:ended", "`nsv ended 0", "`nset ended 0", "`nnv ended 0 -Force", "`nclv ended", "`nrv ended",
    "`n(Get-Variable ended).Value = 0", "`n(gv -Name ended).Value = 0", "`n`$ExecutionContext.SessionState.PSVariable.Set('ended', 0)", "`nSet-Item variable:ended 0",
    "`n`$variable:ended = 0", "`n[void] [int]::TryParse('0', [ref] `$ended)", "`n. { param(`$ended) } 0", "`nInvoke-Expression '`$global:LASTEXITCODE = 0'",
    "`n[scriptblock]::Create('`$ended = 0').Invoke()")
foreach ($sets in $inBranches) {
    foreach ($mark in 'MARK_A', 'MARK_B') {
        $planted = & $unmarked $stepSample.Replace($mark, $sets)
        if (-not (Find-FirstRunKept $planted)) { $problems.Add("L4: the check of the test step's first run does not see '$($sets -replace '\A[;\s]+', '')' at $mark.") }
    }
}
foreach ($plant in @(@('MARK_F', "`n            `$ended = 0"), @('MARK_F', "`n            `$global:LASTEXITCODE = 0"), @('MARK_T', "`n        `$global:LASTEXITCODE = 0"),
        @('        } finally {', "        } catch { `$global:LASTEXITCODE = 0 } finally {"), @('        try {', "        try {`n            trap { `$global:LASTEXITCODE = 0; continue }"))) {
    $planted = & $unmarked $stepSample.Replace($plant[0], $plant[1])
    if (-not (Find-FirstRunKept $planted)) { $problems.Add("L4: the check of the test step's first run does not see '$($plant[1].Trim())' at '$($plant[0].Trim())'.") }
}
# (And a clean block after the step's end block, where the parser knows one: PowerShell 7.3 and later, as CTest runs this.)
if ($PSVersionTable.PSVersion -ge [version] '7.3') {
    $planted = & $unmarked $stepSample.Replace('    Step "test $preset" {', '    Step "test $preset" { end {').Replace("}MARK_T`n    }", "}MARK_T`n    } clean { `$global:LASTEXITCODE = 0 } }")
    if ($planted -ceq (& $unmarked $stepSample) -or -not $planted.Contains('clean {')) { $problems.Add("L4: the clean block's plant in the step's sample was not made.") }
    elseif (-not (Find-FirstRunKept $planted)) { $problems.Add("L4: the check of the test step's first run does not see a clean block after the step's end block.") }
}
# The gate runs these guards and the margin step, on lines of their own that are not commented out
# (L-3, G5; round 2, M1).
if ($gate -notmatch "(?m)^\s*Step 'review follow-up guards' \{ & \(Join-Path \`$PSScriptRoot 'test_review_guards\.ps1'\) \}") {
    $problems.Add('L-3: tools/check.ps1 no longer runs the review follow-up guards.')
}
if ($gate -notmatch "(?m)^\s*Step `"time margins \`$preset`" \{ & \(Join-Path \`$PSScriptRoot 'test_time_margins\.ps1'\) -Preset \`$preset -Since \`$script:testsBegan \}") {
    $problems.Add('L-1: tools/check.ps1 no longer looks at how close each program came to its limit.')
}
# The gate fuzzes the readers of what a device sends, on a line of its own, for its bounded time and not as the canary
# proof (whose finding of a canary passes); the step fails on what a target finds, and the gate's preset is never the
# canaries' (FUZZ, 2026-11-17).
# The step stands among the gate's own (indented as they are, not in a branch of its own), runs fuzz.ps1 for its time,
# and fails where fuzz.ps1 ends well without its last line; and the gate fails where the step never ran at all, in
# whatever branch (outside review of FUZZ, L1).
$fuzzStepOfTheGate = '(?m)^ {8}Step ''fuzz'' \{\r?\n' +
    '\s*pwsh -NoProfile -File \(Join-Path \$PSScriptRoot ''fuzz\.ps1''\) -Minutes \d+ -FastCores \| ForEach-Object \{ \$_; \$last = \$_ \}\r?\n' +
    '\s*if \(\$LASTEXITCODE -eq 0 -and \$last -ne ''No fuzz target found anything\.''\) \{\r?\n' +
    '[^\r\n]*\r?\n' +
    '\s*\$global:LASTEXITCODE = 1\r?\n'
if ($gate -notmatch $fuzzStepOfTheGate) {
    $problems.Add('FUZZ: tools/check.ps1 no longer runs the fuzz targets among its steps (Step ''fuzz'', tools/fuzz.ps1 -Minutes n), or no longer fails where fuzz.ps1 does not end saying that nothing was found.')
}
if ($gate -notmatch "(?m)^\s*foreach \(\`$must in 'fuzz', 'review follow-up guards'\) \{\r?\n\s*if \(-not \(\`$steps \| Where-Object \{ \`$_ -like `"\`$\{must\}: \*`" \}\)\) \{\r?\n\s*\`$failed\.Add\(") {
    $problems.Add('FUZZ: tools/check.ps1 no longer fails where its fuzz step, or its guards, never ran.')
}
$fuzzStep = (Get-Content -LiteralPath "$root/tools/fuzz.ps1" -Raw) -replace '(?s)<#.*?#>', ''
# The gate's own branch: a target that exited otherwise than well, kept an input, or fuzzed nothing, fails the step; the
# step's end exits 1 on any failure, and says its last line only after that (outside review of FUZZ, L1 and L2).
$gateBranch = '(?m)^\s*\} elseif \(\$code -ne 0 -or \$kept\.Count -gt 0 -or -not \$read\.Inited -or \$read\.Runs -eq 0\) \{\r?\n\s*\$failed\+\+\s*$'
$theEnd = '(?m)^if \(\$failed -gt 0\) \{\r?\n(?:[^\r\n]*\r?\n){2}\s*exit 1\r?\n\}\r?\n' +
    'Write-Output \$\(if \(\$Canary\) \{ "[^"]*" \} else \{ ''No fuzz target found anything\.'' \}\)\r?\nexit 0\s*$'
if ($fuzzStep -notmatch $gateBranch -or $fuzzStep -notmatch $theEnd -or
    $fuzzStep -notmatch "\`$preset = if \(\`$Canary\) \{ 'fuzz-canary' \} else \{ 'fuzz' \}") {
    $problems.Add('FUZZ: tools/fuzz.ps1 no longer fails on a finding or on a target that fuzzed nothing, or no longer keeps the canaries to their own preset.')
}
# The gate's runs held to the fast cores where a PC has two kinds (L3), after the build; slow inputs said and no finding,
# the rest counted however old (L4).
if ($fuzzStep -notmatch '(?m)^if \(\$FastCores\) \{ Use-FastCores 6>&1 \}\s*$' -or
    $fuzzStep -notmatch '(?m)^\s*\$kept = @\(\$all \| Where-Object \{ \$_\.Name -notlike ''slow-unit-\*'' \}\)\s*$') {
    $problems.Add('FUZZ: tools/fuzz.ps1 no longer holds the gate''s runs to the fast cores, or no longer counts every finding but a slow input.')
}
# A target that cannot be started fails the step, and no other target's process stands in for it (L2): both where its
# seeds are read alone and where it is fuzzed.
$notStarted = '(?m)^\s*if \(\$process -isnot \[Diagnostics\.Process\]\) \{\r?\n(?:\s*#[^\r\n]*\r?\n)?\s*\$failed\+\+\s*$'
if ([regex]::Matches($fuzzStep, $notStarted).Count -lt 2 -or $fuzzStep -notmatch '-ErrorAction Stop') {
    $problems.Add('FUZZ: tools/fuzz.ps1 no longer fails where a target cannot be started.')
}
$fuzzPresets = Get-Content -LiteralPath "$root/CMakePresets.json" -Raw | ConvertFrom-Json
$gatePreset = @($fuzzPresets.configurePresets | Where-Object name -eq 'fuzz')
if ($gatePreset.Count -ne 1 -or $gatePreset[0].cacheVariables.QKVM_FUZZ -ne 'ON' -or $gatePreset[0].cacheVariables.QKVM_FUZZ_CANARY -ne 'OFF') {
    $problems.Add('FUZZ: the fuzz preset is not QKVM_FUZZ ON with QKVM_FUZZ_CANARY OFF in so many words.')
}
$top = Get-Content -LiteralPath "$root/CMakeLists.txt" -Raw
# Registered with its build folder, configuration and CTest, in so many words, letter case included: without -BuildDir
# CTest runs the guard without its build part (the screens' limits, and the programs judged by the clock run alone), in
# every preset. The gate's margin step refused that, as it holds the registration from CTest's own list
# (tools/test_time_margins.ps1), but every other CTest run passed: a builder's, a box job's, an Arm leg's (the
# review of 0.2.1). ${cmake_binary_dir} is another variable, unknown and empty; and CMAKE_BINARY_DIR shadowed by
# a normal variable passes the text, which the guard's first lines and the margin step see as the empty folder CTest
# gives it (the review of 0.2.1).
$registered = '(?m)^add_test\(NAME test_review_guards\s+' +
    'COMMAND "\$\{QKVM_PWSH\}" -NoProfile -File "\$\{CMAKE_CURRENT_SOURCE_DIR\}/tools/test_review_guards\.ps1"\s+' +
    '-BuildDir "\$\{CMAKE_BINARY_DIR\}" -Config "\$<CONFIG>" -Ctest "\$\{CMAKE_CTEST_COMMAND\}"\)'
if ($top -cnotmatch $registered) {
    $problems.Add('L-3: CMakeLists.txt no longer registers test_review_guards with -BuildDir "${CMAKE_BINARY_DIR}" -Config "$<CONFIG>" -Ctest "${CMAKE_CTEST_COMMAND}", without which its build part never runs.')
}
# And registered as the gate runs it, its step under the check's strict mode (tools/test_review_guards_as_gate.ps1): the
# guard passed every build and stopped gate box31 at a property that strict mode refuses (2026-11-28).
$asGate = '(?m)^add_test\(NAME test_review_guards_as_gate\s+' +
    'COMMAND "\$\{QKVM_PWSH\}" -NoProfile -NonInteractive -File "\$\{CMAKE_CURRENT_SOURCE_DIR\}/tools/test_review_guards_as_gate\.ps1"\)'
if ($top -cnotmatch $asGate) {
    $problems.Add('BOX31: CMakeLists.txt no longer registers test_review_guards_as_gate, which runs the gate''s step of these guards as tools/check.ps1 runs it, under its strict mode.')
}
foreach ($name in 'README.md','SPEC.md') {
    $doc = (Get-Content -LiteralPath "$root/$name" -Raw) -replace '\s+', ' '
    # Forgot password at the lock stands between the two since the check of the fixes of 0.3.0 (7d45d9af9).
    if ($doc -notmatch "control through qKVM.s interface alone, but .{0,300}?Forgot password.{0,300}?with the Windows account, a Credential Manager Restore can replace the app password record and its retry count") {
        $problems.Add("N-1: $name does not name the Restore boundary precisely.")
    }
    if ($doc -notmatch 'restoring an older backup resets the wrong-try count') {
        $problems.Add("N-1: $name does not state the older-backup retry reset.")
    }
}
# M-D4, rounds 2 and 3 (L4, L3), over a list since M6 2b: in the files that speak to libdatachannel no
# lock is taken but through Held (the mailboxes' and the registries' alike), whose one member line stands
# once among them all, in rtc_seam.h; and every call into the library stands on a line of its own right
# after intoLibrary(), which counts the calls made under any of them for the test. No other file of the
# program includes the library or calls it (base, core/src, core/include, ui, engine, bench, input); the far
# ends of the tests in core/tests are not among them, and are named here as what they are.
$speaking = @('core/src/rtc_seam.h', 'core/src/webrtc_receiver.cpp', 'core/src/webrtc_offer.cpp')
$farEnds = @('core/tests/janus_by_hand.h', 'core/tests/film_sender.h', 'core/tests/jetkvm_peer_by_hand.h')
$heldMember = 'std::lock_guard<std::mutex> m_lock;'
$anyLock = '\b(lock_guard|unique_lock|scoped_lock|shared_lock)\b|\bstd::(try_)?lock\(|(\.|->)(try_)?lock(_shared)?(_for|_until)?\(|' +
    'QMutexLocker|QReadLocker|QWriteLocker|EnterCriticalSection|AcquireSRWLock'
function Find-LibraryProblems([hashtable] $sources) {
    <# What the rule above finds in a set of sources: relative path to its lines. #>
    $found = [Collections.Generic.List[string]]::new()
    $members = 0
    foreach ($name in $speaking) {
        $lines = @($sources[$name])
        if ($lines.Count -eq 0) {
            $found.Add("M-D4: $name, which speaks to the library, is not there.")
            continue
        }
        $here = @($lines | Where-Object { $_.Trim() -eq $heldMember }).Count
        $members += $here
        if ($here -ne 0 -and $name -ne 'core/src/rtc_seam.h') {
            $found.Add("M-D4: $name has Held's lock member, which is rtc_seam.h's alone.")
        }
        $before = ''
        for ($at = 0; $at -lt $lines.Count; $at++) {
            $line = $lines[$at].Trim()
            if ($line -eq '' -or $line.StartsWith('//') -or $line.StartsWith('#include')) { continue }
            if ($line -match $anyLock -and $line -ne $heldMember) {
                $found.Add("M-D4: ${name}:$($at + 1) takes a lock that is not Held: $line")
            }
            $calls = [regex]::Matches($line, '\brtc[A-Z]\w*\(').Count
            if ($calls -gt 1) {
                $found.Add("M-D4: ${name}:$($at + 1) calls the library more than once on a line.")
            } elseif ($calls -eq 1 -and $before -ne 'intoLibrary();') {
                $found.Add("M-D4: ${name}:$($at + 1) calls the library without intoLibrary() just before.")
            }
            $before = $line
        }
    }
    if ($members -ne 1) {
        $found.Add("M-D4: Held's lock member stands $members times among the files that speak to the library, not once.")
    }
    foreach ($name in $sources.Keys | Where-Object { $speaking -notcontains $_ } | Sort-Object) {
        $lines = @($sources[$name])
        for ($at = 0; $at -lt $lines.Count; $at++) {
            $line = $lines[$at].Trim()
            if ($line -match '^#\s*include\s*[<"]rtc/') {
                $found.Add("M-D4: ${name}:$($at + 1) includes the WebRTC library, which only the files that speak to it may.")
            } elseif (($line -replace '//.*$', '') -match '\brtc[A-Z]\w*\(') {
                $found.Add("M-D4: ${name}:$($at + 1) calls the WebRTC library, which only the files that speak to it may.")
            }
        }
    }
    return , $found
}
$sources = @{}
foreach ($part in 'base', 'core/src', 'core/include', 'ui', 'engine', 'bench', 'input') {
    foreach ($file in Get-ChildItem -LiteralPath "$root/$part" -Recurse -File -Include *.h, *.cpp) {
        $sources[[IO.Path]::GetRelativePath($root, $file.FullName).Replace('\', '/')] = @(Get-Content -LiteralPath $file.FullName)
    }
}
foreach ($found in (Find-LibraryProblems $sources)) { $problems.Add($found) }
foreach ($name in $farEnds) {
    if (-not (Test-Path -LiteralPath "$root/$name")) { $problems.Add("M-D4: the far end $name named here is not there.") }
}
# The rule tried on a scratch copy of the sources, in memory: each of these is refused, or the guard is
# blind to it. (A call into the library from kvmd_live.cpp, the library included there, a call in the
# receiver without intoLibrary() before it, a second lock in the receiver, Held's member in the receiver.)
$receiverName = 'core/src/webrtc_receiver.cpp'
$tries = @(
    @{ Name = 'a call from kvmd_live.cpp'; File = 'core/src/kvmd_live.cpp'; Change = { param($l) $l + 'void scratch() { rtcCreatePeerConnection(nullptr); }' } }
    @{ Name = 'the library included in kvmd_live.cpp'; File = 'core/src/kvmd_live.cpp'; Change = { param($l) @('#include <rtc/rtc.h>') + $l } }
    @{ Name = 'a call from base'; File = 'base/include/qkvm/base/clock.h'; Change = { param($l) $l + 'inline void scratch() { rtcCleanup(); }' } }
    @{ Name = 'an intoLibrary() taken out'; File = $receiverName; Change = { param($l) $i = [array]::IndexOf(@($l | ForEach-Object Trim), 'intoLibrary();'); @($l[0..($i - 1)]) + @($l[($i + 1)..($l.Count - 1)]) } }
    @{ Name = 'a second lock'; File = $receiverName; Change = { param($l) $l + 'void scratch(std::mutex& m) { const std::lock_guard<std::mutex> other(m); }' } }
    @{ Name = 'Held''s member in the receiver'; File = $receiverName; Change = { param($l) $l + "    $heldMember" } }
)
foreach ($try in $tries) {
    if (-not $sources.ContainsKey($try.File)) {
        $problems.Add("M-D4: the guard does not look at $($try.File), which it is tried on.")
        continue
    }
    $copy = $sources.Clone()
    $copy[$try.File] = @(& $try.Change @($sources[$try.File]))
    if ((Find-LibraryProblems $copy).Count -eq 0) {
        $problems.Add("M-D4: the guard does not see $($try.Name) in a scratch copy.")
    }
}

# The programs whose verdicts are by the clock, sound only where nothing runs beside them: CTest runs each alone
# (RUN_SERIAL), in every preset. A CMake change that drops it fails no case of theirs, and the gate would only run them
# beside three others, where they go red now and then (the review of 0.2.1). Read from CTest's own list of
# the build, below.
$alone = @('test_engine_native_video_realtime', 'test_engine_realtime')
function Find-NotAlone($tests) {
    <# The programs of $alone that CTest's list of tests $tests does not run alone, one line each. #>
    $found = [Collections.Generic.List[string]]::new()
    foreach ($name in $alone) {
        $test = @($tests | Where-Object name -eq $name)
        $serial = @($test.properties | Where-Object name -eq 'RUN_SERIAL' | ForEach-Object value)
        if ($test.Count -ne 1 -or $serial.Count -ne 1 -or $serial[0] -isnot [bool] -or -not $serial[0]) {
            $found.Add("L4: CTest does not run $name alone (RUN_SERIAL) in $Config; its verdicts by the clock are sound only alone.")
        }
        # (And runs it as it is written: one alone and switched off, skipped, expected to fail or passed by its words runs
        # none of those verdicts. Outside review of 0.2.1, 5.5.)
        $loose = @($test | ForEach-Object { @($_.properties) } | Where-Object { $_ -and $_.name -in 'DISABLED', 'PASS_REGULAR_EXPRESSION', 'SKIP_RETURN_CODE', 'SKIP_REGULAR_EXPRESSION', 'WILL_FAIL' } | ForEach-Object name)
        if ($loose.Count) {
            $found.Add("L4: CTest does not run $name as written in $Config (properties that switch it off, skip it, expect it to fail or pass it by its words: $($loose -join ', ')).")
        }
    }
    return , $found
}
function Find-AsGateLoose($tests) {
    <# What keeps CTest's list of tests $tests from running test_review_guards_as_gate as it is written, one line.
       (PASS_REGULAR_EXPRESSION too: CTest then passes the test by its words and not its exit code, and its line that
       fails holds the words its line that passes does; the outside review of 0.2.1.) #>
    $found = [Collections.Generic.List[string]]::new()
    $test = @($tests | Where-Object name -ceq 'test_review_guards_as_gate')
    $loose = @($test | ForEach-Object { @($_.properties) } | Where-Object { $_ -and $_.name -in 'DISABLED', 'PASS_REGULAR_EXPRESSION', 'SKIP_RETURN_CODE', 'SKIP_REGULAR_EXPRESSION', 'WILL_FAIL' } | ForEach-Object name)
    $command = @($test | ForEach-Object { @($_.command) } | ForEach-Object { "$_" })
    if ($test.Count -ne 1 -or $loose.Count -or $command.Count -eq 0 -or $command[-1] -notmatch '[\\/]tools[\\/]test_review_guards_as_gate\.ps1\z') {
        $found.Add("BOX31: CTest does not run test_review_guards_as_gate as written in $Config ($($test.Count) in its list; properties that skip it, pass it by its words, expect it to fail or switch it off: $($loose -join ', '); its command: $($command -join ' ')).")
    }
    return , $found
}

# CTest is asked for its list by tools/ctest_list.ps1 alone, which leaves the build folder's own log of the leg as it is.
foreach ($script in Get-ChildItem -LiteralPath "$root/tools" -Filter '*.ps1' -File | Where-Object Name -cne 'ctest_list.ps1') {
    if ((Get-Content -LiteralPath $script.FullName -Raw) -replace '(?m)^\s*#[^\n]*' -match ('--show' + '-only')) {
        $problems.Add("tools/$($script.Name) asks CTest for its list itself, which begins the build's log anew: Get-CTestList (tools/ctest_list.ps1) does not.")
    }
}

if ($BuildDir) {
    # (Tried on a build folder of its own, with one test and the logs of a leg that is running.)
    $tried = Join-Path ([IO.Path]::GetTempPath()) "qkvm-list-tried-$([guid]::NewGuid().ToString('N'))"
    New-Item -ItemType Directory -Path "$tried/Testing/Temporary" | Out-Null
    try {
        Set-Content -LiteralPath "$tried/CTestTestfile.cmake" -Value 'add_test([=[the one]=] "nothing")'
        foreach ($log in 'LastTest.log', 'LastTest.log.tmp', 'LastTestsFailed.log') {
            Set-Content -LiteralPath "$tried/Testing/Temporary/$log" -Value 'what the programs said'
        }
        $asItIs = { @(Get-ChildItem -LiteralPath $tried -Recurse -File | Sort-Object FullName | ForEach-Object { "$($_.Name) $((Get-FileHash -LiteralPath $_.FullName).Hash)" }) -join '; ' }
        $before = & $asItIs
        $names = @((Get-CTestList $tried $Ctest).tests | ForEach-Object { $_.name }) -join ', '
        if ($names -cne 'the one') { $problems.Add("tools/ctest_list.ps1: of a build with one test, 'the one', it lists '$names'.") }
        $after = & $asItIs
        if ($after -cne $before) { $problems.Add("tools/ctest_list.ps1: asking for the list changes the build folder: $before before, $after after.") }
    } finally {
        Remove-Item -LiteralPath $tried -Recurse -Force
    }

    # The screens programs' limits (ui/CMakeLists.txt says how each was come to): measured in Debug, and
    # Debug's borrowed for the address sanitizer (RelWithDebInfo) until they are measured there. The one
    # program they were is no more, and is not to come back unmeasured. test_engine_scene's, measured under the address
    # sanitizer itself (engine/CMakeLists.txt): two minutes in Debug and Release, and its own beside
    # four busy processes for every processor, where the sanitizer is.
    $screens = @{
        test_ui_wall_screens = @{ Debug = 840; RelWithDebInfo = 840; Release = 600 }
        test_ui_bar_screens = @{ Debug = 1050; RelWithDebInfo = 1050; Release = 600 }
        test_ui_console_screens = @{ Debug = 1100; RelWithDebInfo = 1100; Release = 600 }
        test_ui_box_screens = @{ Debug = 700; RelWithDebInfo = 700; Release = 600 }
        test_ui_kvm_box_screens = @{ Debug = 700; RelWithDebInfo = 700; Release = 600 }
        # The two boxes' screens (PERF, 2026-11-15; ui/CMakeLists.txt).
        test_ui_own_files_screens_use = @{ Debug = 300; RelWithDebInfo = 300; Release = 600 }
        test_ui_own_files_screens_hold = @{ Debug = 280; RelWithDebInfo = 280; Release = 600 }
        test_ui_own_files_screens_room = @{ Debug = 270; RelWithDebInfo = 270; Release = 600 }
        test_ui_own_files_screens_looks = @{ Debug = 320; RelWithDebInfo = 320; Release = 600 }
        test_engine_scene = @{ Debug = 120; RelWithDebInfo = 360; Release = 120 }
    }
    # (The ones measured under the address sanitizer itself: not Debug's, borrowed.)
    $measuredUnderTheSanitizer = @('test_engine_scene')
    $shown = Get-CTestList $BuildDir $Ctest
    if (@($shown.tests | Where-Object name -eq 'test_ui_screens').Count -ne 0) {
        $problems.Add('T-2/L-1: CTest has test_ui_screens again, which has no measured limit.')
    }
    if (@($shown.tests | Where-Object name -eq 'test_ui_own_files_screens').Count -ne 0) {
        $problems.Add('T-2/L-1: CTest has test_ui_own_files_screens again, the one program of 598 s of its 600.')
    }
    foreach ($name in $screens.Keys | Sort-Object) {
        $limits = $screens[$name]
        if (-not $limits.ContainsKey($Config)) {
            $problems.Add("No measured limit is known for $name in the configuration '$Config'.")
            continue
        }
        $howCome = if ($Config -eq 'RelWithDebInfo' -and $name -notin $measuredUnderTheSanitizer) { 'Debug''s, borrowed until measured here' } else { 'measured' }
        $test = @($shown.tests | Where-Object name -eq $name)
        $limit = @($test.properties | Where-Object name -eq 'TIMEOUT' | ForEach-Object value)
        if ($test.Count -ne 1 -or $limit.Count -ne 1 -or [double] $limit[0] -ne $limits[$Config]) {
            $problems.Add("T-2/L-1: CTest gives $name a limit of '$($limit -join ',')' s in $Config; $($howCome): $($limits[$Config]) s.")
        }
    }
    foreach ($found in (Find-NotAlone @($shown.tests))) { $problems.Add($found) }
    # The guards as the gate runs them are a test of this build as they are written, read from CTest's own list: once,
    # their command running tools/test_review_guards_as_gate.ps1, and with nothing that would let them be skipped, passed
    # by their words, expected to fail or switched off (the review of 0.2.1: the registration's text, held
    # above, passed a later set_tests_properties(... DISABLED TRUE) anywhere; the margin step holds test_review_guards so,
    # by its name, and both to have run and passed in the first run).
    foreach ($found in (Find-AsGateLoose @($shown.tests))) { $problems.Add($found) }
    # The rule tried on scratch copies of CTest's list: each of these is refused, or the guard is blind to it.
    $serialTries = @(
        @{ Name = 'RUN_SERIAL taken off test_engine_realtime'; Change = { param($t) foreach ($one in @($t | Where-Object name -eq 'test_engine_realtime')) { $one.properties = @($one.properties | Where-Object name -ne 'RUN_SERIAL') }; $t } }
        @{ Name = 'RUN_SERIAL false for test_engine_native_video_realtime'; Change = { param($t) foreach ($one in @($t | Where-Object name -eq 'test_engine_native_video_realtime')) { foreach ($p in @($one.properties | Where-Object name -eq 'RUN_SERIAL')) { $p.value = $false } }; $t } }
        @{ Name = 'test_engine_realtime not in the list'; Change = { param($t) @($t | Where-Object name -ne 'test_engine_realtime') } }
        @{ Name = 'DISABLED set on test_engine_realtime'; Change = { param($t) foreach ($one in @($t | Where-Object name -eq 'test_engine_realtime')) { $one.properties = @($one.properties) + [pscustomobject]@{ name = 'DISABLED'; value = $true } }; $t } }
        @{ Name = 'SKIP_RETURN_CODE set on test_engine_native_video_realtime'; Change = { param($t) foreach ($one in @($t | Where-Object name -eq 'test_engine_native_video_realtime')) { $one.properties = @($one.properties) + [pscustomobject]@{ name = 'SKIP_RETURN_CODE'; value = 0 } }; $t } }
    )
    foreach ($try in $serialTries) {
        $copy = @($shown.tests | ConvertTo-Json -Depth 20 | ConvertFrom-Json | ForEach-Object { $_ })
        if ((Find-NotAlone @(& $try.Change $copy)).Count -eq 0) {
            $problems.Add("L4: the guard does not see $($try.Name) in a scratch copy of CTest's list.")
        }
    }
    # (And the rule of the guards as the gate runs them, likewise: each of these is refused.)
    $asGate = { param($t) @($t | Where-Object name -ceq 'test_review_guards_as_gate') }
    $asGateTries = @(
        @{ Name = 'DISABLED set on test_review_guards_as_gate'; Change = { param($t) foreach ($one in (& $asGate $t)) { $one.properties = @($one.properties) + [pscustomobject]@{ name = 'DISABLED'; value = $true } }; $t } }
        @{ Name = 'WILL_FAIL set on it'; Change = { param($t) foreach ($one in (& $asGate $t)) { $one.properties = @($one.properties) + [pscustomobject]@{ name = 'WILL_FAIL'; value = $true } }; $t } }
        @{ Name = 'SKIP_RETURN_CODE set on it'; Change = { param($t) foreach ($one in (& $asGate $t)) { $one.properties = @($one.properties) + [pscustomobject]@{ name = 'SKIP_RETURN_CODE'; value = 0 } }; $t } }
        @{ Name = 'SKIP_REGULAR_EXPRESSION set on it'; Change = { param($t) foreach ($one in (& $asGate $t)) { $one.properties = @($one.properties) + [pscustomobject]@{ name = 'SKIP_REGULAR_EXPRESSION'; value = @('passed') } }; $t } }
        @{ Name = 'PASS_REGULAR_EXPRESSION set on it'; Change = { param($t) foreach ($one in (& $asGate $t)) { $one.properties = @($one.properties) + [pscustomobject]@{ name = 'PASS_REGULAR_EXPRESSION'; value = @('review follow-up guards') } }; $t } }
        @{ Name = 'its command running the plain guard'; Change = { param($t) foreach ($one in (& $asGate $t)) { $one.command = @($one.command | ForEach-Object { "$_" -replace 'test_review_guards_as_gate\.ps1\z', 'test_review_guards.ps1' }) }; $t } }
        @{ Name = 'it not in the list'; Change = { param($t) @($t | Where-Object name -cne 'test_review_guards_as_gate') } }
    )
    foreach ($try in $asGateTries) {
        $copy = @($shown.tests | ConvertTo-Json -Depth 20 | ConvertFrom-Json | ForEach-Object { $_ })
        if ((Find-AsGateLoose @(& $try.Change $copy)).Count -eq 0) {
            $problems.Add("BOX31: the guard does not see $($try.Name) in a scratch copy of CTest's list.")
        }
    }
}

# Rounds 6 and 7 of the smooth-video stage: whoever holds a stream's decoding lets go of it through
# letGoOfDecoding, which looks whether a packet waits only after letting go: a packet that came while
# it was held, whose wake found it taken, would lie there until the next one came. So the lock is
# only ever held by a unique_lock named `decoding`, never let go of by hand elsewhere, and in run()
# no return after it is held but through letGoOfDecoding. (PERF-2's stills' line: letGoOfDecoding gives
# back a card's place in the line first, then lets go of the decoding, then looks and hands in what waits
# through handIn, and does nothing more, to its closing brace; and handIn wakes the pool itself for every
# stream that is not a card's key frames. A place given back after the decoding is let go lets the next card
# and this one decode at once for a whole decoding, which a test sees only by chance: the review of abb20deb,
# L2.)
$stream = (Get-Content -LiteralPath "$root/engine/src/stream_core.cpp" -Raw) -replace '//[^\n]*', ''
if ($stream -notmatch '(?s)void StreamCore::letGoOfDecoding\(std::unique_lock<std::mutex>& decoding\)\s*\{\s*if \(keyFrameStills\(\)\) \{\s*m_gpu\.stillsGate\(\)\.leave\(m_member\);\s*\}\s*decoding\.unlock\(\);\s*bool more = false;\s*\{\s*const std::lock_guard guard\(m_inboxLock\);\s*more = !m_inbox\.empty\(\);\s*\}\s*if \(more\) \{\s*handIn\(\);\s*\}\s*\n\}(?=\n)') {
    $problems.Add('V-1: engine/src/stream_core.cpp letGoOfDecoding no longer gives back its place in the stills'' line, lets go, looks and hands in what waits, and nothing more.')
}
if ($stream -notmatch '(?s)void StreamCore::handIn\(bool fresh\)\s*\{\s*if \(gated\(\)\) \{\s*m_gpu\.stillsGate\(\)\.handIn\(m_member, fresh\);\s*\} else \{\s*m_gpu\.decodePool\(\)\.wake\(this\);\s*\}\s*\}') {
    $problems.Add('V-1: engine/src/stream_core.cpp handIn no longer wakes the pool itself for every stream but a card''s key frames.')
}
$holds = [regex]::Matches($stream, 'm_decodingLock')
$asUnique = [regex]::Matches($stream, 'std::unique_lock decoding\(m_decodingLock(, std::try_to_lock)?\);')
if ($holds.Count -ne $asUnique.Count) {
    $problems.Add('V-1: engine/src/stream_core.cpp takes m_decodingLock other than as a unique_lock named decoding.')
}
if ([regex]::Matches($stream, 'decoding\.unlock\(\)').Count -ne 1) {
    $problems.Add('V-1: engine/src/stream_core.cpp lets go of the decoding by hand outside letGoOfDecoding.')
}
# Every function of the file that takes the decoding ends with letGoOfDecoding, and returns early only
# through it (but where taking it did not succeed); no other file of the engine names the lock but
# the header that declares it, once.
$holders = 0
foreach ($function in [regex]::Matches($stream, '(?s)\n[^\n]*StreamCore::(\w+)\([^)]*\)[^\n{]*\n\{(.*?)\n\}(?=\n)')) {
    $body = $function.Groups[2].Value
    $taken = [regex]::Match($body, 'std::unique_lock decoding\(m_decodingLock(, std::try_to_lock)?\);')
    if (-not $taken.Success) { continue }
    $holders++
    $after = $body.Substring($taken.Index + $taken.Length) -replace '(?s)if \(!decoding\.owns_lock\(\)\) \{\s*return;\s*\}', ''
    if ([regex]::Matches($after, '(?<!letGoOfDecoding\(decoding\);\s*)return;').Count -ne 0) {
        $problems.Add("V-1: StreamCore::$($function.Groups[1].Value) returns, while it holds the decoding, other than through letGoOfDecoding.")
    }
    if ($after -notmatch 'letGoOfDecoding\(decoding\);\s*$') {
        $problems.Add("V-1: StreamCore::$($function.Groups[1].Value) does not end its hold of the decoding with letGoOfDecoding.")
    }
}
if ($holders -ne $asUnique.Count) {
    $problems.Add('V-1: engine/src/stream_core.cpp takes the decoding somewhere the guard does not see as a function of its own.')
}
foreach ($file in Get-ChildItem -LiteralPath "$root/engine" -Recurse -File -Include *.cpp,*.h) {
    $named = [regex]::Matches(((Get-Content -LiteralPath $file.FullName -Raw) -replace '//[^\n]*', ''), 'm_decodingLock').Count
    $expected = if ($file.Name -eq 'stream_core.cpp') { $named } elseif ($file.Name -eq 'stream_core.h') { 1 } else { 0 }
    if ($named -ne $expected) {
        $problems.Add("V-1: $($file.Name) names the decoding lock where only stream_core.cpp may take it.")
    }
}

# Every stall case has ports of its own (core/tests/signer_far_away.h): its table is tools/make_testdata.ps1's, which
# makes the certificates that name them, no port is two cases', and none is a port the profile fixtures' stand-in
# servers take (ui/tests/profile_maker.cpp), which the upgrade tests listen at again: the asker's case had 47391, and
# beside test_ui_upgrade_continuity one of the two failed (review arm 1, L7, 2026-11-21).
$stallTable = [ordered]@{}
foreach ($found in [regex]::Matches((Get-Content -LiteralPath "$root/core/tests/signer_far_away.h" -Raw),
        'inline constexpr Stalls \w+\{"stalls-([a-z0-9-]+)", \{(\d+), (\d+), (\d+)\}\};')) {
    $stallTable[$found.Groups[1].Value] = @(2..4 | ForEach-Object { [int] $found.Groups[$_].Value })
}
$madeTable = [ordered]@{}
$madeText = [regex]::Match((Get-Content -LiteralPath "$root/tools/make_testdata.ps1" -Raw), '(?s)\$stalls = \[ordered\] @\{(.*?)\}\r?\n').Groups[1].Value
foreach ($found in [regex]::Matches($madeText, "'([a-z0-9-]+)' = (\d+), (\d+), (\d+)")) {
    $madeTable[$found.Groups[1].Value] = @(2..4 | ForEach-Object { [int] $found.Groups[$_].Value })
}
$fixturePorts = @([regex]::Matches((Get-Content -LiteralPath "$root/ui/tests/profile_maker.cpp" -Raw),
        'constexpr quint16 (?:serverPort|screenServerPort) = (\d+);') | ForEach-Object { [int] $_.Groups[1].Value })
$stallPorts = @($stallTable.Values | ForEach-Object { $_ })
if ($stallTable.Count -lt 10 -or $fixturePorts.Count -ne 2) {
    $problems.Add('L7: the stall cases'' table (signer_far_away.h) or the fixtures'' servers'' ports (profile_maker.cpp) are no longer where this guard reads them.')
} elseif (($stallTable.Keys -join ',') -cne ($madeTable.Keys -join ',') -or
    @($stallTable.Keys | Where-Object { ($stallTable[$_] -join ',') -cne ($madeTable[$_] -join ',') }).Count) {
    $problems.Add('L7: the stall cases of core/tests/signer_far_away.h are not tools/make_testdata.ps1''s, name for name and port for port.')
} elseif (@($stallPorts | Group-Object | Where-Object Count -gt 1).Count) {
    $problems.Add("L7: a port is two stall cases': $(@($stallPorts | Group-Object | Where-Object Count -gt 1 | ForEach-Object Name) -join ', ').")
} elseif (@($stallPorts | Where-Object { $fixturePorts -contains $_ }).Count) {
    $problems.Add("L7: a stall case takes a port of the profile fixtures' stand-in servers: $(@($stallPorts | Where-Object { $fixturePorts -contains $_ }) -join ', ').")
}
# And the same of the cases of what is fetched for a certificate (Fetches, 2-C1): tools/make_testdata.ps1's table, name
# for name and port for port, and no port of theirs is another case's, a stall case's or the fixtures' servers'.
$fetchTable = [ordered]@{}
foreach ($found in [regex]::Matches((Get-Content -LiteralPath "$root/core/tests/signer_far_away.h" -Raw),
        'inline constexpr Fetches \w+\{"fetches-([a-z0-9-]+)", (\d+), (\d+)\};')) {
    $fetchTable[$found.Groups[1].Value] = @(2..3 | ForEach-Object { [int] $found.Groups[$_].Value })
}
$madeFetches = [ordered]@{}
$madeText = [regex]::Match((Get-Content -LiteralPath "$root/tools/make_testdata.ps1" -Raw), '(?s)\$fetches = \[ordered\] @\{(.*?)\}\r?\n').Groups[1].Value
foreach ($found in [regex]::Matches($madeText, "'([a-z0-9-]+)' = (\d+), (\d+)")) {
    $madeFetches[$found.Groups[1].Value] = @(2..3 | ForEach-Object { [int] $found.Groups[$_].Value })
}
$fetchPorts = @($fetchTable.Values | ForEach-Object { $_ })
if ($fetchTable.Count -lt 5) {
    $problems.Add('2-C1: the cases of what is fetched (Fetches, signer_far_away.h) are no longer where this guard reads them.')
} elseif (($fetchTable.Keys -join ',') -cne ($madeFetches.Keys -join ',') -or
    @($fetchTable.Keys | Where-Object { ($fetchTable[$_] -join ',') -cne ($madeFetches[$_] -join ',') }).Count) {
    $problems.Add('2-C1: the cases of what is fetched of core/tests/signer_far_away.h are not tools/make_testdata.ps1''s, name for name and port for port.')
} elseif (@(@($fetchPorts + $stallPorts + $fixturePorts) | Group-Object | Where-Object Count -gt 1).Count) {
    $problems.Add("2-C1: a port of a case of what is fetched is another's: $(@(@($fetchPorts + $stallPorts + $fixturePorts) | Group-Object | Where-Object Count -gt 1 | ForEach-Object Name) -join ', ').")
}
# And the program's own fetcher of what a certificate names is put before Windows' own first of all, in the program's
# main, before anything that could speak to anything is made (2-C1, certificate_fetches.h): main's first statement,
# comments aside. (Every speaker of TLS has it done again, useWindowsOwnTls, which test_core_tls tries; the program's
# main runs in no test.)
if ((Get-Content -LiteralPath "$root/ui/main.cpp" -Raw) -notmatch
    '(?s)\bint main\(int argc, char\* argv\[\]\)\s*\{(\s*//[^\n]*)*\s*static_cast<void>\(qkvm::core::refuseCertificateFetches\(\)\);') {
    $problems.Add('2-C1: the program''s main (ui/main.cpp) does not put its fetcher of what a certificate names in place first of all: its first statement is to be static_cast<void>(qkvm::core::refuseCertificateFetches());.')
}

# The tests' seams of the 0.2.1 round (outside review of 0.2.1) are in the program's own code, where a test must
# reach them, and so in every build, the one that is handed out too: each is a function or a clock that the program
# never sets and a case sets for itself. What keeps them out of a user's reach is that nothing of the program names one
# but the files that hold and hear it: no input, setting or variable of the environment comes near. A file of the
# program (outside a tests folder) that names one beside those is said; and so is one of those that no longer names it,
# so that the table here follows a seam that moves. Nor does a file of the program, those among them, set one to
# anything (`seam = ...`, `.seam = ...`) but nothing ({} or nullptr) or another of them that it hands on (outside review
# of 0.2.1: a line in a seam's own file that set it passed). (ScreenReader's fourth argument was a fifth name of
# a seam, beforeReading, which the table did not have; it is ScreenReader::ForTests::whileReading now.)
$seams = [ordered]@{
    'clockForTests'      = @('core/include/qkvm/core/video_diagnostics.h', 'core/src/video_diagnostics.cpp')
    'clocksAhead'        = @('core/src/line_threads.h', 'core/src/line_threads.cpp', 'core/src/device_line.cpp')
    'aboutToGive'        = @('core/src/line_threads.h', 'core/src/line_threads.cpp', 'core/src/device_line.cpp')
    'holdsAPlace'        = @('core/include/qkvm/core/local_wall.h', 'core/src/local_wall.cpp')
    'streamQuietBy'      = @('core/include/qkvm/core/kvmd_device.h', 'core/include/qkvm/core/kvmd_stream.h', 'core/src/kvmd_stream.cpp')
    'streamPictureBy'    = @('core/include/qkvm/core/kvmd_device.h', 'core/include/qkvm/core/kvmd_stream.h', 'core/src/kvmd_stream.cpp')
    'clockBy'            = @('core/include/qkvm/core/kvmd_device.h', 'core/include/qkvm/core/kvmd_stream.h', 'core/src/kvmd_device.cpp', 'core/src/kvmd_stream.cpp')
    'whileAFrameIsRead'  = @('core/include/qkvm/core/server_screen.h', 'core/src/screen_reader.h', 'core/src/server_screen.cpp')
    'whileReading'       = @('bmc/include/qkvm/bmc/aspeed.h', 'core/src/screen_reader.h', 'core/src/screen_reader.cpp', 'core/src/server_screen.cpp')
    'beforeALockIsLetGo' = @('core/src/watched_lock.h', 'core/include/qkvm/core/video_diagnostics.h', 'core/src/video_diagnostics.cpp', 'core/src/screen_reader.h', 'core/src/screen_reader.cpp')
    # (The reader's two more, which this table did not name until the review of the 0.2.1 round, L5, and the gate's run
    # of that round, which saw their plumbing as lines it did not know: where a session's picture is made, outside review
    # of 0.2.1, 5.1, and between a hand-over's two locks, outside review of 0.2.1, 5.12. Held and heard by the reader
    # alone: ServerScreen's readersSeams hands on whileReading and no other.)
    'beforeMakingAScreen'        = @('core/src/screen_reader.h', 'core/src/screen_reader.cpp')
    'betweenTheLocksOfAHandOver' = @('core/src/screen_reader.h', 'core/src/screen_reader.cpp')
    # (A lock whose seam is its constructor's argument, which has no name: outside review of 0.2.1.)
    'WatchedLock'        = @('core/src/watched_lock.h', 'core/src/video_diagnostics.cpp', 'core/src/screen_reader.h', 'core/src/screen_reader.cpp')
    # (What holds the seams of the video diagnostics and of the reader, and the diagnostics' two of their own: whatever
    # the form, a file that makes or fills one names it, outside review of 0.2.1. watched_lock.h names ForTests in
    # what it says alone.)
    'ForTests'           = @('core/include/qkvm/core/video_diagnostics.h', 'core/src/video_diagnostics.cpp', 'core/src/screen_reader.h', 'core/src/screen_reader.cpp', 'core/src/server_screen.cpp', 'core/src/watched_lock.h')
    'beforeWriting'      = @('core/include/qkvm/core/video_diagnostics.h', 'core/src/video_diagnostics.cpp')
    'beforeStarting'     = @('core/include/qkvm/core/video_diagnostics.h', 'core/src/video_diagnostics.cpp')
    # (The program's fetcher's, 2-C1: a refused asking is said to it, and a test holds it there; and a stand-in for
    # Windows' own fetcher where Windows' list of roots goes on.)
    'whileRefusing'      = @('core/include/qkvm/core/certificate_fetches.h', 'core/src/certificate_fetches.cpp')
    'insteadOfWindows'   = @('core/include/qkvm/core/certificate_fetches.h', 'core/src/certificate_fetches.cpp')
    # (The asker's for lists of revoked certificates: a test's own answer to whether a list's place is there.)
    'placeIsThere'       = @('core/include/qkvm/core/certificate_revocation.h', 'core/src/certificate_revocation.cpp')
    # (The engine's, 9-C1: a test holds a decoding there, past the end of its window.)
    'packetTaken'        = @('engine/include/qkvm/engine/gpu.h', 'engine/src/gpu_core.h')
}
# (A seam is handed on by its own name: what holds seams, ForTests, and a lock, WatchedLock, are not.)
$anySeam = ($seams.Keys | Where-Object { $_ -cnotin 'ForTests', 'WatchedLock' } | ForEach-Object { [regex]::Escape($_) }) -join '|'
# Nor is a seam set in a way that names none (outside review of 0.2.1), comments aside: aspeed::Screen's setter
# called anywhere but where the reader hands on its own (`whileReading(...)` has no `=`); a ForTests filled by place
# and not by name (`ForTests{f, g}`, or `ForTests t = {f, g}`), or as an unnamed brace that is
# the argument of what holds one (`VideoDiagnostics(path, n, {{}, {}, f})`: one made with its third, a ScreenReader
# with its fourth, outside the files that hold it and hand it on); and a WatchedLock made with an argument anywhere
# but in its own header (its seam is that argument).
$setterCalls = @{ 'bmc/include/qkvm/bmc/aspeed.h' = 1; 'core/src/screen_reader.cpp' = 1 } # (its definition, and the call)
$heldBy = [ordered]@{
    'VideoDiagnostics' = @{ Most = 2; Holders = @('core/include/qkvm/core/video_diagnostics.h', 'core/src/video_diagnostics.cpp') }
    'ScreenReader'     = @{ Most = 3; Holders = @('core/src/screen_reader.h', 'core/src/screen_reader.cpp', 'core/src/server_screen.cpp') }
}
# How many arguments the call or brace that opens at $open has: its commas outside any bracket within it.
function Get-ArgumentCount([string] $code, [int] $open) {
    $depth = 0
    $commas = 0
    $any = $false
    for ($at = $open; $at -lt $code.Length; ++$at) {
        $c = $code[$at]
        if ('({['.Contains($c)) {
            ++$depth
            if ($depth -eq 1) { continue }
        } elseif (')}]'.Contains($c)) {
            --$depth
            if ($depth -eq 0) { break }
        } elseif ($c -eq ',' -and $depth -eq 1) {
            ++$commas
        }
        if (-not [char]::IsWhiteSpace($c)) { $any = $true }
    }
    if ($any) { $commas + 1 } else { 0 }
}
# Where the bracket that opens at $open closes, or -1.
function Find-Closing([string] $code, [int] $open) {
    $depth = 0
    for ($at = $open; $at -lt $code.Length; ++$at) {
        $c = $code[$at]
        if ('({['.Contains($c)) {
            ++$depth
        } elseif (')}]'.Contains($c)) {
            --$depth
            if ($depth -eq 0) { return $at }
        }
    }
    -1
}
# C++ without its comments of a line: a // in a string or a character is the string's, and what follows it on the line
# is read (outside review of 0.2.1: "http://..." hid the rest of its line).
function Remove-LineComments([string] $text) {
    [regex]::Replace($text, '("(?:\\.|[^"\\\n])*"|''(?:\\.|[^''\\\n])*'')|//[^\n]*', { param($m) $m.Groups[1].Value })
}
# The structs of times and numbers that hold a seam among their members (outside review of 0.2.1), and so may be
# filled by place up to it. One filled by place (`KvmdDevice::Pace pace{...}`, `LocalWall::Own own = {...}`) with as
# many as the place of its first seam sets that seam by place, as a ForTests filled by place would, and is said; none is
# filled by place in the program. The place is read from the struct itself, counting its members (a function or a type
# among them is none), so that a member put before the seam moves it. Named in full anywhere, and by its own name in
# its own files. (An unnamed brace handed to what takes one, `KvmdDevice(where, password, {...})`, is not read here.)
$filledByPlace = @(
    @{ Struct = 'Pace'; Owner = 'KvmdDevice'; Header = 'core/include/qkvm/core/kvmd_device.h'; Files = @('core/include/qkvm/core/kvmd_device.h', 'core/src/kvmd_device.cpp') }
    @{ Struct = 'Limits'; Owner = 'ServerScreen'; Header = 'core/include/qkvm/core/server_screen.h'; Files = @('core/include/qkvm/core/server_screen.h', 'core/src/server_screen.cpp') }
    @{ Struct = 'Pace'; Owner = 'CertificateRevocation'; Header = 'core/include/qkvm/core/certificate_revocation.h'; Files = @('core/include/qkvm/core/certificate_revocation.h', 'core/src/certificate_revocation.cpp') }
    @{ Struct = 'Own'; Owner = 'LocalWall'; Header = 'core/include/qkvm/core/local_wall.h'; Files = @('core/include/qkvm/core/local_wall.h', 'core/src/local_wall.cpp') }
)
# The place among a struct's members (1 for the first) of the first that is one of $names; -1 where there is none, or
# the struct is not found once.
function Get-FirstSeamPlace([string] $file, [string] $struct, [string[]] $names) {
    $code = Remove-LineComments (Get-Content -LiteralPath "$root/$file" -Raw)
    $code = [regex]::Replace($code, '(?s)/\*.*?\*/', '')
    $found = [regex]::Matches($code, "\bstruct\s+$struct\s*\{")
    if ($found.Count -ne 1) { return -1 }
    $open = $found[0].Index + $found[0].Length - 1
    $close = Find-Closing $code $open
    if ($close -lt 0) { return -1 }
    $body = $code.Substring($open + 1, $close - $open - 1)
    $place = 0
    $start = 0
    $depth = 0
    for ($at = 0; $at -lt $body.Length; ++$at) {
        $c = $body[$at]
        $before = $body.Substring($start, $at - $start)
        if ($c -eq '{' -and $depth -eq 0 -and $before -notmatch '=' -and $before -match '\)\s*(const\s*|noexcept\s*|override\s*|final\s*)*\z') {
            # (A function's body: no member.)
            $end = Find-Closing $body $at
            if ($end -lt 0) { return -1 }
            $at = $end
            $start = $at + 1
            continue
        }
        if ('({['.Contains($c)) { ++$depth; continue }
        if (')}]'.Contains($c)) { --$depth; continue }
        if ($c -ne ';' -or $depth -ne 0) { continue }
        $statement = ($body.Substring($start, $at - $start).Trim()) -replace '\A((public|private|protected)\s*:\s*)+', ''
        $start = $at + 1
        # (A function is declared with no = but the one of `= default`, `= delete` or `= 0`.)
        $declared = $statement -replace '=\s*(default|delete|0)\s*\z', ''
        if ($statement -cmatch '\A(static|using|enum|struct|class|friend|typedef|template)\b' -or
            ($declared -notmatch '=' -and $declared -match '\)\s*(const\s*|noexcept\s*|override\s*|final\s*)*\z')) {
            continue
        }
        ++$place
        if ($statement -cmatch "\b($($names -join '|'))\s*(=[^=]|\{|\z)") { return $place }
    }
    -1
}
foreach ($placed in $filledByPlace) {
    $names = @($seams.Keys | Where-Object { $seams[$_] -contains $placed.Header })
    $placed.Place = Get-FirstSeamPlace $placed.Header $placed.Struct $names
    if ($placed.Place -lt 1) {
        $problems.Add("L5: $($placed.Header): the place of the first seam ($($names -join ', ')) among the members of $($placed.Owner)::$($placed.Struct) is not read.")
    }
}
foreach ($part in 'base', 'bmc', 'amt', 'core', 'engine', 'input', 'rfb', 'ui') {
    foreach ($file in Get-ChildItem -LiteralPath "$root/$part" -Recurse -File -Include *.cpp, *.h, *.qml) {
        $relative = $file.FullName.Substring($root.Length + 1) -replace '\\', '/'
        if ($relative -match '(^|/)tests/') { continue }
        $text = Get-Content -LiteralPath $file.FullName -Raw
        foreach ($seam in $seams.Keys) {
            if ($text -cmatch "\b$seam\b" -and $seams[$seam] -notcontains $relative) {
                $problems.Add("L5: $relative names the tests' seam $seam, which nothing of the program but $($seams[$seam] -join ', ') may.")
            }
            foreach ($set in [regex]::Matches($text, "\b$seam\s*=(?!=)\s*([^;,]*)")) {
                $to = $set.Groups[1].Value.Trim()
                if ($to -notmatch '\A(\{\s*\}|nullptr)\s*\}?\z' -and $to -cnotmatch "\b($anySeam)\b") {
                    $problems.Add("L5: $relative sets the tests' seam $seam to something ($($set.Value.Trim())): nothing of the program may.")
                }
            }
        }
        $code = Remove-LineComments $text
        $calls = [regex]::Matches($code, '\bwhileReading\s*\(').Count
        $expected = if ($setterCalls.ContainsKey($relative)) { $setterCalls[$relative] } else { 0 }
        if ($calls -ne $expected) {
            $problems.Add("L5: $relative names aspeed::Screen's seam whileReading( $calls times, where $expected may: it is set where the reader hands on its own, and nowhere else.")
        }
        foreach ($brace in [regex]::Matches($code, '(?<!struct\s+)(?<!->\s*(?:[A-Za-z_]\w*::)*)\bForTests(\s+[A-Za-z_]\w*)?\s*(=\s*)?\{(?!\s*[}.])')) {
            $problems.Add("L5: $relative fills a ForTests by place ($($brace.Value.Trim()) ...): a seam is set by its name, as this guard reads it, or not at all.")
        }
        foreach ($placed in $filledByPlace | Where-Object { $_.Place -ge 1 }) {
            # (In full: with its namespaces or without, as `qkvm::core::LocalWall::Own`. By its own name: with nothing
            # before it, or its owner.)
            $type = if ($placed.Files -contains $relative) { "(?:(?:[A-Za-z_]\w*::)*$($placed.Owner)::)?$($placed.Struct)" } else { "(?:[A-Za-z_]\w*::)*$($placed.Owner)::$($placed.Struct)" }
            foreach ($brace in [regex]::Matches($code, "(?<!struct\s+)(?<![\w:])$type(\s+[A-Za-z_]\w*)?\s*(=\s*)?\{(?!\s*[}.])")) {
                $count = Get-ArgumentCount $code ($brace.Index + $brace.Length - 1)
                if ($count -ge $placed.Place) {
                    $problems.Add("L5: $relative fills a $($placed.Owner)::$($placed.Struct) by place up to its seam, its member $($placed.Place) ($($brace.Value.Trim()) ... of $count): a seam is set by its name, as this guard reads it, or not at all.")
                }
            }
        }
        # A function or a lambda that returns a ForTests returns one by its name, or an empty one (outside review
        # of 0.2.1: `return {f, g};` names no seam, as in readersSeams of server_screen.cpp, a holder).
        foreach ($returns in [regex]::Matches($code, '\bForTests\b\s*[&*]?\s*(?:[A-Za-z_]\w*::)*[A-Za-z_]\w*\s*(?=\()|->\s*(?:[A-Za-z_]\w*::)*ForTests\b\s*[&*]?\s*(?=\{)')) {
            $open = $returns.Index + $returns.Length
            if ($code[$open] -eq '(') {
                $close = Find-Closing $code $open
                if ($close -lt 0) { continue }
                $open = $close + 1 + [regex]::Match($code.Substring($close + 1), '\A\s*(?:(?:const|noexcept|override|final)\b\s*)*').Length
                # (Else a declaration, or a ForTests made with parentheses: that names it, which the table and the
                # holders' lines below see.)
                if ($open -ge $code.Length -or $code[$open] -ne '{') { continue }
            }
            $close = Find-Closing $code $open
            if ($close -lt 0) { continue }
            foreach ($returned in [regex]::Matches($code.Substring($open, $close - $open + 1), '\breturn\b([^;]*);')) {
                if ($returned.Groups[1].Value -notmatch '\A(\s+[A-Za-z_]\w*|\s*\{\s*\})\s*\z') {
                    $problems.Add("L5: $relative returns a ForTests made otherwise than by its name ($($returned.Value.Trim())): a seam is set by its name, as this guard reads it, or not at all.")
                }
            }
        }
        foreach ($made in [regex]::Matches($code, '(?<!(class|struct)\s+)\b(VideoDiagnostics|ScreenReader)\b(\s*>)?(\s+[A-Za-z_]\w*)?\s*[({]')) {
            $holder = $heldBy[$made.Groups[2].Value]
            $count = Get-ArgumentCount $code ($made.Index + $made.Length - 1)
            if ($count -gt $holder.Most -and $holder.Holders -notcontains $relative) {
                $problems.Add("L5: $relative makes a $($made.Groups[2].Value) with $count arguments: what it holds for a test is given in $($holder.Holders -join ', ') alone.")
            }
        }
        if ($relative -ne 'core/src/watched_lock.h' -and $code -cmatch '\bWatchedLock\b(\s+[A-Za-z_]\w*)?\s*[({]\s*[^\s)}]') {
            $problems.Add("L5: $relative makes a WatchedLock with an argument ($($Matches[0].Trim())): its seam, which nothing of the program may set but what hands on a test's.")
        }
    }
}
foreach ($seam in $seams.Keys) {
    foreach ($holder in $seams[$seam]) {
        if (-not (Test-Path -LiteralPath "$root/$holder") -or (Get-Content -LiteralPath "$root/$holder" -Raw) -cnotmatch "\b$seam\b") {
            $problems.Add("L5: $holder no longer names the tests' seam ${seam}: this guard's table of the seams is to follow it.")
        }
    }
}
# The rules above read forms, and a rule made of forms keeps missing one (outside review of 0.2.1: a member
# initializer list, `m_in(...)` or the Writer's `lock(...)`; a holder's stored copy set anew, `m_clockBy = ...`; a lambda
# of its own in the one call that hands the reader's seam on). So in the files that hold a seam, and in those that keep
# one under a name of their own ($keptAs: a stored copy, a watched lock a holder makes, what makes one), every line that
# names a seam they hold or what they keep of one, comments aside, is known here word for word ($knownLines). Any other
# such line, and any of these that is no longer there, is said: a change there is a change of this table in the same
# commit, where a reviewer reads it. What a holder does with a seam on a line that names none of it (a helper's body,
# such as toldOf in screen_reader.cpp) is beyond this, and is read as the rest of the holder's code is.
$keptAs = [ordered]@{
    'bmc/include/qkvm/bmc/aspeed.h'        = '\bm_whileReading\b'
    'bmc/src/aspeed.cpp'                   = '\bm_whileReading\b'
    'core/include/qkvm/core/kvmd_stream.h' = '\b(m_quietBy|m_pictureBy|m_clockBy)\b'
    'core/src/kvmd_stream.cpp'             = '\b(m_quietBy|m_pictureBy|m_clockBy)\b'
    'core/src/line_threads.cpp'            = '\b(theClocksAhead|theGivingHook)\b'
    'core/src/certificate_fetches.cpp'     = '\btheHook\b'
    'core/src/screen_reader.h'             = '\b(m_whileReading|m_beforeMakingAScreen|m_betweenTheLocks)\b|\b(m_in|m_out)\s*[({]'
    'core/src/screen_reader.cpp'           = '\b(m_whileReading|m_beforeMakingAScreen|m_betweenTheLocks)\b|\b(m_in|m_out)\s*[({]'
    'core/src/server_screen.cpp'           = '\breadersSeams\b'
    'core/src/video_diagnostics.cpp'       = '\b(testsNow|testsPaused)\b|\block\s*[({]|\bWriter\s*>?\s*[({]'
    'core/src/watched_lock.h'              = '\bm_told\b'
}
$knownLines = [ordered]@{
    'core/include/qkvm/core/certificate_fetches.h' = @(
        'void whileRefusing(std::function<void(const QString& address)> hook);'
        'void insteadOfWindows(std::function<bool(const QString& address, unsigned long flags, const void* credentials)> hook);'
    )
    'core/src/certificate_fetches.cpp' = @(
        'Hook& theHook()'
        'Hook& hook = theHook();'
        'void whileRefusing(std::function<void(const QString& address)> hook)'
        'Hook& one = theHook();'
        'void insteadOfWindows(std::function<bool(const QString& address, unsigned long flags, const void* credentials)> hook)'
        'Hook& one = theHook();'
    )
    'core/include/qkvm/core/certificate_revocation.h' = @(
        'std::function<bool(const QString& name)> placeIsThere{};'
    )
    'core/src/certificate_revocation.cpp' = @(
        'auto by = m_pace.placeIsThere;'
    )
    'bmc/include/qkvm/bmc/aspeed.h' = @(
        'void whileReading(std::function<void()> atBlocks) { m_whileReading = std::move(atBlocks); }'
        'std::function<void()> m_whileReading;'
    )
    'bmc/src/aspeed.cpp' = @(
        'if (m_whileReading) {'
        'm_whileReading();'
    )
    'core/include/qkvm/core/kvmd_device.h' = @(
        'std::function<qint64()> clockBy;'
        'std::function<void(std::function<void()> over)> streamQuietBy;'
        'std::function<void(std::function<void()> over)> streamPictureBy;'
        'qint64 now() const { return m_pace.clockBy ? m_pace.clockBy() : m_clock.elapsed(); }'
    )
    'core/include/qkvm/core/kvmd_stream.h' = @(
        'std::function<void(std::function<void()>)> m_quietBy;'
        'std::function<void(std::function<void()>)> m_pictureBy;'
        'std::function<qint64()> m_clockBy;'
    )
    'core/include/qkvm/core/local_wall.h' = @(
        'std::function<void(const QString& id, std::function<void()> over)> holdsAPlace;'
    )
    'core/include/qkvm/core/server_screen.h' = @(
        'std::function<void(Reading)> whileAFrameIsRead;'
    )
    'engine/include/qkvm/engine/gpu.h' = @(
        'std::function<void()> packetTaken;'
    )
    'engine/src/gpu_core.h' = @(
        'if (m_options.packetTaken) {'
        'm_options.packetTaken();'
    )
    'core/include/qkvm/core/video_diagnostics.h' = @(
        'struct ForTests {'
        'std::function<void()> beforeStarting = {};'
        'std::function<void()> beforeWriting = {};'
        'std::function<void()> beforeALockIsLetGo = {};'
        'VideoDiagnostics(const QString& path, qint64 maximumBytes, ForTests forTests);'
        'static void clockForTests(Clock clock);'
    )
    'core/src/device_line.cpp' = @(
        'return clock.elapsed() + lines::clocksAhead();'
    )
    'core/src/kvmd_device.cpp' = @(
        'if (m_pace.clockBy) {'
        'return m_pace.clockBy();'
    )
    'core/src/kvmd_stream.cpp' = @(
        'm_quietBy = m_device->m_pace.streamQuietBy;'
        'm_pictureBy = m_device->m_pace.streamPictureBy;'
        'm_clockBy = m_device->m_pace.clockBy;'
        'if (!m_quietBy) {'
        'm_quietBy([stream = QPointer<KvmdStream>(this), number = m_quietNumber] {'
        'if (!m_pictureBy) {'
        'm_pictureBy([stream = QPointer<KvmdStream>(this), number = m_pictureNumber] {'
        'return m_clockBy ? m_clockBy() : m_clock.elapsed();'
    )
    'core/src/line_threads.cpp' = @(
        'Hook<>& theGivingHook()'
        'void aboutToGive(std::function<bool()> hook)'
        'theGivingHook().put(std::move(hook));'
        'theGivingHook().call();'
        'std::atomic<qint64>& theClocksAhead()'
        'void clocksAhead(qint64 ms)'
        'theClocksAhead().store(ms);'
        'qint64 clocksAhead()'
        'return theClocksAhead().load();'
    )
    'core/src/line_threads.h' = @(
        'void aboutToGive(std::function<bool()> hook);'
        'void clocksAhead(qint64 ms);'
        'qint64 clocksAhead();'
    )
    'core/src/local_wall.cpp' = @(
        'if (m_own.holdsAPlace) {'
        'm_own.holdsAPlace(one.id, [here = QPointer<LocalWall>(this), number = one.asking] {'
    )
    'core/src/screen_reader.cpp' = @(
        'ScreenReader::ScreenReader(QObject* home, std::function<void()> ready, int mostResizesASecond, ForTests forTests)'
        ': m_mostResizes(mostResizesASecond), m_whileReading(std::move(forTests.whileReading)),'
        'm_beforeMakingAScreen(std::move(forTests.beforeMakingAScreen)),'
        'm_betweenTheLocks(std::move(forTests.betweenTheLocksOfAHandOver)),'
        'm_in(toldOf(forTests.beforeALockIsLetGo, true)), m_out(toldOf(forTests.beforeALockIsLetGo, false)), m_home(home),'
        'if (m_beforeMakingAScreen) {'
        'm_beforeMakingAScreen();'
        'if (m_betweenTheLocks) {'
        'm_betweenTheLocks();'
        'if (m_whileReading) {'
        'm_screen->whileReading([told = m_whileReading] { told(ServerScreen::Reading::decoding); });'
        'if (m_whileReading) {'
        'm_whileReading(ServerScreen::Reading::begins);'
        'if (m_whileReading) {'
        'm_whileReading(ServerScreen::Reading::copyingWhole);'
        'if (m_whileReading) {'
        'm_whileReading(ServerScreen::Reading::makingAStill);'
    )
    'core/src/screen_reader.h' = @(
        'struct ForTests {'
        'std::function<void(ServerScreen::Reading)> whileReading;'
        'std::function<void(bool in)> beforeALockIsLetGo;'
        'std::function<void()> beforeMakingAScreen;'
        'std::function<void()> betweenTheLocksOfAHandOver;'
        'ScreenReader(QObject* home, std::function<void()> ready, int mostResizesASecond, ForTests forTests = {});'
        'const std::function<void(ServerScreen::Reading)> m_whileReading;'
        'const std::function<void()> m_beforeMakingAScreen;'
        'const std::function<void()> m_betweenTheLocks;'
        'WatchedLock m_in;'
        'WatchedLock m_out;'
    )
    'core/src/server_screen.cpp' = @(
        'ScreenReader::ForTests readersSeams(const ServerScreen::Limits& limits)'
        'ScreenReader::ForTests seams;'
        'seams.whileReading = limits.whileAFrameIsRead;'
        'this, [this] { takeReads(); }, m_limits.mostResizesASecond, readersSeams(m_limits)))'
    )
    'core/src/video_diagnostics.cpp' = @(
        'struct VideoDiagnostics::Writer {'
        'explicit Writer(std::function<void()> told) : lock(std::move(told)) {}'
        'std::function<void()> beforeWriting;'
        'WatchedLock lock;'
        'std::atomic<qint64 (*)()> testsNow{nullptr};'
        'std::atomic<void (*)(int)> testsPaused{nullptr};'
        'if (const auto now = testsNow.load(); now != nullptr) {'
        'if (const auto told = testsPaused.load(); told != nullptr) {'
        ': VideoDiagnostics(path, maximumBytes, ForTests{})'
        'VideoDiagnostics::VideoDiagnostics(const QString& path, qint64 maximumBytes, ForTests forTests)'
        'auto made = std::make_shared<Writer>(std::move(forTests.beforeALockIsLetGo));'
        'made->beforeWriting = std::move(forTests.beforeWriting);'
        'const std::lock_guard lock(guard);'
        'if (forTests.beforeStarting) {'
        'forTests.beforeStarting();'
        'const std::lock_guard lock(guard);'
        'const std::lock_guard lock(guard);'
        'void VideoDiagnostics::clockForTests(Clock clock)'
        'testsNow = clock.nowMs;'
        'testsPaused = clock.paused;'
        'if (!sayingDropped && beforeWriting) {'
        'beforeWriting();'
    )
    'core/src/watched_lock.h' = @(
        'class WatchedLock {'
        'WatchedLock() = default;'
        'explicit WatchedLock(std::function<void()> told) : m_told(std::move(told)) {}'
        'if (m_told) {'
        'm_told();'
        'const std::function<void()> m_told;'
    )
}
$keepers = @(@($seams.Values | ForEach-Object { $_ }) + @($keptAs.Keys) | Sort-Object -Unique)
foreach ($keeper in $keepers) {
    if (-not $knownLines.Contains($keeper)) {
        $problems.Add("L5: $keeper holds or keeps a tests' seam, and this guard knows none of its lines that name one.")
        continue
    }
    $names = @($seams.Keys | Where-Object { $seams[$_] -contains $keeper } | ForEach-Object { [regex]::Escape($_) })
    $ways = [Collections.Generic.List[string]]::new()
    if ($names.Count) { $ways.Add("\b($($names -join '|'))\b") }
    if ($keptAs.Contains($keeper)) { $ways.Add($keptAs[$keeper]) }
    $watched = $ways -join '|'
    $code = Remove-LineComments (Get-Content -LiteralPath "$root/$keeper" -Raw)
    $left = [Collections.Generic.List[string]]::new([string[]] @($knownLines[$keeper]))
    foreach ($line in @($code -split '\r?\n' | ForEach-Object { $_.Trim() } | Where-Object { $_ -cmatch $watched })) {
        if (-not $left.Remove($line)) {
            $problems.Add("L5: $keeper has a line that names a tests' seam or what it keeps of one, and that this guard does not know word for word: $line (a change there is a change of `$knownLines here, in the same commit).")
        }
    }
    foreach ($line in $left) {
        $problems.Add("L5: $keeper no longer has a line that this guard knows word for word, of a tests' seam or what it keeps of one: $line")
    }
}
foreach ($keeper in $knownLines.Keys | Where-Object { $keepers -notcontains $_ }) {
    $problems.Add("L5: this guard knows lines of $keeper, which neither holds nor keeps a tests' seam: its table is to follow them.")
}

# Every licence of the parts of other projects inside the Qt files that ship (licenses/Qt-bundled-parts.md, made from
# Qt's own bills of materials) has its text with a copy of the program, or is one that asks for none there (the outside
# review of 0.4.0, C7: six were named without their texts). Of each part's licence, each licence of an AND or a WITH,
# and of an OR the one taken, the first, as the file says: its text in the file's appendix (a heading of its id, and its
# text right below it), or in a file the appendix names that the package holds; or it is one of those that ask nothing
# of a copy of the program (their notices go with the source, which is offered), or only the lines at the file's top.
# (A text given may have a line or more of where it is from between its heading and itself.)
# A licence written with brackets is not read here, and is said.
$partsText = (Get-Content -LiteralPath "$root/licenses/Qt-bundled-parts.md" -Raw -Encoding utf8) -replace "`r`n", "`n"
$appendixAt = $partsText.IndexOf("`n## The licences above that are not SPDX's own")
$firstPartAt = $partsText.IndexOf("`n## ")
if ($appendixAt -lt 0 -or $firstPartAt -lt 0 -or $firstPartAt -ge $appendixAt) {
    $problems.Add('C7: licenses/Qt-bundled-parts.md no longer has its parts and, after them, its appendix of the licences'' texts.')
} else {
    $partsTop = $partsText.Substring(0, $firstPartAt)
    $appendix = $partsText.Substring($appendixAt)
    $textGiven = @{}
    foreach ($given in [regex]::Matches($appendix, '(?m)^### (\S+)\n\n(?:(?!```)[^\n]+\n)*\n?```\n([\s\S]*?)```$')) {
        if ($given.Groups[2].Value.Trim()) { $textGiven[$given.Groups[1].Value] = $true }
    }
    $packaging = Get-Content -LiteralPath "$root/tools/package.ps1" -Raw
    $textInFile = @{ 'Apache-2.0' = 'Mbed-TLS-license.txt'; 'MPL-2.0' = 'libdatachannel-MPL-2.0.txt' }
    $asksNothing = @('Zlib', 'Libpng', 'libpng-2.0', 'CC0-1.0')
    $linesAtTop = @{
        'IJG' = 'This software is based in part on the work of the Independent JPEG Group.'
        'FTL' = 'Portions of this software are copyright (C) The FreeType Project (https://freetype.org). All rights reserved.'
    }
    foreach ($part in @($partsText.Substring($firstPartAt + 1, $appendixAt - $firstPartAt) -split '(?m)^(?=## )' | Where-Object { $_ })) {
        $name = ($part -split "`n", 2)[0].Substring(3).Trim()
        $licences = @([regex]::Matches($part, '(?m)^- Licence: (.+)$') | ForEach-Object { $_.Groups[1].Value.Trim() })
        if ($licences.Count -ne 1) {
            $problems.Add("C7: licenses/Qt-bundled-parts.md, ${name}: $($licences.Count) lines of its licence, where one is read.")
            continue
        }
        $expression = $licences[0]
        if ($expression -match '[()]') {
            $problems.Add("C7: licenses/Qt-bundled-parts.md, ${name}: its licence ($expression) has brackets, which this guard does not read.")
            continue
        }
        $taken = ($expression -csplit '\s+OR\s+')[0]
        foreach ($id in @($taken -csplit '\s+(?:AND|WITH)\s+' | ForEach-Object { $_.Trim() })) {
            if ($textGiven.ContainsKey($id)) { continue }
            if ($textInFile.ContainsKey($id) -and $appendix.Contains('`' + $textInFile[$id] + '`') -and
                ((Test-Path -LiteralPath "$root/licenses/$($textInFile[$id])" -PathType Leaf) -or $packaging.Contains("'$($textInFile[$id])'"))) { continue }
            if ($asksNothing -ccontains $id -and $appendix -cmatch "(?<![\w-])$([regex]::Escape($id))(?![\w-])") { continue }
            if ($linesAtTop.ContainsKey($id) -and $partsTop.Contains($linesAtTop[$id])) { continue }
            $problems.Add("C7: licenses/Qt-bundled-parts.md, $name ($expression): the text of $id is neither in its appendix (### $id, its text below it) nor in a file the appendix names, and $id is not one known here to ask for none.")
        }
    }
}

if ($problems.Count) { $problems | Write-Output; exit 1 }
# (The screens programs' limits for the address sanitizer are Debug's, borrowed: said so.)
$limitsSaid = if ($Config -eq 'RelWithDebInfo') { 'the ones written down, the screens programs'' borrowed from Debug, test_engine_scene''s measured here' } else { 'the measured ones' }
# (How many lines of how many files are known word for word: said, so that a number said of them elsewhere is this
# one. Outside review of 0.2.1: 87 in 17, where 90 was said.)
$known = @($knownLines.Values | ForEach-Object { $_ }).Count
Write-Output ('Isolated retries, the guards in the gate and in every build, the margin step, the fuzz step, the Credential Manager ' +
    'boundary wording, the Qt parts'' licence texts, the WebRTC files'' lock rule and the library''s boundary (tried on a scratch copy), the decoding threads'' order and the tests'' seams named nowhere else in the program, nor filled by place (their holders'' ' + $known + ' lines in ' + $knownLines.Count + ' files that name one known word for word) passed' + $(if ($BuildDir) { "; the limits CTest applies in $Config are $limitsSaid, and it runs the programs judged by the clock alone (tried on a scratch copy)." } else { '.' }))
