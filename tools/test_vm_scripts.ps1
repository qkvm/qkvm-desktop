#Requires -Version 5.1
<#
.SYNOPSIS
The VM script's helpers, as a VM runs them: in Windows PowerShell 5.1 under strict mode 2.0, on none, one and several
of what each finds. Nothing of the script's guard or steps runs here, nothing is installed, and nothing is written
outside a scratch folder: CTest runs it in every preset (CMakeLists.txt, test_vm_scripts).

.DESCRIPTION
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\test_vm_scripts.ps1 [-Script <a VM script>] [-LintOnly]

What a PowerShell function returns is unrolled where it is taken: none comes as nothing and one as itself, and under
strict mode neither has a Count. test_upgrade_keeps_vm.ps1 stopped at step 04 on its first VM run for that: one
program running, and $ids.Count of a single number (2026-11-14). So:
  * the lint: every variable set from what a command, a pipeline or a statement gives, and then counted (.Count) or
    indexed in the same function, is one that is taken in @() (or made by New-Object, one object). (A .Length is the
    length of one string, which a command such as Join-Path gives, and is let be.);
  * the helpers: the script's own functions, taken from its syntax tree alone and run here with stand-ins for what
    they ask of Windows (its processes, their windows' titles, cmdkey, a tool), on none, one and two of each; and
    only once every command and method they call is on a list: by bare name, a command of PowerShell's that reaches
    nothing outside the scratch folder, a stand-in or one of them; a method by its name, or a type's by both (review
    012 hold, LOW 5: a list of names alone let cmdkey without .exe, a path, a module's name or .Kill() past it);
    and of those, New-Object only of a type listed, and a command that writes only to a place made of the scratch
    folder, both by their arguments as PowerShell binds them, and again at run time, where every place written to must
    resolve into the scratch folder (review 012 final, LOW 2: a name alone let a listed command make any object or write
    anywhere);
  * the titles of a profile's own views, as step 04 and step 06 expect them, from the fixtures of 0.1.0 and 0.1.1 and
    from profiles made up here;
  * the program ended by force, with none of its windows closed first, by no way at all: the program forgets a window
    a person closed, and the second VM run lost the profile's second window when one was (2026-11-14);
  * the setup suite's safeguards (-SetupScript, tools/test_setup_vm.ps1; a fresh review of the setup suite, L5: what
    proved them lived outside the tree, so that a later edit dropping one failed no test): its functions, taken from
    its syntax tree under the same guard of what they may call (its own list), and step 15's own statements, run in
    child Windows PowerShells of their own in the scratch folder, against made-up program folders, files held or
    deleted by this test's own handles, processes of its own (PING.EXE to 127.0.0.1) and a clock it moves itself: a
    file a look could not read or a folder it could not list is said so, never the end of the run, and fails the step
    that looked, named once (Add-Unread, Write-Step), never a change of Qt in step 15; a step during which the clock
    moved fails, is marked and stops the run with its summary; its waits and its setups' runs are timed by its monotonic
    clock; a wait takes only Windows' refusals for "not yet", and a refused look at the program's mutex is never "not
    started"; step 44's wait covers the folder its looks are at; a setup's child that began within 2 s before it is
    still its child, and one before that is not; and a call of UI Automation's out past its bound ends the setup and
    fails the step, a bound that leaves room past the setup's own longest wait without a message (-Iss).
-LintOnly: the lint alone (for a VM script whose helpers are not these).
#>
param(
    [string] $Script = (Join-Path $PSScriptRoot 'test_upgrade_keeps_vm.ps1'),
    [string] $Fixtures = (Join-Path (Split-Path -Parent $PSScriptRoot) 'ui\tests\fixtures\profiles'),
    [switch] $LintOnly,
    # (The setup suite whose safeguards are driven after the helpers above: below, "the setup suite's safeguards".)
    [string] $SetupScript = (Join-Path $PSScriptRoot 'test_setup_vm.ps1'),
    # (The setup's own script, whose waits the suite's bound for a hung call of UI Automation's must leave room for.)
    [string] $Iss = (Join-Path (Split-Path -Parent $PSScriptRoot) 'packaging\qkvm-desktop.iss')
)
Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

$failed = New-Object System.Collections.Generic.List[string]
$passedCount = 0
function Check([string] $Name, [scriptblock] $Test) {
    try {
        $said = @(& $Test)
        if ($said.Count) {
            $failed.Add("${Name}: $($said -join '; ')")
            Write-Output "FAILED: ${Name}: $($said -join '; ')"
        } else {
            $script:passedCount++
            Write-Output "ok: $Name"
        }
    } catch {
        $failed.Add("${Name}: threw: $($_.Exception.Message) ($($_.FullyQualifiedErrorId))")
        Write-Output "FAILED: ${Name}: threw: $($_.Exception.Message) ($($_.FullyQualifiedErrorId))"
    }
}

if ($PSVersionTable.PSVersion.Major -ne 5) { throw "Run this in Windows PowerShell 5.1, where the VMs run the script (this is $($PSVersionTable.PSVersion))." }
$Script = (Resolve-Path -LiteralPath $Script).Path
if (-not $LintOnly) { $SetupScript = (Resolve-Path -LiteralPath $SetupScript).Path }
$errors = $null
$tokens = $null
$tree = [System.Management.Automation.Language.Parser]::ParseFile($Script, [ref] $tokens, [ref] $errors)
Check 'the script parses in Windows PowerShell' { @($errors) | ForEach-Object { "line $($_.Extent.StartLineNumber): $($_.Message)" } }

# --- the lint
# What a statement gives is unrolled where it is taken, unless it is a single expression (a variable, a call of a
# method, @(...)): a command, a pipeline of more than one part, an if, a foreach, a switch.
function Test-Unrolled($Statement) {
    if ($Statement -is [System.Management.Automation.Language.PipelineAst]) {
        if ($Statement.PipelineElements.Count -ne 1) { return $true }
        $only = $Statement.PipelineElements[0]
        if ($only -is [System.Management.Automation.Language.CommandAst]) {
            return [string] $only.GetCommandName() -ne 'New-Object'
        }
        return $false
    }
    return $Statement -isnot [System.Management.Automation.Language.CommandExpressionAst]
}
function Get-FunctionOf($Ast) {
    for ($at = $Ast.Parent; $null -ne $at; $at = $at.Parent) {
        if ($at -is [System.Management.Automation.Language.FunctionDefinitionAst]) { return $at }
    }
    return $null
}
function Find-BareCounts($Tree) {
    $assigned = @($Tree.FindAll({ param($node) $node -is [System.Management.Automation.Language.AssignmentStatementAst] -and
                $node.Operator -eq 'Equals' -and $node.Left -is [System.Management.Automation.Language.VariableExpressionAst] }, $true))
    $counted = @($Tree.FindAll({ param($node)
                ($node -is [System.Management.Automation.Language.MemberExpressionAst] -and
                 $node.Expression -is [System.Management.Automation.Language.VariableExpressionAst] -and
                 $node.Member -is [System.Management.Automation.Language.StringConstantExpressionAst] -and
                 $node.Member.Value -eq 'Count') -or
                ($node -is [System.Management.Automation.Language.IndexExpressionAst] -and
                 $node.Target -is [System.Management.Automation.Language.VariableExpressionAst]) }, $true))
    foreach ($set in $assigned) {
        if (-not (Test-Unrolled $set.Right)) { continue }
        $name = $set.Left.VariablePath.UserPath
        $function = Get-FunctionOf $set
        foreach ($use in $counted) {
            $variable = if ($use -is [System.Management.Automation.Language.MemberExpressionAst]) { $use.Expression } else { $use.Target }
            if ($variable.VariablePath.UserPath -ne $name -or -not [object]::ReferenceEquals((Get-FunctionOf $use), $function)) { continue }
            "line $($set.Extent.StartLineNumber): `$$name is set from what is unrolled, and counted or indexed at line $($use.Extent.StartLineNumber) ($($use.Extent.Text)): take it in @()"
        }
    }
}
Check 'nothing unrolled is counted or indexed bare' { Find-BareCounts $tree }

# (And the lint itself: it sees each way, and lets each safe one be.)
Check 'the lint sees a function''s result counted bare, and lets @() and New-Object be' {
    $sample = @'
function Get-Some { return @(1) }
function One { $ids = Get-Some; if (-not $ids.Count) { return } }
function Two { $ids = @(Get-Some); $ids.Count; $list = New-Object System.Collections.ArrayList; $list.Count }
function Three { $first = Get-Some | Select-Object -First 1; $first[0] }
function Four { $chosen = if ($true) { Get-Some }; $chosen.Count }
function Five { $where = Join-Path 'C:\' 'here'; $where.Length; $text = 'abc'; $text.Count }
'@
    $sampleTree = [System.Management.Automation.Language.Parser]::ParseInput($sample, [ref] $null, [ref] $null)
    $found = @(Find-BareCounts $sampleTree)
    $lines = @($found | ForEach-Object { [int] ($_ -replace '^line (\d+):.*$', '$1') })
    if (($lines -join ',') -ne '2,4,5') { "the lint found lines $($lines -join ',') of the sample, not 2,4,5: $($found -join ' / ')" }
}

if ($LintOnly) {
    Write-Output ''
    if ($failed.Count) { Write-Output "$($failed.Count) of $($failed.Count + $passedCount) checks FAILED"; exit 1 }
    Write-Output "All $passedCount checks passed"; exit 0
}

# --- what the driven functions may call, before any of them is driven
# The functions driven here, and those of the script's own that they call: only these are taken from it. Each may call
# only what is listed: by bare name, PowerShell's own commands that reach nothing outside the scratch folder here, the
# stand-ins below, and these functions; methods by name, and of a type by the type and the name; a command that is
# not named only where listed, in its own function; nothing dot-sourced. Anything else (a program by a path or
# without its .exe, a command named with its module, .Kill(), .CloseMainWindow()) and nothing is driven at all.
$driven = 'Get-ProgramIds', 'Get-Titles', 'Stop-Program', 'Get-ProgramCredentials', 'Invoke-Tool', 'Write-Step', 'Wait-Until',
    'Get-ProfileTitles', 'Test-ProfileViews', 'Get-Hypervisor'
$standInNames = 'Get-CimInstance', 'cmdkey.exe', 'Get-Process', 'Stop-Process', 'taskkill.exe', 'taskkill'
$commandsListed = @('ConvertFrom-Json', 'ConvertTo-Json', 'Copy-Item', 'ForEach-Object', 'Get-ChildItem', 'Get-Content', 'Join-Path',
    'New-Item', 'New-Object', 'Out-Null', 'Set-Content', 'Sort-Object', 'Split-Path', 'Start-Sleep', 'Where-Object', 'Write-Output') +
    @($standInNames | Where-Object { $_ -notlike 'taskkill*' })
$methodsListed = 'Add', 'AddSeconds', 'Dispose', 'ToString', 'ToUniversalTime', 'WaitForExit'
$staticListed = 'Math::Max', 'Math::Min', 'QkvmVmWindows::Titles', 'Threading.Mutex::TryOpenExisting'
$unnamedListed = @{ 'Wait-Until' = @('$Condition'); 'Invoke-Tool' = @('(Join-Path $at (Split-Path -Leaf $Tool))') }
# And what those listed commands may be given (review 012 final, LOW 2: a name alone let New-Object make any object, and
# a file command write anywhere): New-Object only of a type listed (never a COM object); a command that writes only
# to a place made of the scratch folders this sets ($Out, $App), as one of
# them, a Join-Path of one with what is no absolute place, no drive, no "..", no $env:, or a variable of the function's
# own set once from one such; and no argument of either with any of those. The arguments are bound as PowerShell binds
# them (StaticParameterBinder), positional ones too. (At run time the same commands are held to the scratch folder
# again: below.)
$typesListed = 'System.Collections.ArrayList', 'System.Collections.Generic.List[string]'
$scratchRoots = 'Out', 'App'
$writesTo = @{ 'New-Item' = @('Path'); 'Set-Content' = @('Path', 'LiteralPath'); 'Copy-Item' = @('Destination') }
$writersTake = @{ 'New-Item' = @('ItemType', 'Path'); 'Set-Content' = @('Path', 'LiteralPath', 'Value', 'Encoding')
    'Copy-Item' = @('LiteralPath', 'Path', 'Destination') }
function Find-Elsewhere($Ast) {
    $parts = @($Ast.FindAll({ param($node) $node -is [System.Management.Automation.Language.StringConstantExpressionAst] -or
                $node -is [System.Management.Automation.Language.ExpandableStringExpressionAst] -or
                $node -is [System.Management.Automation.Language.VariableExpressionAst] }, $true))
    foreach ($part in $parts) {
        if ($part -is [System.Management.Automation.Language.VariableExpressionAst]) {
            if ($part.VariablePath.IsDriveQualified) { "a drive's variable, $($part.Extent.Text)" }
        } elseif ([string] $part.Value -match '^[A-Za-z]:|^[\\/]|^[A-Za-z][\w.]*::|^~|(^|[\\/])\.\.([\\/]|$)') {
            "an absolute place, a drive's or a way up, $($part.Extent.Text)"
        }
    }
}
function Test-ScratchMade($Ast, $Function, [int] $Depth = 0) {
    if ($Depth -gt 4 -or $null -eq $Ast) { return $false }
    if ($Ast -is [System.Management.Automation.Language.ParenExpressionAst]) { return Test-ScratchMade $Ast.Pipeline $Function ($Depth + 1) }
    if ($Ast -is [System.Management.Automation.Language.PipelineAst]) {
        if ($Ast.PipelineElements.Count -ne 1) { return $false }
        return Test-ScratchMade $Ast.PipelineElements[0] $Function ($Depth + 1)
    }
    if ($Ast -is [System.Management.Automation.Language.CommandExpressionAst]) { return Test-ScratchMade $Ast.Expression $Function ($Depth + 1) }
    if ($Ast -is [System.Management.Automation.Language.VariableExpressionAst]) {
        if ($Ast.VariablePath.IsDriveQualified) { return $false }
        $name = $Ast.VariablePath.UserPath
        # (No parameter of the function, which its caller sets, whatever its name; then the scratch folders; then a
        # variable of the function's own, set once, from a place made so.)
        $parameters = @(@($Function.Parameters) + @(if ($Function.Body.ParamBlock) { $Function.Body.ParamBlock.Parameters }) | Where-Object { $_ })
        if (@($parameters | Where-Object { $_.Name.VariablePath.UserPath -eq $name }).Count) { return $false }
        if ($scratchRoots -contains $name) { return $true }
        $sets = @($Function.Body.FindAll({ param($node) $node -is [System.Management.Automation.Language.AssignmentStatementAst] -and
                    $node.Left -is [System.Management.Automation.Language.VariableExpressionAst] -and
                    $node.Left.VariablePath.UserPath -eq $name }, $true))
        if ($sets.Count -ne 1 -or $sets[0].Operator -ne 'Equals') { return $false }
        return Test-ScratchMade $sets[0].Right $Function ($Depth + 1)
    }
    if ($Ast -is [System.Management.Automation.Language.CommandAst] -and [string] $Ast.GetCommandName() -eq 'Join-Path') {
        $bound = [System.Management.Automation.Language.StaticParameterBinder]::BindCommand($Ast, $true)
        $keys = @($bound.BoundParameters.Keys)
        if ($bound.BindingExceptions.Count -or @($keys | Where-Object { @('Path', 'ChildPath') -notcontains $_ }).Count -or -not ($keys -contains 'Path')) { return $false }
        if ($keys -contains 'ChildPath' -and @(Find-Elsewhere $bound.BoundParameters['ChildPath'].Value).Count) { return $false }
        return Test-ScratchMade $bound.BoundParameters['Path'].Value $Function ($Depth + 1)
    }
    return $false
}
function Find-ArgumentsUnlisted($Call, $Function, [string] $Name) {
    $bound = [System.Management.Automation.Language.StaticParameterBinder]::BindCommand($Call, $true)
    if ($bound.BindingExceptions.Count) {
        # (Not bound, so not looked at as bound: refused, and what its words hold said besides. A place under a drive
        # of no file system, $env: among them, leaves a file system's own parameters, -Encoding, without a meaning.)
        "$Name with arguments that do not bind ($(@($bound.BindingExceptions.Keys) -join ', '))"
        foreach ($element in @($Call.CommandElements | Select-Object -Skip 1)) { foreach ($word in @(Find-Elsewhere $element)) { "$Name is given $word" } }
        return
    }
    $keys = @($bound.BoundParameters.Keys)
    if ($Name -eq 'New-Object') {
        # (A COM object has no type name, and so none listed.)
        $type = if ($keys -contains 'TypeName') { $bound.BoundParameters['TypeName'].Value } else { $null }
        if ($type -isnot [System.Management.Automation.Language.StringConstantExpressionAst] -or -not ($typesListed -contains [string] $type.Value)) {
            "New-Object of $(if ($type) { $type.Extent.Text } else { 'no type' }), which is not listed"
        }
    } else {
        foreach ($key in @($keys | Where-Object { $writersTake[$Name] -notcontains $_ })) { "$Name with -$key" }
        $targets = @($writesTo[$Name] | Where-Object { $keys -contains $_ })
        if (-not $targets.Count) { "$Name with no place it writes to" }
        foreach ($target in $targets) {
            $place = $bound.BoundParameters[$target].Value
            if (-not (Test-ScratchMade $place $Function)) { "$Name writes to $($place.Extent.Text), which is not made of the scratch folder" }
        }
    }
    foreach ($key in $keys) { foreach ($word in @(Find-Elsewhere $bound.BoundParameters[$key].Value)) { "$Name is given $word" } }
}
# What a driven function may not do to the harness that drives it (outside review of 0.1.2, T4: one that set
# $script:scratch made the harness's cleanup remove another folder): set a variable of the script's or the global scope,
# or of a drive ($env: among them), as the harness's own are (by =, by ++ or --); set a part of one that is neither its
# parameter nor its own (an index, a property); or define a function, which would come before the harness's commands.
function Find-HarnessReaches([object[]] $Functions) {
    foreach ($function in $Functions) {
        $parameters = @(@($function.Parameters) + @(if ($function.Body.ParamBlock) { $function.Body.ParamBlock.Parameters }) |
                Where-Object { $_ } | ForEach-Object { $_.Name.VariablePath.UserPath })
        $own = @($function.Body.FindAll({ param($node) $node -is [System.Management.Automation.Language.AssignmentStatementAst] -and
                    $node.Left -is [System.Management.Automation.Language.VariableExpressionAst] }, $true) |
                ForEach-Object { $_.Left.VariablePath.UserPath })
        $sets = @($function.Body.FindAll({ param($node) $node -is [System.Management.Automation.Language.AssignmentStatementAst] -or
                    ($node -is [System.Management.Automation.Language.UnaryExpressionAst] -and
                     @('PlusPlus', 'MinusMinus', 'PostfixPlusPlus', 'PostfixMinusMinus') -contains [string] $node.TokenKind) }, $true))
        foreach ($set in $sets) {
            $where = "$($function.Name), line $($set.Extent.StartLineNumber)"
            $target = if ($set -is [System.Management.Automation.Language.AssignmentStatementAst]) { $set.Left } else { $set.Child }
            $variables = @($target.FindAll({ param($node) $node -is [System.Management.Automation.Language.VariableExpressionAst] }, $true))
            foreach ($variable in $variables) {
                $path = $variable.VariablePath
                if ($path.IsScript -or $path.IsGlobal -or $path.IsDriveQualified) { "${where}: sets $($variable.Extent.Text), which is not its own" }
            }
            if ($target -isnot [System.Management.Automation.Language.VariableExpressionAst] -and $variables.Count) {
                $base = $variables[0].VariablePath.UserPath
                if (-not ($parameters -contains $base) -and -not ($own -contains $base)) { "${where}: sets a part of `$$base, which is not its own" }
            }
        }
        foreach ($inner in @($function.Body.FindAll({ param($node) $node -is [System.Management.Automation.Language.FunctionDefinitionAst] }, $true))) {
            "$($function.Name), line $($inner.Extent.StartLineNumber): defines a function of its own, $($inner.Name)"
        }
    }
}
function Find-UnlistedCalls([object[]] $Functions, [string[]] $Commands) {
    foreach ($function in $Functions) {
        $calls = @($function.Body.FindAll({ param($node) $node -is [System.Management.Automation.Language.CommandAst] -or
                    $node -is [System.Management.Automation.Language.InvokeMemberExpressionAst] }, $true))
        foreach ($call in $calls) {
            $where = "$($function.Name), line $($call.Extent.StartLineNumber)"
            if ($call -is [System.Management.Automation.Language.CommandAst]) {
                $first = $call.CommandElements[0]
                # (A name with a path, or with its module before it, is never one of the bare names listed; nor is a
                # file that is dot-sourced one that is named here.)
                if ($first -is [System.Management.Automation.Language.StringConstantExpressionAst]) {
                    $name = [string] $first.Value
                    if (-not ($Commands -contains $name)) { "${where}: calls $name, which is not listed" }
                    elseif ($name -eq 'New-Object' -or $writesTo.ContainsKey($name)) {
                        foreach ($said in @(Find-ArgumentsUnlisted $call $function $name)) { "${where}: $said" }
                    }
                } elseif ($first -isnot [System.Management.Automation.Language.ScriptBlockExpressionAst]) {
                    $allowed = @(if ($unnamedListed.ContainsKey($function.Name)) { $unnamedListed[$function.Name] })
                    if (-not ($allowed -ccontains $first.Extent.Text)) { "${where}: calls $($first.Extent.Text), which is not named" }
                }
            } else {
                if ($call.Member -isnot [System.Management.Automation.Language.StringConstantExpressionAst]) { "${where}: calls a method that is not named: $($call.Extent.Text)"; continue }
                $method = [string] $call.Member.Value
                if ($call.Static -and $call.Expression -is [System.Management.Automation.Language.TypeExpressionAst]) {
                    $key = "$($call.Expression.TypeName.FullName)::$method"
                    if (-not ($staticListed -contains $key)) { "${where}: calls $key, which is not listed" }
                } elseif (-not ($methodsListed -contains $method)) { "${where}: calls .$method(), which is not listed" }
            }
        }
    }
}
$defined = @{}
foreach ($one in @($tree.EndBlock.Statements | Where-Object { $_ -is [System.Management.Automation.Language.FunctionDefinitionAst] })) { $defined[$one.Name] = $one }
# The functions named that the script defines, and the functions of its own that they call, by name, and those in turn
# (the ones named first). A name may stand for several definitions (Get-AllDefinitions: one defined in a block as well
# as at the top): each is walked. Those named in -Except are neither taken nor walked into.
function Get-OwnClosure([hashtable] $Defined, [string[]] $Names, [string[]] $Except = @()) {
    $taken = New-Object System.Collections.Generic.List[string]
    $toTake = New-Object System.Collections.Generic.Queue[string]
    foreach ($name in $Names) { $toTake.Enqueue($name) }
    while ($toTake.Count) {
        $name = $toTake.Dequeue()
        if ($taken.Contains($name) -or -not $Defined.ContainsKey($name) -or $Except -contains $name) { continue }
        $taken.Add($name)
        foreach ($definition in @($Defined[$name])) {
            foreach ($call in @($definition.Body.FindAll({ param($node) $node -is [System.Management.Automation.Language.CommandAst] }, $true))) {
                $called = [string] $call.GetCommandName()
                if ($called -and $Defined.ContainsKey($called)) { $toTake.Enqueue($called) }
            }
        }
    }
    return @($taken)
}
$closure = @(Get-OwnClosure $defined $driven)
$functions = @($closure | ForEach-Object { $defined[$_] })
# Every function a script defines, wherever: at its top, or inside a block or another function (the outside review of
# 0.2.1: only the top's were walked, so that a helper defined in a block was never looked at); by name, each
# name with all its definitions.
function Get-AllDefinitions($Tree) {
    $all = @{}
    foreach ($one in @($Tree.FindAll({ param($node) $node -is [System.Management.Automation.Language.FunctionDefinitionAst] }, $true))) {
        if (-not $all.ContainsKey($one.Name)) { $all[$one.Name] = New-Object System.Collections.ArrayList }
        [void] $all[$one.Name].Add($one)
    }
    return $all
}
# The C# types a script adds (Add-Type -TypeDefinition's classes and structs, -MemberDefinition's -Namespace.-Name), each
# with the C# text it is made of: by its bare name and by its whole one, as PowerShell names it, with the namespaces and
# the classes it stands in (namespace Q { class W { class In } } as W, Q.W, In and Q.W+In; the outside review of
# 0.2.1: a class in a namespace, used by that name, was not found). (By its text: a namespace or class named
# where a brace of a string or a comment stands between is beyond what this reads, and is named by its bare name still.)
function Get-AddedTypes($Tree) {
    $types = @{}
    foreach ($add in @($Tree.FindAll({ param($node) $node -is [System.Management.Automation.Language.CommandAst] -and [string] $node.GetCommandName() -match '\A(Microsoft\.PowerShell\.Utility\\)?Add-Type\z' }, $true))) {
        $text = $add.Extent.Text
        # Every namespace, class and struct with where it stands, and every brace: each scope ends at the brace that
        # closes the one it opened with (a namespace ended by ';' stands to the end).
        $scopes = New-Object System.Collections.ArrayList
        $depth = 0
        foreach ($found in [regex]::Matches($text, '\b(namespace|class|struct)\s+([A-Za-z_][\w.]*)\s*(;)?|[{}]')) {
            if ($found.Value -eq '{') { $depth++; continue }
            if ($found.Value -eq '}') {
                $depth--
                while ($scopes.Count -and $scopes[$scopes.Count - 1].Depth -gt $depth) { $scopes.RemoveAt($scopes.Count - 1) }
                continue
            }
            $kind = $found.Groups[1].Value
            $name = $found.Groups[2].Value
            if ($kind -ne 'namespace') {
                $outer = @($scopes | ForEach-Object { $_ })
                $spaces = @($outer | Where-Object { $_.Kind -eq 'namespace' } | ForEach-Object { $_.Name })
                $classes = @($outer | Where-Object { $_.Kind -ne 'namespace' } | ForEach-Object { $_.Name })
                $whole = (@($classes) + @($name)) -join '+'
                $types[$name] = $text
                $types[$whole] = $text
                if ($spaces.Count) { $types["$($spaces -join '.').$whole"] = $text }
            }
            # (Its scope opens at the next brace, one deeper than now, and stands while the depth is at least that. A
            # namespace ended by ';' has none, and stands to the end.)
            [void] $scopes.Add([pscustomobject] @{ Kind = $kind; Name = $name; Depth = $(if ($found.Groups[3].Success) { -1 } else { $depth + 1 }) })
        }
        $bound = [System.Management.Automation.Language.StaticParameterBinder]::BindCommand($add, $true)
        if ($bound.BoundParameters.ContainsKey('Name')) {
            $named = "$($bound.BoundParameters['Name'].ConstantValue)"
            $space = if ($bound.BoundParameters.ContainsKey('Namespace')) { "$($bound.BoundParameters['Namespace'].ConstantValue)" } else { 'Microsoft.PowerShell.Commands.AddType.AutoGeneratedTypes' }
            $types[$named] = $text
            $types["$space.$named"] = $text
        }
    }
    return $types
}
# Where the functions named, or a function of the script's own that they call (Get-OwnClosure), read the wall clock:
# - a [DateTime] or [DateTimeOffset], as a type (UtcNow, Now, Today) or a cast ([datetime] '...', the outside review of
#   0.2.1);
# - a command that reads it, Get-Date (also as date, which PowerShell takes for it, or by its module's name) or
#   New-TimeSpan (whose end is now where none is given; a review of 0.2.1);
# - a time Windows keeps by it, by its name: of a process or a file (StartTime, ExitTime, CreationDate, CreationTime,
#   LastWriteTime, LastAccessTime, each Utc too, and the methods that read the last three of a file), of an event
#   (TimeCreated, TimeGenerated, TimeWritten) or of Windows itself (LocalDateTime, LastBootUpTime, InstallDate);
# - a C# type the script adds itself, used there, whose own C# text names DateTime, DateTimeOffset, TimeZoneInfo,
#   GetSystemTime or FILETIME. (What a C# type does is read by its text alone: the check does not follow C# calls. That
#   is safe so far as a type's text is all its code, as every type these scripts add is: made by Add-Type from the text
#   beside it, none loaded from a file.)
# -Except: functions not walked into, whose reads are their own by design (Stop-Tree's starts). -Allowed: statements, by
# their text, whose reads are by design (Invoke-Setup's record of when it began).
$wallTimeNames = '\A(StartTime|ExitTime|CreationDate|(Get)?(Creation|LastWrite|LastAccess)Time(Utc)?|TimeCreated|TimeGenerated|TimeWritten|LocalDateTime|LastBootUpTime|InstallDate)\z'
# (What a C# type's own text may name that reads the wall clock: .NET's times, and Windows' own calls that give the time
# of day, GetLocalTime and NtQuerySystemTime among them since the outside review of 0.2.1.)
$wallWords = '\b(DateTime|DateTimeOffset|TimeZoneInfo|GetSystemTime\w*|GetLocalTime|(Nt|Zw)QuerySystemTime|FILETIME)\b'
# Whether a type named so is one the script adds whose text reads the wall clock.
function Test-WallType([hashtable] $AddedTypes, [string] $Type) { return $Type -and $AddedTypes.ContainsKey($Type) -and $AddedTypes[$Type] -match $wallWords }
# The type a New-Object names, as PowerShell binds it (-TypeName, by name or first in its place); '' where none is
# named by a constant (the outside review of 0.2.1: New-Object W is a command, not a type expression).
function Get-NewObjectType($Command) {
    if ([string] $Command.GetCommandName() -notmatch '\A(Microsoft\.PowerShell\.Utility\\)?New-Object\z') { return '' }
    $bound = [System.Management.Automation.Language.StaticParameterBinder]::BindCommand($Command, $true)
    if (-not $bound.BoundParameters.ContainsKey('TypeName')) { return '' }
    return [string] $bound.BoundParameters['TypeName'].ConstantValue
}
function Find-WallClockReads([hashtable] $Defined, [string[]] $Names, [string[]] $Except = @(), [string[]] $Allowed = @(), [hashtable] $AddedTypes = @{}) {
    foreach ($name in @(Get-OwnClosure $Defined $Names $Except)) {
        $wall = New-Object System.Collections.ArrayList
        foreach ($definition in @($Defined[$name])) {
            foreach ($node in @($definition.Body.FindAll({ param($node)
                            ($node -is [System.Management.Automation.Language.TypeExpressionAst] -and $node.TypeName.FullName -match '\A(System\.)?DateTime(Offset)?\z') -or
                            ($node -is [System.Management.Automation.Language.ConvertExpressionAst] -and $node.Type.TypeName.FullName -match '\A(System\.)?DateTime(Offset)?\z') -or
                            ($node -is [System.Management.Automation.Language.CommandAst] -and
                             [string] $node.GetCommandName() -match '\A((Microsoft\.PowerShell\.Utility\\)?(Get-Date|New-TimeSpan)|date)\z') -or
                            ($node -is [System.Management.Automation.Language.StringConstantExpressionAst] -and [string] $node.Value -match $wallTimeNames) -or
                            ($node -is [System.Management.Automation.Language.TypeExpressionAst] -and (Test-WallType $AddedTypes $node.TypeName.FullName)) -or
                            ($node -is [System.Management.Automation.Language.ConvertExpressionAst] -and (Test-WallType $AddedTypes $node.Type.TypeName.FullName)) -or
                            ($node -is [System.Management.Automation.Language.CommandAst] -and (Test-WallType $AddedTypes (Get-NewObjectType $node))) }, $true))) {
                # (A read by design, in a statement allowed by its text.)
                $statement = $node
                # (The statement it stands in, as one of its block's own: an assignment, not the expression on its right.)
                while ($statement -and -not ($statement -is [System.Management.Automation.Language.StatementAst] -and
                        ($statement.Parent -is [System.Management.Automation.Language.NamedBlockAst] -or $statement.Parent -is [System.Management.Automation.Language.StatementBlockAst]))) { $statement = $statement.Parent }
                if ($statement -and $Allowed -ccontains $statement.Extent.Text) { continue }
                [void] $wall.Add($node)
            }
        }
        if ($wall.Count) {
            $what = if ($Names -contains $name) { $name } else { "$name (a function of the script's own that $($Names -join ', ') call)" }
            "$what reads the wall clock: $(@($wall | ForEach-Object { $(if ($_ -is [System.Management.Automation.Language.CommandAst] -or $_ -is [System.Management.Automation.Language.ConvertExpressionAst]) { $_.Extent.Text } else { $_.Parent.Extent.Text }) }) -join ' / ')"
        }
    }
}
# Whether a script's functions named (Get-Clock first) are timed by its monotonic clock: Get-Clock reads the Stopwatch
# the script starts once, as its $Clock, and nothing else; each of the others reads Get-Clock; and none of them, nor any
# function of the script's own they call, reads the wall clock (Find-WallClockReads, with -Except and -Allowed as there).
function Find-NotMonotonic($Tree, [string[]] $Names, [string[]] $Except = @(), [string[]] $Allowed = @()) {
    $all = Get-AllDefinitions $Tree
    foreach ($name in $Names) { if (-not $all.ContainsKey($name)) { "the script has no $name" } }
    Find-WallClockReads $all $Names $Except $Allowed (Get-AddedTypes $Tree)
    foreach ($name in @($Names | Where-Object { $_ -ne 'Get-Clock' -and $all.ContainsKey($_) })) {
        foreach ($definition in @($all[$name])) {
            $reads = @($definition.Body.FindAll({ param($node) $node -is [System.Management.Automation.Language.CommandAst] -and [string] $node.GetCommandName() -eq 'Get-Clock' }, $true))
            if (-not $reads.Count) { "$name does not read Get-Clock" }
        }
    }
    if ($all.ContainsKey('Get-Clock')) {
        $clocks = @($all['Get-Clock'])
        if ($clocks.Count -ne 1 -or $clocks[0].Body.Extent.Text -notmatch '\A\{\s*return \$script:Clock\.Elapsed\.TotalSeconds\s*\}\z') { 'Get-Clock does not read the script''s Stopwatch alone' }
    }
    $started = @($Tree.FindAll({ param($node) $node -is [System.Management.Automation.Language.AssignmentStatementAst] -and $node.Left.Extent.Text -match '\A\$(script:)?Clock\z' }, $true))
    if ($started.Count -ne 1 -or -not [object]::ReferenceEquals($started[0].Parent, $Tree.EndBlock) -or $started[0].Right.Extent.Text -ne '[Diagnostics.Stopwatch]::StartNew()') { 'the script does not start its $Clock, once, at its top, as a Stopwatch' }
}# Where a script's Invoke-Setup reads its wall-clock start, $began, for anything but its record: set once, as
# '$began = [DateTime]::UtcNow', and said as the record's Began; nothing else of it may read it (the setup suite's
# Invoke-Setup reads the wall clock by design there alone; the outside review of 0.2.1).
function Find-WallStartUses($Tree) {
    $all = Get-AllDefinitions $Tree
    foreach ($definition in @(if ($all.ContainsKey('Invoke-Setup')) { $all['Invoke-Setup'] })) {
        foreach ($use in @($definition.Body.FindAll({ param($node) $node -is [System.Management.Automation.Language.VariableExpressionAst] -and $node.VariablePath.UserPath -eq 'began' }, $true))) {
            $isSet = $use.Parent -is [System.Management.Automation.Language.AssignmentStatementAst] -and [object]::ReferenceEquals($use.Parent.Left, $use) -and
                $use.Parent.Extent.Text -ceq '$began = [DateTime]::UtcNow'
            $isRecord = $false
            $at = $use.Parent
            while ($at -and $at -isnot [System.Management.Automation.Language.HashtableAst]) { $at = $at.Parent }
            if ($at) {
                foreach ($pair in $at.KeyValuePairs) {
                    if ($pair.Item1 -is [System.Management.Automation.Language.StringConstantExpressionAst] -and $pair.Item1.Value -ceq 'Began' -and $pair.Item2.Extent.Text -ceq '$began' -and
                        $pair.Item2.Extent.StartOffset -eq $use.Extent.StartOffset) { $isRecord = $true }
                }
            }
            if (-not $isSet -and -not $isRecord) { "Invoke-Setup reads its wall-clock start, `$began, for more than its record: $($use.Parent.Extent.Text)" }
        }
    }
}
# (And that check itself: it sees the wall clock in each way, in the functions named and in their own helpers at any
# depth, defined anywhere, and lets the monotonic clock, a helper that reads none, a function they do not call, one
# excepted and a statement allowed be.)
Check 'the monotonic check sees the wall clock in the functions named and in every helper of theirs' {
    $sample = @'
function Get-Clock { return $script:Clock.Elapsed.TotalSeconds }
function A { $t0 = Get-Clock; Get-Helper; [Math]::Round((Get-Clock) - $t0, 1); [QkvmCalm]::Count() }
function Get-Helper { return 1 }
function B { Get-Deeper }
function Get-Deeper { Get-Deepest }
function Get-Deepest { return [DateTime]::UtcNow }
function C { $p = Get-Process -Id 1; ($p.ExitTime - $p.StartTime).TotalSeconds }
function D { (Get-Item -LiteralPath 'x').LastWriteTimeUtc; [IO.File]::GetLastWriteTime('x') }
function E { $listed = Get-CimInstance Win32_Process; $listed.CreationDate }
function F { Get-Wall }
function Get-Wall { (date).ToUniversalTime(); Microsoft.PowerShell.Utility\Get-Date; New-TimeSpan -Start 'x'; [DateTimeOffset]::Now }
function G { ([datetime] '2026-11-25 10:00:14' - [datetimeoffset] '2026-11-25 10:00:00').TotalSeconds }
function H { $e = Get-WinEvent -MaxEvents 1; $e.TimeCreated; $o = Get-CimInstance Win32_OperatingSystem; $o.LocalDateTime; $o.LastBootUpTime }
function I { Get-Inner }
if ($true) { function Get-Inner { return (Get-Date) } }
function J { [QkvmWall]::Now() }
function K { $began = [DateTime]::UtcNow; Stop-Mine; $began }
function Stop-Mine { (Get-Process -Id 1).StartTime }
function Not-Called { Get-Date }
function L { [Qkvm.Inside.Wall]::Now(); [Qkvm.Inside.Outer+Deep]::Now() }
function M { $made = New-Object QkvmMade; $made.Now(); $also = New-Object -TypeName Qkvm.Inside.Wall }
function N { [QkvmLocal]::Read() }
function O { [QkvmNt]::Read() }
function P { $calm = New-Object QkvmCalm; [Qkvm.Calm.Still]::Count(); [QkvmCalm] 1 }
function Q { ([QkvmMade] $null).Now() }
Add-Type -TypeDefinition 'public static class QkvmWall { public static double Now() { return (System.DateTime.UtcNow - System.DateTime.MinValue).TotalSeconds; } }'
Add-Type -TypeDefinition 'public static class QkvmCalm { public static long Count() { return System.Diagnostics.Stopwatch.GetTimestamp(); } }'
Add-Type -TypeDefinition 'namespace Qkvm.Inside { public static class Wall { public static double Now() { return System.DateTime.UtcNow.Ticks; } } public static class Outer { public static class Deep { public static double Now() { return System.DateTime.Now.Ticks; } } } }'
Add-Type -TypeDefinition 'namespace Qkvm.Calm { public static class Still { public static long Count() { return System.Diagnostics.Stopwatch.GetTimestamp(); } } }'
Add-Type -TypeDefinition 'public class QkvmMade { public double Now() { return System.DateTime.UtcNow.Ticks; } }'
Add-Type -TypeDefinition 'using System.Runtime.InteropServices; public static class QkvmLocal { [DllImport("kernel32.dll")] static extern void GetLocalTime(byte[] at); public static byte[] Read() { byte[] at = new byte[16]; GetLocalTime(at); return at; } }'
Add-Type -TypeDefinition 'using System.Runtime.InteropServices; public static class QkvmNt { [DllImport("ntdll.dll")] static extern int NtQuerySystemTime(out long at); public static long Read() { long at; NtQuerySystemTime(out at); return at; } }'
'@
    $sampleTree = [System.Management.Automation.Language.Parser]::ParseInput($sample, [ref] $null, [ref] $null)
    $sampleDefined = Get-AllDefinitions $sampleTree
    $sampleTypes = Get-AddedTypes $sampleTree
    $clean = @(Find-WallClockReads $sampleDefined @('Get-Clock', 'A', 'P') -AddedTypes $sampleTypes)
    if ($clean.Count) { "it found the wall clock where none is read: $($clean -join ' / ')" }
    $expected = [ordered]@{ B = 'Get-Deepest'; C = 'C'; D = 'D'; E = 'E'; F = 'Get-Wall'; G = 'G'; H = 'H'; I = 'Get-Inner'; J = 'J'; L = 'L'; M = 'M'; N = 'N'; O = 'O'; Q = 'Q' }
    foreach ($root in $expected.Keys) {
        $found = @(Find-WallClockReads $sampleDefined @('Get-Clock', 'A', $root) -AddedTypes $sampleTypes)
        $named = @($found | ForEach-Object { ($_ -split ' ')[0] })
        if (($named -join ',') -cne $expected[$root]) { "with $root it found $($found -join ' / '), not $($expected[$root]) alone" }
    }
    # (Each read named as the script has it.)
    $pieces = @(@(Find-WallClockReads $sampleDefined @('C', 'D', 'F', 'G', 'H', 'J', 'L', 'M', 'N', 'O', 'Q') -AddedTypes $sampleTypes) | ForEach-Object { ($_ -split 'reads the wall clock: ', 2)[1] -split ' / ' })
    foreach ($read in '$p.ExitTime', '$p.StartTime', "(Get-Item -LiteralPath 'x').LastWriteTimeUtc", "[IO.File]::GetLastWriteTime('x')", 'date',
        'Microsoft.PowerShell.Utility\Get-Date', "New-TimeSpan -Start 'x'", '[DateTimeOffset]::Now', "[datetime] '2026-11-25 10:00:14'",
        "[datetimeoffset] '2026-11-25 10:00:00'", '$e.TimeCreated', '$o.LocalDateTime', '$o.LastBootUpTime', '[QkvmWall]::Now()',
        '[Qkvm.Inside.Wall]::Now()', '[Qkvm.Inside.Outer+Deep]::Now()', 'New-Object QkvmMade', 'New-Object -TypeName Qkvm.Inside.Wall', '[QkvmLocal]::Read()', '[QkvmNt]::Read()', '[QkvmMade] $null') {
        if ($pieces -cnotcontains $read) { "it did not name ${read}: $($pieces -join ' / ')" }
    }
    # (A function excepted is not walked into, and a statement allowed by its text is let be; nothing else.)
    $kept = @(Find-WallClockReads $sampleDefined @('K') -Except @('Stop-Mine') -Allowed @('$began = [DateTime]::UtcNow') -AddedTypes $sampleTypes)
    if ($kept.Count) { "with Stop-Mine excepted and K's record allowed it found $($kept -join ' / ')" }
    $notKept = @(Find-WallClockReads $sampleDefined @('K') -Allowed @('$began = [DateTime]::UtcNow') -AddedTypes $sampleTypes)
    if (($notKept -join ' ') -notlike 'Stop-Mine (a function*(Get-Process -Id 1).StartTime') { "with Stop-Mine walked it found $($notKept -join ' / ')" }
}
$unlisted = @(Find-UnlistedCalls $functions (@($commandsListed) + @($closure)))
$reaching = @(Find-HarnessReaches $functions)
Check 'the script defines every function driven here' { @($driven | Where-Object { -not $defined.ContainsKey($_) } | ForEach-Object { "$_ is not in the script" }) }
Check 'the functions driven here call only what is listed' { $unlisted }
Check 'the functions driven here leave the harness''s own alone' { $reaching }
# (And that guard itself: it sees each way at the harness's own, and lets a function's own and its parameters be.)
Check 'the guard sees every way at the harness''s own' {
    $sample = @'
function A { $script:scratch = 'elsewhere' }
function B { $global:scratch = 'elsewhere' }
function C { $env:TEMP = 'elsewhere' }
function D { $script:count++ }
function E { function Remove-Item { } }
function F { $failed[0] = 'x' }
function G { $results.Count = 0 }
function H { [string] $script:scratch = 'elsewhere' }
function I { param([System.Collections.ArrayList] $List) $mine = @(1); $mine[0] = 2; $List[0] = 3; $n = 1; $n++; $t = @{}; $t.k = 1 }
'@
    $sampleTree = [System.Management.Automation.Language.Parser]::ParseInput($sample, [ref] $null, [ref] $null)
    $sampleFunctions = @($sampleTree.EndBlock.Statements | Where-Object { $_ -is [System.Management.Automation.Language.FunctionDefinitionAst] })
    $found = @(Find-HarnessReaches $sampleFunctions)
    $names = @($found | ForEach-Object { ($_ -split ',')[0] } | Select-Object -Unique)
    if (($names -join '') -cne 'ABCDEFGH') { "the guard found $($names -join ''), not ABCDEFGH: $($found -join ' / ')" }
}
# (And the guard itself: it sees each way past a list of names, and lets each listed one be.)
Check 'the guard sees every call that is not listed' {
    $sample = @'
function A { & cmdkey /list }
function B { & 'C:\Windows\System32\cmdkey.exe' /list }
function C { Microsoft.PowerShell.Management\Stop-Process -Id 1 -Force }
function D { $p = Get-Process -Id 1; $p.Kill() }
function E { [Diagnostics.Process]::GetProcessById(1) }
function F { & $anything }
function G { . $PSScriptRoot\other.ps1 }
function H { $p = Get-Process -Id 1; [void] $p.CloseMainWindow(); [void] $p.WaitForExit(1); Get-ChildItem | Where-Object { $_ } }
function I { $p = Get-Process -Id 1; $p.$which() }
function J { $list = New-Object System.Collections.ArrayList; [void] $list.Add(1); [Math]::Max(1, 2); & { Start-Sleep -Milliseconds 1 } }
function K { taskkill /PID 1 }
function L { $held = New-Object Threading.Mutex($true, 'Local\QKVM Desktop') }
function M { 'x' | Set-Content -LiteralPath "$env:LOCALAPPDATA\QKVM Desktop\settings.json" }
function N { New-Item -ItemType Directory -Path 'Z:\elsewhere\x' }
function O { Copy-Item -LiteralPath a -Destination (Join-Path $Out '..\..\x') }
function P { Copy-Item -LiteralPath a }
function Q { $shell = New-Object -ComObject WScript.Shell }
function R { param([string] $Folder) $at = Join-Path $Out $Folder; New-Item -ItemType Directory -Path $at | Out-Null; Copy-Item -LiteralPath $Folder -Destination $at; 'a' | Set-Content -LiteralPath (Join-Path $App 'b.txt') -Encoding UTF8; $list = New-Object System.Collections.ArrayList; $names = New-Object System.Collections.Generic.List[string] }
function S { $where = Join-Path $HOME 'x'; New-Item -ItemType Directory -Path $where }
function T { $at = Join-Path $Out 'x'; $at = 'elsewhere'; New-Item -ItemType Directory -Path $at }
function U { param([string] $Out) New-Item -ItemType Directory -Path $Out }
function V { New-Item -ItemType SymbolicLink -Path (Join-Path $Out 'x') -Target $Elsewhere }
function W { New-Item -ItemType Directory -Path (Join-Path $Out $env:USERNAME) }
'@
    $sampleTree = [System.Management.Automation.Language.Parser]::ParseInput($sample, [ref] $null, [ref] $null)
    $sampleFunctions = @($sampleTree.EndBlock.Statements | Where-Object { $_ -is [System.Management.Automation.Language.FunctionDefinitionAst] })
    $found = @(Find-UnlistedCalls $sampleFunctions $commandsListed)
    $names = @($found | ForEach-Object { ($_ -split ',')[0] } | Select-Object -Unique)
    if (($names -join '') -cne 'ABCDEFGHIKLMNOPQSTUVW') { "the guard found $($names -join ''), not ABCDEFGHIKLMNOPQSTUVW: $($found -join ' / ')" }
}
if ($unlisted.Count -or $reaching.Count -or @($driven | Where-Object { -not $defined.ContainsKey($_) }).Count) {
    Write-Output ''
    Write-Output "Nothing was driven: the functions call what is not listed. $($failed.Count) of $($failed.Count + $passedCount) checks FAILED"
    exit 1
}

# --- the helpers, with stand-ins for what they ask of Windows
$scratch = Join-Path ([IO.Path]::GetTempPath()) ("qkvm-test-vm-scripts-{0}-{1}" -f $PID, [Guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Path $scratch | Out-Null
# The one folder this removes at its end, fixed now that it is made in Temp, as constants nothing in this run can set
# again: where it is, and a mark of its own written in it (outside review of 0.1.2, T4).
New-Variable -Name madeScratch -Value ([IO.Path]::GetFullPath($scratch)) -Option Constant -Scope Script
New-Variable -Name madeMark -Value ([Guid]::NewGuid().ToString('N')) -Option Constant -Scope Script
[IO.File]::WriteAllText((Join-Path $madeScratch 'qkvm-test-vm-scripts.mark'), $madeMark)
# Whether `Folder` is that one still: the folder made (and so in Temp, of this test's name), with its own mark in it,
# which another folder put in its place has not.
function Test-MadeScratch([string] $Folder) {
    $full = [IO.Path]::GetFullPath($Folder)
    $mark = Join-Path $full 'qkvm-test-vm-scripts.mark'
    return $full -ceq $madeScratch -and (Test-Path -LiteralPath $mark -PathType Leaf) -and
        ([IO.File]::ReadAllText($mark) -ceq $madeMark)
}
# At run time too, every place a command writes to is the scratch folder's, or it is refused before anything is written
# (review 012 final, LOW 2): these stand in for New-Item, Set-Content and Copy-Item from here on, for the driven
# functions and for this test alike, resolve each place in full ("..", a relative place and all), and only then hand on
# to PowerShell's own. Every refusal is kept, so that one a function swallows is seen at the end.
$script:scratchRoot = [IO.Path]::GetFullPath($scratch).TrimEnd('\') + '\'
$script:outside = New-Object System.Collections.ArrayList
function Assert-InScratch([object[]] $Places, [string] $By) {
    $given = @($Places | Where-Object { $_ })
    if (-not $given.Count) { [void] $script:outside.Add("$By with no place"); throw "$By with no place it writes to: refused" }
    foreach ($place in $given) {
        $full = [IO.Path]::GetFullPath([string] $place)
        if (-not $full.StartsWith($script:scratchRoot, [StringComparison]::OrdinalIgnoreCase)) {
            [void] $script:outside.Add("$By $full")
            throw "$By would write to $full, which is outside the scratch folder: refused"
        }
    }
}
function New-Item([string] $ItemType, [string[]] $Path) {
    Assert-InScratch @($Path) 'New-Item'
    Microsoft.PowerShell.Management\New-Item @PSBoundParameters
}
function Copy-Item([string[]] $LiteralPath, [string[]] $Path, [string] $Destination) {
    Assert-InScratch @($Destination) 'Copy-Item'
    Microsoft.PowerShell.Management\Copy-Item @PSBoundParameters
}
function Set-Content {
    param([Parameter(ValueFromPipeline = $true)] [object[]] $Value, [string[]] $LiteralPath, [string[]] $Path, [string] $Encoding)
    begin { Assert-InScratch (@($LiteralPath) + @($Path)) 'Set-Content'; $all = New-Object System.Collections.ArrayList }
    process { foreach ($one in @($Value)) { [void] $all.Add($one) } }
    end {
        $given = @{ Value = @($all) }
        foreach ($key in 'LiteralPath', 'Path', 'Encoding') { if ($PSBoundParameters.ContainsKey($key)) { $given[$key] = $PSBoundParameters[$key] } }
        Microsoft.PowerShell.Management\Set-Content @given
    }
}
try {
    Add-Type -TypeDefinition @'
public static class QkvmVmWindows {
    public static string[] Next = new string[0];
    public static uint[] Asked = new uint[0];
    public static string[] Titles(uint[] processes) { Asked = processes; return Next; }
}
'@
    # What the functions read of the script's own: where the program is, its mutex (one that is nowhere), the folders,
    # its monotonic clock.
    $Clock = [Diagnostics.Stopwatch]::StartNew()
    $Program = Join-Path $scratch 'Programs\qKVM Desktop\qkvm-desktop.exe'
    $ProgramMutex = "Local\qkvm-test-vm-scripts-$([Guid]::NewGuid().ToString('N'))"
    $App = Join-Path $scratch 'app'
    $Out = Join-Path $scratch 'out'
    New-Item -ItemType Directory -Path $App, $Out | Out-Null
    Set-Content -LiteralPath (Join-Path $App 'a.dll') -Value 'not a library' -Encoding ASCII
    $results = New-Object System.Collections.ArrayList

    # The driven functions alone, as the guard above saw them: the script's guard, its steps, its own Add-Type and every
    # other function of it never run.
    . ([scriptblock]::Create((@($functions | ForEach-Object { $_.Extent.Text }) -join "`n`n")))

    # Stand-ins, found before the commands of the same names (a function comes before a cmdlet or a program).
    $script:processes = @()
    $script:credentialLines = @()
    # (What was ended, by id, and whether by force; and every window closed, by any way: a close is what a person does.)
    $script:stopped = New-Object System.Collections.ArrayList
    $script:closed = New-Object System.Collections.ArrayList
    # (Whether a program that was ended is gone within the wait: as Windows does it, unless a case says otherwise.)
    $script:endsWhenEnded = $true
    function Get-CimInstance { $script:processes }
    function cmdkey.exe { $script:credentialLines }
    function Get-Process([int] $Id) {
        $one = New-Object psobject
        $one | Add-Member -MemberType NoteProperty -Name Id -Value $Id
        $one | Add-Member -MemberType ScriptMethod -Name CloseMainWindow -Value { [void] $script:closed.Add("CloseMainWindow ($($this.Id))"); $true }
        $one | Add-Member -MemberType ScriptMethod -Name Close -Value { [void] $script:closed.Add("Close ($($this.Id))") }
        $one | Add-Member -MemberType ScriptMethod -Name WaitForExit -Value { param([int] $Ms)
            $script:endsWhenEnded -and @($script:stopped | Where-Object { $_.Id -eq $this.Id }).Count -gt 0 }
        return $one
    }
    function Stop-Process([int] $Id, [switch] $Force) { [void] $script:stopped.Add([pscustomobject] @{ Id = $Id; Force = [bool] $Force }) }
    function taskkill.exe { [void] $script:closed.Add("taskkill $($args -join ' ')") }
    function taskkill { [void] $script:closed.Add("taskkill $($args -join ' ')") }
    # (Odd ids: Windows gives every process a multiple of four, so none of these is any real one's.)
    function Set-Programs([int] $Count) {
        $made = @(for ($at = 1; $at -le $Count; $at++) { [pscustomobject] @{ ExecutablePath = $Program; ProcessId = 4001 + 2 * $at } })
        # (And one of another program of the same name, which is never the program's.)
        $script:processes = @($made) + @([pscustomobject] @{ ExecutablePath = 'C:\elsewhere\qkvm-desktop.exe'; ProcessId = 9 })
    }
    # Only with every stand-in the one found: a real Stop-Process would end whatever runs under a made-up id, a real
    # taskkill would ask it to close, and a real cmdkey would list this PC's own Credential Manager.
    $standIns = @(@($standInNames) + @('New-Item', 'Set-Content', 'Copy-Item') | Where-Object { (Get-Command $_).CommandType -ne 'Function' })
    Check 'the stand-ins are the commands found' { @($standIns | ForEach-Object { "$_ is not the stand-in here" }) }
    if ($standIns.Count) { throw "The stand-ins are not the commands found: $($standIns -join ', '). Nothing was driven." }

    foreach ($count in 0, 1, 2) {
        Check "Get-ProgramIds with $count of the program running" {
            Set-Programs $count
            $ids = @(Get-ProgramIds)
            if ($ids.Count -ne $count) { "$($ids.Count) ids, not $count" }
        }
        Check "Get-Titles with $count of the program running" {
            Set-Programs $count
            [QkvmVmWindows]::Next = [string[]] @(for ($at = 1; $at -le $count; $at++) { "window $at - qKVM" })
            $titles = @(Get-Titles)
            if ($titles.Count -ne $count) { "$($titles.Count) titles, not $count" }
        }
        # The program is ended as a person never ends it, by force, and none of its windows is closed first: the program
        # forgets a window a person closed, and the second VM run lost the profile's second window so (2026-11-14).
        Check "Stop-Program ends each of $count by force, and closes no window" {
            Set-Programs $count
            $script:stopped.Clear()
            $script:closed.Clear()
            $how = @(Stop-Program)
            if ($script:closed.Count) { "it closed: $($script:closed -join ', ')" }
            $forced = @($script:stopped | Where-Object { $_.Force })
            if ($script:stopped.Count -ne $count -or $forced.Count -ne $count) { "$($script:stopped.Count) ended, $($forced.Count) by force, not $count" }
            if ($how.Count -ne $count -or @($how | Where-Object { $_ -notlike 'ended by force, no window closed first (*)' }).Count) { "it said: $($how -join ' / ')" }
        }
        Check "Get-ProgramCredentials with $count of the program's" {
            $script:credentialLines = @('', 'Currently stored credentials:', '    Target: LegacyGeneric:target=somebody else') +
                @(for ($at = 1; $at -le $count; $at++) { "    Target: LegacyGeneric:target=QKVM Desktop: kvm:$at"; "    Target: LegacyGeneric:target=QKVM Desktop: kvm:$at" })
            $names = @(Get-ProgramCredentials)
            if ($names.Count -ne $count) { "$($names.Count) names, not ${count}: $($names -join ', ')" }
        }
        Check "Invoke-Tool with a tool that says $count lines" {
            $tool = Join-Path $scratch "tool-$count.cmd"
            $lines = @('@echo off') + @(for ($at = 1; $at -le $count; $at++) { "echo line $at" }) + @('exit /b 3')
            Set-Content -LiteralPath $tool -Value $lines -Encoding ASCII
            $ran = Invoke-Tool $tool "tool-$count" @('--disposable')
            $said = @($ran.Said)
            if ($ran.Exit -ne 3) { "it ended with $($ran.Exit), not 3" }
            if ($said.Count -ne $count) { "$($said.Count) lines said, not $count" }
            if (-not (Test-Path -LiteralPath (Join-Path $Out "tool-$count\a.dll"))) { "the program's libraries were not put beside it" }
        }
        Check "Write-Step with $count failures" {
            $failures = New-Object System.Collections.ArrayList
            for ($at = 1; $at -le $count; $at++) { [void] $failures.Add("failure $at") }
            $line = @(Write-Step "9$count" 'step' ([DateTime]::UtcNow) $failures @{ seen = 1 })
            $written = Get-Content -LiteralPath (Join-Path $Out "9$count-step.json") -Raw | ConvertFrom-Json
            if ([bool] $written.passed -ne ($count -eq 0) -or @($written.failures).Count -ne $count) { "it wrote passed=$($written.passed) with $(@($written.failures).Count) failures" }
            if ($line.Count -ne 1) { "it said $($line.Count) lines" }
        }
    }
    Check 'Invoke-Tool with a tool that writes to its error stream' {
        $tool = Join-Path $scratch 'tool-error.cmd'
        Set-Content -LiteralPath $tool -Value @('@echo off', 'echo on the output', 'echo on the error stream 1>&2', 'exit /b 4') -Encoding ASCII
        $ran = Invoke-Tool $tool 'tool-error' @('--disposable')
        $said = @($ran.Said)
        if ($ran.Exit -ne 4) { "it ended with $($ran.Exit), not 4" }
        if (($said -join ' / ') -notlike '*on the output*' -or ($said -join ' / ') -notlike '*on the error stream*') { "it said: $($said -join ' / ')" }
    }
    Check 'Stop-Program says so where the program is not gone after it was ended' {
        Set-Programs 1
        $script:stopped.Clear()
        $script:closed.Clear()
        $script:endsWhenEnded = $false
        try { $how = @(Stop-Program) } finally { $script:endsWhenEnded = $true }
        if ($script:closed.Count) { "it closed: $($script:closed -join ', ')" }
        if ($how.Count -ne 1 -or $how[0] -notlike 'ended by force, and still running * s later (*)') { "it said: $($how -join ' / ')" }
    }
    # (And by its text: no way of closing a window is anywhere in the script but its comments.)
    Check 'nothing in the script closes a window of the program' {
        $closing = 'CloseMainWindow', 'taskkill', 'WM_CLOSE', 'PostMessage', 'SendMessage', '.Close('
        $text = (@($tokens | Where-Object { $_.Kind -ne 'Comment' } | ForEach-Object { $_.Text }) -join ' ')
        @($closing | Where-Object { $text.IndexOf($_, [StringComparison]::OrdinalIgnoreCase) -ge 0 } | ForEach-Object { "the script holds $_" })
    }
    Check 'Wait-Until, on what comes and on what never does' {
        if (-not (Wait-Until { $true } 1)) { 'it did not see what is so' }
        if (Wait-Until { $false } 1) { 'it saw what is not so' }
    }
    # A wait and a setup's run are timed by the script's monotonic clock, never by the wall clock, which Windows' time
    # service steps: the Windows 10 test VMs start 8 h fast and are stepped back minutes in, which a wait by the wall clock
    # waits out and a setup's seconds read as -28786 (a fresh review of the setup suite's clock, L3). Read from the
    # syntax tree: Get-Clock reads the Stopwatch the script starts once, and Wait-Until and Invoke-Setup read Get-Clock
    # and nothing of the wall clock (Find-WallClockReads, below): neither they nor any function of the script's own that
    # they call, and those in turn (a fresh review of the setup suite's fix round, L1: a helper of Invoke-Setup's that read
    # Get-Date, and a process's own ExitTime - StartTime, passed).
    # (Find-NotMonotonic, above the helpers: the same for the setup suite, below.)
    Check 'Wait-Until and Invoke-Setup are timed by the monotonic clock' { Find-NotMonotonic $tree @('Get-Clock', 'Wait-Until', 'Invoke-Setup') }

    # --- the titles of a profile's own views (steps 04 and 06)
    foreach ($version in '0.1.0', '0.1.1', '0.1.2', '0.2.0', '0.2.1', '0.3.0', '0.4.0', '0.5.0', '0.6.0', '0.6.1') {
        Check "the titles of $version's views are the program's" {
            $titles = @(Get-ProfileTitles (Join-Path $Fixtures "$version\profile\settings.json"))
            $expected = @('Rack A - This PC - qKVM', '127.0.0.1:47391 - qKVM')
            if (($titles -join ' | ') -cne ($expected -join ' | ')) { "Get-ProfileTitles says $($titles -join ' | '), not $($expected -join ' | ')" }
        }
    }
    function Write-Profile([string] $Name, [string] $Json) {
        $file = Join-Path $scratch "$Name.json"
        Set-Content -LiteralPath $file -Value $Json -Encoding UTF8
        return $file
    }
    Check 'the titles of profiles made up here' {
        $cases = @(
            @('no windows, This PC', '{"own_wall": true, "server": "http://127.0.0.1:47391/"}', 'This PC - qKVM'),
            @('no windows, a server alone', '{"own_wall": false, "server": "https://198.51.100.40:8443/"}', '198.51.100.40:8443 - qKVM'),
            @('a window that remembers no source', '{"own_wall": false, "server": "http://127.0.0.1:47391/", "windows": [{"group": "Rack A", "source": ""}]}', '127.0.0.1:47391 - qKVM'),
            @('a group no KVM has', '{"kvms": [{"group": "Desk"}], "windows": [{"group": "Gone", "source": "pc"}]}', 'This PC - qKVM'),
            @('a group a KVM has', '{"kvms": [{"group": "Desk"}, {"name": "no group"}], "windows": [{"group": "Desk", "source": "pc"}]}', 'Desk - This PC - qKVM'),
            @('one window', '{"windows": [{"group": "", "source": "http://127.0.0.1:47391/"}]}', '127.0.0.1:47391 - qKVM'))
        foreach ($case in $cases) {
            $titles = @(Get-ProfileTitles (Write-Profile 'made-up' $case[1]))
            if (($titles -join ' | ') -cne $case[2]) { "$($case[0]): $($titles -join ' | '), not $($case[2])" }
        }
        $many = '{"windows": [' + ((1..10 | ForEach-Object { '{"group": "", "source": "pc"}' }) -join ', ') + ']}'
        if (@(Get-ProfileTitles (Write-Profile 'many' $many)).Count -ne 8) { 'more than eight windows were foretold' }
        $odd = @(Get-ProfileTitles (Write-Profile 'odd' '{"windows": [{"group": "", "source": "connect"}]}'))
        if ($odd.Count -ne 1 -or $odd[0] -like '* - qKVM') { "a window on ""connect"" was foretold: $($odd -join ' | ')" }
    }
    # Step 04 as the first VM run saw the program (2026-11-14: the window on the stand-in server in front, This PC's
    # behind it), and as it must not pass.
    # (The steps themselves are not run here: what they ask is read from the syntax tree. Steps 04 and 06 each ask for
    # the fixture's views, and step 00 has them from the fixture's own settings.)
    Check 'steps 04 and 06 end the program, and fail where it still runs' {
        $ends = @($tree.FindAll({ param($node) $node -is [System.Management.Automation.Language.CommandAst] -and
                    [string] $node.GetCommandName() -eq 'Stop-Program' -and $null -eq (Get-FunctionOf $node) }, $true))
        $told = @($tree.FindAll({ param($node) $node -is [System.Management.Automation.Language.IfStatementAst] -and $null -eq (Get-FunctionOf $node) -and
                    $node.Clauses[0].Item1.Extent.Text -eq 'Test-ProgramRunning' -and $node.Clauses[0].Item2.Extent.Text -like '*$failures.Add(*still runs after it was ended*' }, $true))
        if ($ends.Count -ne 2 -or $told.Count -ne 2) { "the steps end it $($ends.Count) times and fail for it still running $($told.Count) times, not 2 and 2" }
    }
    Check 'steps 04 and 06 expect the fixture''s own views' {
        $asked = @($tree.FindAll({ param($node) $node -is [System.Management.Automation.Language.CommandAst] -and
                    @('Test-ProfileViews', 'Test-AtTheWall') -contains [string] $node.GetCommandName() -and $null -eq (Get-FunctionOf $node) }, $true))
        $right = @($asked | Where-Object { [string] $_.GetCommandName() -eq 'Test-ProfileViews' -and $_.CommandElements.Count -ge 3 -and
                    $_.CommandElements[2].Extent.Text -eq '$viewTitles' })
        if ($asked.Count -ne 2 -or $right.Count -ne 2) { "the steps ask $(@($asked | ForEach-Object { $_.Extent.Text }) -join ' / ')" }
        $made = @($tree.FindAll({ param($node) $node -is [System.Management.Automation.Language.AssignmentStatementAst] -and
                    $node.Left.Extent.Text -eq '$viewTitles' }, $true))
        if ($made.Count -ne 1 -or $made[0].Right.Extent.Text -notmatch "Get-ProfileTitles \(Join-Path \`$Fixture 'profile\\settings\.json'\)") { "the views are not the fixture's: $(@($made | ForEach-Object { $_.Extent.Text }) -join ' / ')" }
    }
    function Get-Views { return @(Get-ProfileTitles (Join-Path $Fixtures '0.1.1\profile\settings.json')) }
    Set-Programs 1
    Check 'step 04 passes the program at its views' {
        $views = @(Get-Views)
        [QkvmVmWindows]::Next = [string[]] @('127.0.0.1:47391 - qKVM', 'Rack A - This PC - qKVM')
        $failures = New-Object System.Collections.ArrayList
        $titles = @(Test-ProfileViews $failures $views 1)
        if ($failures.Count) { "it failed: $($failures -join '; ')" }
        if ($titles.Count -ne 2) { "it gave $($titles.Count) titles" }
    }
    Check 'step 04 fails where a view is missing' {
        $views = @(Get-Views)
        [QkvmVmWindows]::Next = [string[]] @('127.0.0.1:47391 - qKVM')
        $failures = New-Object System.Collections.ArrayList
        [void] @(Test-ProfileViews $failures $views 1)
        if ($failures.Count -ne 1 -or $failures[0] -notlike '*"Rack A - This PC - qKVM"*') { "it said: $($failures -join '; ')" }
    }
    Check 'step 04 fails where a box asks for the app password or a reset' {
        $views = @(Get-Views)
        [QkvmVmWindows]::Next = [string[]] @('qKVM')
        $failures = New-Object System.Collections.ArrayList
        [void] @(Test-ProfileViews $failures $views 1)
        if (@($failures | Where-Object { $_ -like '*titled "qKVM" alone*' }).Count -ne 1) { "it said: $($failures -join '; ')" }
    }
    Check 'step 04 fails where the program has no window, and where it is not running' {
        $views = @(Get-Views)
        foreach ($count in 0, 1) {
            Set-Programs $count
            [QkvmVmWindows]::Next = [string[]] @()
            $failures = New-Object System.Collections.ArrayList
            $titles = @(Test-ProfileViews $failures $views 1)
            if ($failures.Count -ne 1 -or $titles.Count) { "with $count running it said: $($failures -join '; ')" }
        }
    }
    # A virtual machine is one whose firmware says so (outside review of 0.1.2, T5: the marker alone proves none): QEMU,
    # VMware, Hyper-V, VirtualBox, and no PC, of the same maker as a hypervisor or not.
    Check 'only firmware that names a hypervisor makes a virtual machine' {
        $cases = @(
            @('QEMU', 'Standard PC (Q35 + ICH9, 2009)', 'QEMU'),
            @('VMware, Inc.', 'VMware Virtual Platform', 'VMware'),
            @('Microsoft Corporation', 'Virtual Machine', 'Hyper-V'),
            @('innotek GmbH', 'VirtualBox', 'VirtualBox'),
            @('Microsoft Corporation', 'A laptop', ''),
            @('A maker of PCs', 'A desk PC', ''),
            @('', '', ''))
        foreach ($case in $cases) {
            $named = [string] (Get-Hypervisor $case[0] $case[1])
            if ($named -cne $case[2]) { "$($case[0]) / $($case[1]): '$named', not '$($case[2])'" }
        }
    }
    # (And the script asks it of Windows' own key, and refuses before it does anything else: read from its syntax tree.)
    Check 'the script refuses a machine whose firmware names no hypervisor, before it does anything' {
        $statements = @($tree.EndBlock.Statements)
        $readAt = -1; $refusedAt = -1; $doneAt = $statements.Count
        for ($at = 0; $at -lt $statements.Count; $at++) {
            $one = $statements[$at]
            if ($readAt -lt 0 -and $one -is [System.Management.Automation.Language.AssignmentStatementAst] -and
                $one.Left.Extent.Text -eq '$hypervisor' -and $one.Right.Extent.Text -like 'Get-Hypervisor *') { $readAt = $at }
            if ($refusedAt -lt 0 -and $one -is [System.Management.Automation.Language.IfStatementAst] -and
                $one.Clauses[0].Item1.Extent.Text -eq '-not $hypervisor' -and $one.Clauses[0].Item2.Extent.Text -like '*throw *') { $refusedAt = $at }
            $does = @($one.FindAll({ param($node) $node -is [System.Management.Automation.Language.CommandAst] -and
                        @('Invoke-Setup', 'Invoke-Tool', 'Start-Process', 'New-Item', 'Write-Step') -contains [string] $node.GetCommandName() }, $true))
            if ($does.Count -and $one -isnot [System.Management.Automation.Language.FunctionDefinitionAst] -and $at -lt $doneAt) { $doneAt = $at }
        }
        if ($readAt -lt 0 -or $refusedAt -lt $readAt -or $refusedAt -ge $doneAt) { "the firmware is read at $readAt, the refusal at $refusedAt, the first thing done at $doneAt" }
        if ($tree.Extent.Text.IndexOf("Get-ItemProperty -LiteralPath 'HKLM:\HARDWARE\DESCRIPTION\System\BIOS'", [StringComparison]::Ordinal) -lt 0) { 'the firmware is not read from Windows'' own key' }
    }
    # The folder removed at the end is the one made and no other: fixed when it was made, and asked again before.
    Check 'the end removes only the folder made, as it was made' {
        if (-not (Test-MadeScratch $madeScratch)) { 'the folder made is not taken for itself' }
        if (-not ((Get-Variable -Name madeScratch -Scope Script).Options -band [System.Management.Automation.ScopedItemOptions]::Constant)) { 'where it is can be set again' }
        # (Its mark gone, as from a folder put in its place: not.)
        $mark = Join-Path $madeScratch 'qkvm-test-vm-scripts.mark'
        Microsoft.PowerShell.Management\Rename-Item -LiteralPath $mark -NewName 'qkvm-test-vm-scripts.mark.away'
        try {
            if (Test-MadeScratch $madeScratch) { 'the folder made, its mark gone, was taken for itself' }
        } finally {
            Microsoft.PowerShell.Management\Rename-Item -LiteralPath "$mark.away" -NewName 'qkvm-test-vm-scripts.mark'
        }
        $beside = Join-Path ([IO.Path]::GetTempPath()) "qkvm-test-vm-scripts-beside-$([Guid]::NewGuid().ToString('N'))"
        Microsoft.PowerShell.Management\New-Item -ItemType Directory -Path $beside | Out-Null
        try {
            if (Test-MadeScratch $beside) { 'a folder beside it, with no mark, was taken for it' }
            [IO.File]::WriteAllText((Join-Path $beside 'qkvm-test-vm-scripts.mark'), 'another mark')
            if (Test-MadeScratch $beside) { 'a folder with another mark was taken for it' }
            [IO.File]::WriteAllText((Join-Path $beside 'qkvm-test-vm-scripts.mark'), $madeMark)
            if (Test-MadeScratch $beside) { 'a folder with its mark, but another, was taken for it' }
        } finally {
            Microsoft.PowerShell.Management\Remove-Item -LiteralPath $beside -Recurse -Force
        }
        if (Test-MadeScratch (Join-Path $madeScratch 'app')) { 'a folder in it was taken for it' }
    }
    # --- the setup suite's safeguards (tools/test_setup_vm.ps1; a fresh review of the setup suite, L5)
    # Its functions are taken from its syntax tree, held to a list of what they may call as the helpers above are (their
    # own: what a look at a folder, a wait, a setup's run and a step's record need), and run, with step 15's own
    # statements, in child Windows PowerShells of their own: they keep what they hold in their script's scope (the
    # clock, what was not read, the calls of UI Automation's), and end the run with exit where the clock moved, as on a
    # VM. Each child is given the same stand-ins for the file commands as this test (every place it writes to in its own
    # folder of the scratch folder), a Start-Sleep of 10 ms (Get-Sha256 tries a file 40 times), no Windows' list of
    # processes but the one a case makes (Get-CimInstance) and no Windows' consent prompt (Get-Process); and nothing to
    # run but what a case gives it: PING.EXE to 127.0.0.1 as a setup and its children, ended by the case. What fails says
    # "FAIL: " in the child, and fails the check here.
    $setupTokens = $null
    $setupErrors = $null
    $setupTree = [System.Management.Automation.Language.Parser]::ParseFile($SetupScript, [ref] $setupTokens, [ref] $setupErrors)
    Check 'the setup suite parses in Windows PowerShell' { @($setupErrors) | ForEach-Object { "line $($_.Extent.StartLineNumber): $($_.Message)" } }
    Check 'nothing unrolled is counted or indexed bare in the setup suite' { Find-BareCounts $setupTree }
    # Its own waits and setups' runs are timed by its monotonic clock, as the upgrade step's are (the outside review of
    # 0.2.1: a Wait-Until and an Invoke-Setup timed by the wall clock passed this test whole). Invoke-Setup reads the
    # wall clock by design in one statement alone, its record of when it began ($began, said as Began and used for nothing
    # else); and Stop-Tree, which it calls, compares Windows' starts by design (its 2 s slack, driven below), and
    # Get-ClockShift, which it calls as it begins to say where the wall clock stood then (Get-ClockBack), compares the two
    # clocks by design: neither is walked into.
    Check 'the setup suite''s Wait-Until and Invoke-Setup are timed by the monotonic clock' {
        Find-NotMonotonic $setupTree @('Get-Clock', 'Wait-Until', 'Invoke-Setup') @('Stop-Tree', 'Get-ClockShift') @('$began = [DateTime]::UtcNow')
        Find-WallStartUses $setupTree
    }
    # (And that check itself: a use of the start beside its record is found, and the record alone let be.)
    Check 'the setup suite''s check of Invoke-Setup''s wall-clock start sees it used for more than its record' {
        $sample = 'function Invoke-Setup { $began = [DateTime]::UtcNow; $t0 = Get-Clock; return [pscustomobject]@{ Seconds = [Math]::Round((Get-Clock) - $t0, 1); Began = $began } }'
        $clean = @(Find-WallStartUses ([System.Management.Automation.Language.Parser]::ParseInput($sample, [ref] $null, [ref] $null)))
        if ($clean.Count) { "it found a use where the start is its record alone: $($clean -join ' / ')" }
        $used = $sample.Replace('Seconds = [Math]::Round((Get-Clock) - $t0, 1)', 'Seconds = [Math]::Round(((Get-Clock) - $t0) + ($began - $began).TotalSeconds, 1)')
        $found = @(Find-WallStartUses ([System.Management.Automation.Language.Parser]::ParseInput($used, [ref] $null, [ref] $null)))
        if ($found.Count -ne 2) { "it found $($found.Count) uses of the start beside its record, not 2: $($found -join ' / ')" }
    }
    $setupDefined = @{}
    foreach ($one in @($setupTree.EndBlock.Statements | Where-Object { $_ -is [System.Management.Automation.Language.FunctionDefinitionAst] })) { $setupDefined[$one.Name] = $one }
    # (Which functions each child takes: its looks at folders and step 15's; its waits, its process trees and its watch
    # of UI Automation's calls; its clock. The guard below looks at all of them and every function of its own they call.)
    $setupLooks = 'Get-Sha256', 'Get-SumOrWhy', 'Test-NotRead', 'Add-Unread', 'Test-Refusal', 'Get-Clock', 'Get-ClockShift', 'Get-UtcOffset',
        'Get-Installed', 'Add-NotRead', 'Get-FolderSums', 'Test-Earlier', 'Test-Unchanged', 'Reset-ToOlder', 'Write-Step', 'Write-Summary'
    $setupWaits = 'Test-Refusal', 'Test-Condition', 'Wait-Until', 'Get-Clock', 'Get-ClockShift', 'Get-ClockBack', 'Get-UtcOffset', 'Stop-Tree', 'Test-SameStart',
        'Get-SetupProcesses', 'Invoke-Setup', 'Test-Copying', 'Read-Shared', 'Write-Step', 'Write-Summary', 'Test-StartedAgain', 'Read-Log', 'Get-Log', 'Test-Mutex',
        'Test-ProgramRunning', 'Test-GoneOrEmpty', 'Test-CutNow', 'Test-AnyUpdateCheckAt'
    $setupClock = 'Get-Clock', 'Get-ClockShift', 'Get-UtcOffset', 'Write-Step', 'Write-Summary'
    $setupStops = @($setupClock) + 'Write-Stopped'
    # (The suite's own settings the functions read: taken from its top level as it sets them, in its order.)
    $setupSettings = 'Clock', 'ClockWallBegan', 'ClockShift', 'ClockShiftAtSetup', 'ClockMoveSeconds', 'ClockOffset', 'AutomationHungSeconds', 'automationHung', 'unread',
        'results', 'StallSeconds', 'StartedLine', 'AsideEnding', 'copyBegan'
    $setupMissing = @(@($setupLooks) + @($setupWaits) + @($setupStops) | Select-Object -Unique | Where-Object { -not $setupDefined.ContainsKey($_) })
    Check 'the setup suite defines every function driven here' { @($setupMissing | ForEach-Object { "$_ is not in the setup suite" }) }
    $settingStatements = @($setupTree.EndBlock.Statements | Where-Object { $_ -is [System.Management.Automation.Language.AssignmentStatementAst] -and
            $_.Left -is [System.Management.Automation.Language.VariableExpressionAst] -and $setupSettings -contains $_.Left.VariablePath.UserPath })
    $settingsText = (@($settingStatements | ForEach-Object { $_.Extent.Text }) -join "`n")
    Check 'the setup suite sets each of its settings driven here once' {
        foreach ($name in $setupSettings) {
            $count = @($settingStatements | Where-Object { $_.Left.VariablePath.UserPath -eq $name }).Count
            if ($count -ne 1) { "it sets `$$name $count times at its top level, not once" }
        }
    }
    # The bound after which a call of UI Automation's is taken for hung leaves room past the setup's own longest wait
    # without a message, during which a look made as it begins waits all of it out (0ac6544c; its probe waited 70 s for
    # real; brought here by the outside review of 0.2.1): by the setup's own script (-Iss), the program's close
    # (UpdateWaitMs) or the starts made during the copy (StartsEndMs) with the flush's tries after them (FlushTries x
    # FlushStepMs); the bound at least half as long again, for a loaded VM.
    Check 'the setup suite''s bound for a hung call of UI Automation''s is past the setup''s longest wait without a message, and half as long again' {
        $constants = @{}
        foreach ($name in 'UpdateWaitMs', 'StartsEndMs', 'FlushTries', 'FlushStepMs') {
            $found = @(Select-String -LiteralPath $Iss -Pattern "^\s*$name\s*=\s*(\d+);")
            if ($found.Count -ne 1) { "the setup's script says $name $($found.Count) times, not once" } else { $constants[$name] = [int] $found[0].Matches[0].Groups[1].Value }
        }
        $bound = @($settingStatements | Where-Object { $_.Left.VariablePath.UserPath -eq 'AutomationHungSeconds' })
        if ($constants.Count -eq 4 -and $bound.Count -eq 1) {
            $longest = [Math]::Max($constants.UpdateWaitMs, $constants.StartsEndMs + $constants.FlushTries * $constants.FlushStepMs) / 1000
            $seconds = 0
            if (-not [int]::TryParse($bound[0].Right.Extent.Text, [ref] $seconds)) { "`$AutomationHungSeconds is set to $($bound[0].Right.Extent.Text), not a number of seconds" }
            elseif ($seconds -lt 1.5 * $longest) { "`$AutomationHungSeconds is $seconds s, not at least half as long again as the setup's longest wait without a message, $longest s" }
        }
    }
    # Step 15's own statements (as m1's case ran them): its older install and its Qt (Reset-ToOlder's look), and from its
    # look after the update to its Write-Step; the setup's run between them is not made here.
    $top = @($setupTree.EndBlock.Statements)
    $olderAt = -1
    for ($at = 0; $at -lt $top.Count; $at++) { if ($top[$at].Extent.Text -eq '$older = Reset-ToOlder ''15'' $failures') { $olderAt = $at; break } }
    $judgedFrom = -1
    $judgedTo = -1
    if ($olderAt -ge 0) {
        for ($at = $olderAt + 1; $at -lt $top.Count -and $judgedFrom -lt 0; $at++) { if ($top[$at].Extent.Text -eq '$after = Get-Installed') { $judgedFrom = $at } }
        for ($at = [Math]::Max($judgedFrom, 0); $at -lt $top.Count -and $judgedTo -lt 0; $at++) { if ($top[$at].Extent.Text.StartsWith('Write-Step ''15''', [StringComparison]::Ordinal)) { $judgedTo = $at } }
    }
    $step15Found = $olderAt -ge 0 -and $judgedFrom -gt $olderAt -and $judgedTo -gt $judgedFrom -and $top[$olderAt + 1].Extent.Text -like '$olderQt = *'
    Check 'the setup suite''s step 15 is found by its own statements' { if (-not $step15Found) { "its older install at $olderAt, its look after the update at $judgedFrom, its Write-Step at $judgedTo" } }
    $olderText = if ($step15Found) { ($top[$olderAt..($olderAt + 1)] | ForEach-Object { $_.Extent.Text }) -join "`n" } else { '' }
    # (Its look after the update apart from the rest: the case holds Qt6Core.dll at that look alone, as a scanner holds a
    # file just written for a while; the look of Test-Installed after it then reads it.)
    $judgedLook = if ($step15Found) { $top[$judgedFrom].Extent.Text } else { '' }
    $judgedText = if ($step15Found) { ($top[($judgedFrom + 1)..$judgedTo] | ForEach-Object { $_.Extent.Text }) -join "`n" } else { '' }

    # Step 44's wait after its uninstall (W10's case, in the waits child): the one Wait-Until of the suite at $went, its
    # condition.
    $waits44 = @($setupTree.FindAll({ param($node) $node -is [System.Management.Automation.Language.CommandAst] -and [string] $node.GetCommandName() -eq 'Wait-Until' -and
                $node.Extent.Text.Contains('$went') -and $node.CommandElements.Count -ge 2 -and $node.CommandElements[1] -is [System.Management.Automation.Language.ScriptBlockExpressionAst] }, $true))
    $condition44 = if ($waits44.Count -eq 1) { $waits44[0].CommandElements[1].ScriptBlock.EndBlock.Extent.Text } else { '' }
    Check 'the setup suite''s step 44 waits after its uninstall, once' { if ($waits44.Count -ne 1) { "it has $($waits44.Count) waits at `$went, not 1" } }
    # What they may call: the helpers' guard (Find-UnlistedCalls) with the setup suite's own lists (PowerShell's scopes are
    # dynamic: the lists set in Find-SetupUnlisted are the ones the guard reads in the calls made from it), and a few
    # calls only where they belong: a process ended (Kill) only by Stop-Tree, a process opened by its number only by
    # Stop-Tree and Get-SetupProcesses, a program started only by Invoke-Setup, a file opened only by Read-Shared and
    # Test-AnyUpdateCheckAt, to be read.
    function Find-SetupUnlisted([object[]] $Functions, [string[]] $Commands) {
        $methodsListed = 'Add', 'Clear', 'Contains', 'Dequeue', 'Dispose', 'Enqueue', 'GetType', 'GetUtcOffset', 'IndexOf', 'Kill', 'Read', 'ReadToEnd', 'Replace', 'StartsWith',
            'Substring', 'ToLowerInvariant', 'ToString', 'ToUniversalTime', 'WaitForExit'
        $staticListed = 'Diagnostics.Process::GetProcessById', 'Diagnostics.Process::Start', 'Diagnostics.Stopwatch::StartNew', 'IO.File::Open', 'IO.StreamReader::new', 'Math::Abs', 'Math::Max', 'Math::Min',
            'Math::Round', 'QkvmVm::CallsMade', 'QkvmVm::HungAfter', 'QkvmVm::TakeLate', 'Threading.Mutex::TryOpenExisting', 'TimeZoneInfo::ClearCachedData'
        $unnamedListed = @{ 'Invoke-Setup' = @('$During', '$Patient'); 'Test-Condition' = @('$Condition') }
        $typesListed = 'System.Collections.ArrayList', 'System.Collections.Queue', 'System.Diagnostics.ProcessStartInfo', 'byte[]'
        $scratchRoots = 'Out'
        Find-UnlistedCalls $Functions $Commands
        $onlyIn = @{ 'Kill' = @('Stop-Tree'); 'Diagnostics.Process::GetProcessById' = @('Stop-Tree', 'Get-SetupProcesses'); 'Diagnostics.Process::Start' = @('Invoke-Setup')
            'IO.File::Open' = @('Read-Shared', 'Test-AnyUpdateCheckAt') }
        foreach ($function in $Functions) {
            foreach ($call in @($function.Body.FindAll({ param($node) $node -is [System.Management.Automation.Language.InvokeMemberExpressionAst] -and
                            $node.Member -is [System.Management.Automation.Language.StringConstantExpressionAst] }, $true))) {
                $key = if ($call.Static -and $call.Expression -is [System.Management.Automation.Language.TypeExpressionAst]) { "$($call.Expression.TypeName.FullName)::$($call.Member.Value)" } else { [string] $call.Member.Value }
                if ($onlyIn.ContainsKey($key) -and $onlyIn[$key] -notcontains $function.Name) { "$($function.Name), line $($call.Extent.StartLineNumber): calls $key, which only $($onlyIn[$key] -join ' and ') may" }
            }
        }
    }
    $setupClosure = @(Get-OwnClosure $setupDefined (@($setupLooks) + @($setupWaits) + @($setupStops)))
    $setupFunctions = @($setupClosure | ForEach-Object { $setupDefined[$_] })
    # (Step 15's statements and the settings, as the guard reads a function: what they call, under names of their own.)
    $setupParts = @(@{ Name = 'the suite''s settings'; Text = $settingsText }, @{ Name = 'step 15'; Text = "$olderText`n$judgedLook`n$judgedText" }, @{ Name = 'step 44''s wait'; Text = $condition44 }) | ForEach-Object {
        [pscustomobject]@{ Name = $_.Name; Parameters = $null; Body = [System.Management.Automation.Language.Parser]::ParseInput($_.Text, [ref] $null, [ref] $null) } }
    # (The stand-ins the children are given, and those step 15's statements are run with: Wait-Until's condition there,
    # Test-ProgramRunning, is never run.)
    $setupStandIns = 'Get-CimInstance', 'Get-Process', 'Start-Sleep'
    $step15StandIns = 'Invoke-Setup', 'Wait-Until', 'Get-Log', 'Read-Log', 'Stop-Program', 'Test-Installed', 'Test-Data', 'Test-ProgramRunning'
    $setupCommands = @('ConvertTo-Json', 'ForEach-Object', 'Get-ChildItem', 'Get-Content', 'Get-FileHash', 'Get-Item', 'Get-ItemProperty', 'Join-Path', 'New-Object', 'Out-Null',
        'Set-Content', 'Sort-Object', 'Test-Path', 'Where-Object', 'Write-Output') + @($setupStandIns) + @($step15StandIns) + @($setupClosure)
    $setupUnlisted = @(Find-SetupUnlisted (@($setupFunctions) + @($setupParts)) $setupCommands)
    Check 'the setup suite''s functions driven here call only what is listed' { $setupUnlisted }
    # (And that guard's own few: each refused outside its place, and let be in it.)
    Check 'the setup suite''s guard keeps each of its few calls to its own place' {
        $sample = @'
function Stop-Tree { $p = [Diagnostics.Process]::GetProcessById(1); $p.Kill() }
function Get-SetupProcesses { [void] [Diagnostics.Process]::GetProcessById(1) }
function Invoke-Setup { $start = New-Object System.Diagnostics.ProcessStartInfo; [void] [Diagnostics.Process]::Start($start) }
function Read-Shared { [void] [IO.File]::Open('x', 'Open', 'Read', 'ReadWrite') }
function A { $p = [Diagnostics.Process]::GetProcessById(1); $p.Kill() }
function B { [void] [Diagnostics.Process]::Start('x') }
function C { [void] [IO.File]::Open('x', 'Open', 'Read', 'ReadWrite') }
function D { Stop-Process -Id 1 -Force }
function E { 'x' | Set-Content -LiteralPath (Join-Path $App 'x') }
'@
        $sampleTree = [System.Management.Automation.Language.Parser]::ParseInput($sample, [ref] $null, [ref] $null)
        $sampleFunctions = @($sampleTree.EndBlock.Statements | Where-Object { $_ -is [System.Management.Automation.Language.FunctionDefinitionAst] })
        $found = @(Find-SetupUnlisted $sampleFunctions @('New-Object', 'Set-Content', 'Join-Path'))
        $names = @($found | ForEach-Object { ($_ -split ',')[0] } | Sort-Object -Unique)
        if (($names -join '') -cne 'ABCDE') { "the guard found $($names -join ','), not A to E: $($found -join ' / ')" }
    }
    $setupReady = -not $setupMissing.Count -and -not $setupUnlisted.Count -and $step15Found -and $condition44

    $setupScratch = Join-Path $scratch 'setup'
    New-Item -ItemType Directory -Path $setupScratch | Out-Null
    function Get-SetupFunctionsText([string[]] $Names) { return (@($Names | ForEach-Object { $setupDefined[$_].Extent.Text }) -join "`n`n") }
    function ConvertTo-Base64([string] $Text) { return [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($Text)) }
    # (The suite's Get-ClockShift, in every child, reads the two clocks one after the other, and a PC that takes the child off
    # its core between them adds that to what it says: by 0.1 s the clock's cases saw another number than the one they moved
    # it by, 8 copies of this script on two cores, 2026-11-29. So a reading that took 20 ms or more is taken again, here as
    # at the start, and no verdict rests on one.)
    $setupSteady = @'
$suiteShift = ${function:Get-ClockShift}
function Get-ClockShift {
    for (;;) {
        $reading = [Diagnostics.Stopwatch]::StartNew()
        $shift = & $suiteShift
        if ($reading.ElapsedMilliseconds -lt 20) { return $shift }
    }
}
$script:ClockShift = Get-ClockShift
'@
    # A child Windows PowerShell 5.1 running the prelude, the functions named, the suite's settings and the case, in a
    # folder of its own (CASE_ROOT): its exit code, what it said, its FAIL lines and its folder. Hidden, its output in
    # files; ended past 180 s, which only a child that hangs runs (a case's own limits, for what hangs in it, are a
    # minute at the most).
    function Invoke-SetupChild([string] $Name, [string[]] $Functions, [string] $Body) {
        $folder = Join-Path $setupScratch $Name
        New-Item -ItemType Directory -Path $folder | Out-Null
        $text = $setupPrelude + "`n" + (Get-SetupFunctionsText $Functions) + "`n" + $settingsText + "`n" + $setupSteady + "`n" + $Body
        $file = Join-Path $folder 'case.ps1'
        [IO.File]::WriteAllText($file, $text.Replace('CASE_ROOT', $folder), (New-Object System.Text.UTF8Encoding $true))
        $said = Join-Path $folder 'said.txt'
        $watch = [Diagnostics.Stopwatch]::StartNew()
        # (With Windows PowerShell's own module path, the machine's: one that a PowerShell 7 left in the environment, as a
        # job or a gate run by PowerShell 7 starts this, has a child load that PowerShell's modules, where it found no
        # Get-FileHash, 2026-11-25 on a builder VM.)
        $modulePath = $env:PSModulePath
        $env:PSModulePath = [Environment]::GetEnvironmentVariable('PSModulePath', 'Machine')
        try {
            $child = Start-Process -FilePath (Join-Path $PSHOME 'powershell.exe') -ArgumentList '-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', "`"$file`"" -PassThru -WindowStyle Hidden -RedirectStandardOutput $said -RedirectStandardError "$said.err"
        } finally { $env:PSModulePath = $modulePath }
        # (Its handle taken now: without it, Windows PowerShell gives no exit code of a process started so.)
        [void] $child.Handle
        $ended = $child.WaitForExit(180000)
        if (-not $ended) { Microsoft.PowerShell.Management\Stop-Process -Id $child.Id -Force -ErrorAction SilentlyContinue }
        $child.WaitForExit()
        $lines = @(@(Get-Content -LiteralPath $said -ErrorAction SilentlyContinue) + @(Get-Content -LiteralPath "$said.err" -ErrorAction SilentlyContinue) | ForEach-Object { [string] $_ })
        Write-Host "(the setup suite's cases, $Name`: $([Math]::Round($watch.Elapsed.TotalSeconds, 1)) s)"
        return [pscustomobject]@{ Exit = $(if ($ended) { $child.ExitCode } else { 'not ended in 180 s (it hung)' }); Said = $lines; Folder = $folder
            Fails = @($lines | Where-Object { $_.StartsWith('FAIL: ', [StringComparison]::Ordinal) } | ForEach-Object { $_.Substring(6) }) }
    }
    # What a child that runs to its end says: its own failures, and where it ended otherwise (a fault, or ended early).
    function Get-ChildFailures($Ran) {
        @($Ran.Fails)
        if ($Ran.Exit -ne 0 -or -not @($Ran.Said | Where-Object { $_ -ceq 'CASES DONE' }).Count) {
            "the cases ended $($Ran.Exit) before their end: $(@($Ran.Said | Where-Object { $_ -and -not $_.StartsWith('FAIL: ', [StringComparison]::Ordinal) } | Select-Object -Last 6) -join ' | ')"
        }
    }
    $setupPrelude = @'
Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'
$caseRoot = 'CASE_ROOT'
# (As the harness that wrote this: every place a command writes to is resolved and held to this folder first.)
$script:scratchRoot = [IO.Path]::GetFullPath($caseRoot).TrimEnd('\') + '\'
function Assert-InScratch([object[]] $Places, [string] $By) {
    $given = @($Places | Where-Object { $_ })
    if (-not $given.Count) { [Console]::Out.WriteLine("FAIL: $By with no place it writes to"); throw "$By with no place it writes to: refused" }
    foreach ($place in $given) {
        $full = [IO.Path]::GetFullPath([string] $place)
        if (-not $full.StartsWith($script:scratchRoot, [StringComparison]::OrdinalIgnoreCase)) { [Console]::Out.WriteLine("FAIL: $By would write to $full, outside the case's folder"); throw "$By would write to $full, which is outside the case's folder: refused" }
    }
}
function New-Item([string] $ItemType, [string[]] $Path) {
    Assert-InScratch @($Path) 'New-Item'
    Microsoft.PowerShell.Management\New-Item @PSBoundParameters
}
function Copy-Item([string[]] $LiteralPath, [string[]] $Path, [string] $Destination) {
    Assert-InScratch @($Destination) 'Copy-Item'
    Microsoft.PowerShell.Management\Copy-Item @PSBoundParameters
}
function Set-Content {
    param([Parameter(ValueFromPipeline = $true)] [object[]] $Value, [string[]] $LiteralPath, [string[]] $Path, [string] $Encoding)
    begin { Assert-InScratch (@($LiteralPath) + @($Path)) 'Set-Content'; $all = New-Object System.Collections.ArrayList }
    process { foreach ($one in @($Value)) { [void] $all.Add($one) } }
    end {
        $given = @{ Value = @($all) }
        foreach ($key in 'LiteralPath', 'Path', 'Encoding') { if ($PSBoundParameters.ContainsKey($key)) { $given[$key] = $PSBoundParameters[$key] } }
        Microsoft.PowerShell.Management\Set-Content @given
    }
}
function Start-Sleep([int] $Milliseconds = 0, [int] $Seconds = 0) { [Threading.Thread]::Sleep(10) }
$script:cimRecords = @{}
function Get-CimInstance([string] $ClassName, [string] $Filter) { if ($script:cimRecords.ContainsKey($Filter)) { return @($script:cimRecords[$Filter]) }; return @() }
function Get-Process { }
$script:caseFailures = 0
# (Each on a line of its own, whatever stands before it: a process a case starts writes where this one does, and one it
# ends may leave half a line there.)
function Fail([string] $Text) { $script:caseFailures++; [Console]::Out.WriteLine("`r`nFAIL: $Text") }
$Machine = 'test'; $os = [Environment]::OSVersion.Version; $PcKind = 'x64'; $Hypervisor = 'none: a test'; $newVersion = '0.2.1'; $oldVersion = '0.2.0'
$Out = Join-Path $caseRoot 'results'
New-Item -ItemType Directory -Path $Out | Out-Null
$UserKey = "HKCU:\Software\qkvm-test-vm-scripts-none-$([Guid]::NewGuid().ToString('N'))"
$MachineKeys = @()
$StartMenuEntry = Join-Path $caseRoot 'no-start-menu.lnk'
$DesktopEntry = Join-Path $caseRoot 'no-desktop.lnk'
$SilentArguments = '/VERYSILENT'
$OlderSetup = Join-Path $caseRoot 'no-older-setup.exe'
function Lock-File([string] $File) { return [IO.File]::Open($File, 'Open', 'Read', 'None') }
function Read-Record([string] $Name) { return (Get-Content -LiteralPath (Join-Path $Out "$Name.json") -Raw | ConvertFrom-Json) }
function New-App([string] $Name) {
    $folder = Join-Path $caseRoot $Name
    New-Item -ItemType Directory -Path (Join-Path $folder 'plugins') | Out-Null
    [IO.File]::WriteAllText((Join-Path $folder 'qkvm-desktop.exe'), 'the program')
    [IO.File]::WriteAllText((Join-Path $folder 'Qt6Core.dll'), 'the same Qt in both versions')
    [IO.File]::WriteAllText((Join-Path $folder 'plugins\a.dll'), 'a library')
    [IO.File]::WriteAllText((Join-Path $folder 'unins000.dat'), 'the uninstaller''s data')
    return $folder
}
'@
    # (Held by this process's own handles, its delete pending, until it is let go of.)
    $setupPendingType = @'
# A file or folder held by a handle of this process's own, and its delete asked for the classic way (FileDispositionInfo):
# while that handle is open, the name stays, its delete pending, and a look at it is refused, as an uninstaller's delete
# of a file another process holds leaves it. Let go of, it is gone.
if (-not ('QkvmTestPending' -as [type])) {
    Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class QkvmTestPending {
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern IntPtr CreateFileW(string name, uint access, uint share, IntPtr security, uint disposition, uint flags, IntPtr template);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetFileInformationByHandle(IntPtr file, int kind, ref byte delete, uint size);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    public static IntPtr Hold(string path) {
        IntPtr held = CreateFileW(path, 0x80000000u, 7, IntPtr.Zero, 3, 0x02000000u, IntPtr.Zero);
        if (held == new IntPtr(-1)) throw new InvalidOperationException("not held: " + Marshal.GetLastWin32Error());
        IntPtr file = CreateFileW(path, 0x00010000u, 7, IntPtr.Zero, 3, 0x02000000u, IntPtr.Zero);
        if (file == new IntPtr(-1)) { CloseHandle(held); throw new InvalidOperationException("not opened to delete: " + Marshal.GetLastWin32Error()); }
        byte yes = 1;
        bool done = SetFileInformationByHandle(file, 4, ref yes, 1);
        int error = done ? 0 : Marshal.GetLastWin32Error();
        CloseHandle(file);
        if (!done) { CloseHandle(held); throw new InvalidOperationException("its delete refused: " + error); }
        return held;
    }
    public static void Let(IntPtr held) { CloseHandle(held); }
}
"@
}
'@
    $setupLooksBody = @'
PENDING_TYPE
# --- What a look at a folder could not read (b561730f): said so in its place, never the end of the run.
# 1. A file whose delete is pending (unins000.dat, as an uninstall leaves it): Get-Installed comes back, saying it could
# not read that file and summing the rest; Test-Earlier and Test-Unchanged fail naming it; two looks are never the same;
# Get-FolderSums says it too.
$App = New-App 'app-file'
$earlier = Get-Installed
$held = [QkvmTestPending]::Hold((Join-Path $App 'unins000.dat'))
try {
    $look = Get-Installed
    $files = $look.Files
    if (-not $files.Contains('qkvm-desktop.exe') -or [string] $files['qkvm-desktop.exe'].sha256 -notmatch '\A[0-9a-f]{64}\z') { Fail 'Get-Installed did not sum the files it could read' }
    if (-not $files.Contains('unins000.dat') -or [string] $files['unins000.dat'].sha256 -notlike 'not read at *') { Fail "Get-Installed does not say it could not read unins000.dat: $(@($files.Keys) -join ', ')" }
    $said = New-Object System.Collections.ArrayList
    Test-Earlier $earlier $said
    if (-not (@($said) -match 'unins000\.dat could not be read').Count) { Fail "Test-Earlier does not fail naming the file it could not read: $(@($said) -join ' / ')" }
    $said = New-Object System.Collections.ArrayList
    Test-Unchanged $look $said
    if (-not $said.Count) { Fail 'Test-Unchanged took two looks at a file it could not read for the same' }
    $again = Get-Installed
    if (($look.Files | ConvertTo-Json -Depth 4) -eq ($again.Files | ConvertTo-Json -Depth 4)) { Fail 'two looks at a folder with a file that could not be read are the same' }
    $sums = Get-FolderSums $App
    if (-not $sums.Contains('unins000.dat') -or [string] $sums['unins000.dat'] -notlike 'not read at *') { Fail 'Get-FolderSums does not say it could not read unins000.dat' }
} catch { Fail "a look at a folder with a file whose delete is pending ended: $($_.Exception.Message)" } finally { [QkvmTestPending]::Let($held) }
# 2. A folder whose delete is pending (plugins\platforms): both looks come back, saying the folder could not be listed
# whole, and Test-Earlier fails naming it.
$App = New-App 'app-folder'
New-Item -ItemType Directory -Path (Join-Path $App 'plugins\platforms') | Out-Null
$earlier = Get-Installed
$held = [QkvmTestPending]::Hold((Join-Path $App 'plugins\platforms'))
try {
    $look = Get-Installed
    if (-not @($look.Files.Keys | Where-Object { [string] $look.Files[$_].sha256 -like 'not listed at *' }).Count) { Fail "Get-Installed does not say it could not list the folder whole: $(@($look.Files.Keys) -join ', ')" }
    $said = New-Object System.Collections.ArrayList
    Test-Earlier $earlier $said
    if (-not (@($said) -match 'could not be read').Count) { Fail "Test-Earlier does not fail naming what could not be listed: $(@($said) -join ' / ')" }
    $sums = Get-FolderSums $App
    if (-not @($sums.Keys | Where-Object { [string] $sums[$_] -like 'not listed at *' }).Count) { Fail 'Get-FolderSums does not say it could not list the folder whole' }
} catch { Fail "a look at a folder holding one whose delete is pending ended: $($_.Exception.Message)" } finally { [QkvmTestPending]::Let($held) }
# 3. A folder gone holds nothing; a whole one is summed whole.
$App = Join-Path $caseRoot 'gone'
$look = Get-Installed
if ($look.Files.Count) { Fail 'Get-Installed at a folder that is not there does not give nothing' }
$App = New-App 'app-whole'
$look = Get-Installed
if (@($look.Files.Keys | Where-Object { [string] $look.Files[$_].sha256 -notmatch '\A[0-9a-f]{64}\z' }).Count -or $look.Files.Count -ne 4) { Fail 'Get-Installed at a whole folder does not sum its four files' }
# 4. A folder removed between the look whether it is there and its listing holds nothing, never "not listed".
$App = Join-Path $caseRoot 'vanished'
$script:pathLooks = 0
function Test-Path([string] $LiteralPath, [string] $PathType) { $script:pathLooks++; return ($script:pathLooks -eq 1) }
try {
    $look = Get-Installed
    $script:pathLooks = 0
    $sums = Get-FolderSums $App
} finally { Remove-Item function:Test-Path }
if ($look.Files.Count) { Fail "Get-Installed at a folder removed as it looked does not give nothing: $(@($look.Files.Keys) -join ', ')" }
if ($sums.Count) { Fail 'Get-FolderSums at a folder removed as it looked does not give nothing' }
$script:unread.Clear()

# --- Step 15 never takes a file not read for a change of Qt (a review of 0.2.1): its own statements, from
# Reset-ToOlder to its Write-Step, at a made-up folder; Qt6Core.dll held by this process (no sharing) at either look.
function Invoke-Setup { return [pscustomobject]@{ Exit = 0; Seconds = 1.0; Consent = $false; Began = [DateTime]::UtcNow } }
function Wait-Until { return $true }
function Test-ProgramRunning { return $true }
function Get-Log([string] $Name) { return Join-Path $Out "$Name.log" }
function Read-Log([string] $Name) { return 'Started qKVM Desktop from its folder with --after-update, its copy judged: it starts itself anew once this setup has ended.' }
function Stop-Program { return @('closed (1)') }
function Test-Installed([string] $Version, [System.Collections.ArrayList] $Failures) { $state = Get-Installed; Add-NotRead $state $Failures; return $state }
function Test-Data([System.Collections.ArrayList] $Failures) { }
$olderText = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String('OLDER_TEXT'))
$judgedLook = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String('JUDGED_LOOK'))
$judgedText = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String('JUDGED_TEXT'))
function Invoke-Step15([string] $Case, [string] $Held, [switch] $ChangeQt) {
    $script:App = New-App "app15-$Case"
    $script:Program = Join-Path $App 'qkvm-desktop.exe'
    $script:aside = "$Program.old-update"
    $script:aside15 = $true; $script:absent15 = $true; $script:took15 = $false
    $script:starts15 = 3; $script:refused15 = 0; $script:held15 = 1234; $script:let15 = $true
    $run = [pscustomobject]@{ Exit = 0; Seconds = 20.0; Consent = $false; Began = [DateTime]::UtcNow }
    $began = [DateTime]::UtcNow
    $failures = New-Object System.Collections.ArrayList
    $qt = Join-Path $App 'Qt6Core.dll'
    $lock = $null
    if ($Held -eq 'older') { $lock = Lock-File $qt }
    try { $said = . ([scriptblock]::Create($olderText)) } finally { if ($lock) { $lock.Dispose(); $lock = $null } }
    if ($ChangeQt) { [IO.File]::WriteAllText($qt, 'another Qt') }
    if ($Held -eq 'after') { $lock = Lock-File $qt }
    try { . ([scriptblock]::Create($judgedLook)) } finally { if ($lock) { $lock.Dispose() } }
    $said = . ([scriptblock]::Create($judgedText))
    $record = Read-Record '15-update-across-qt'
    Remove-Item -LiteralPath (Join-Path $Out '15-update-across-qt.json')
    return $record
}
function Get-NotSeen($Record) { if ($Record.PSObject.Properties['notSeen']) { return [string] $Record.notSeen } else { return '' } }
$same = Invoke-Step15 'same' ''
if (-not $same.passed -or $same.seen.qtChanged -or (Get-NotSeen $same) -notlike '*ship the same Qt6Core.dll*') { Fail "step 15, Qt6Core.dll readable and the same: passed $($same.passed), qtChanged $($same.seen.qtChanged), notSeen '$(Get-NotSeen $same)', failures $(@($same.failures) -join ' / ')" }
$changed = Invoke-Step15 'changed' '' -ChangeQt
if (-not $changed.passed -or -not $changed.seen.qtChanged -or (Get-NotSeen $changed)) { Fail "step 15, Qt6Core.dll readable and changed: passed $($changed.passed), qtChanged $($changed.seen.qtChanged), notSeen '$(Get-NotSeen $changed)'" }
foreach ($held in 'after', 'older') {
    $record = Invoke-Step15 "held-$held" $held
    $where = if ($held -eq 'after') { 'after the update' } else { 'of the older install' }
    $naming = @(@($record.failures) | Where-Object { $_ -like '*Qt6Core.dll could not be read as the step looked (not read at *' })
    if ($record.passed -or $naming.Count -ne 1) { Fail "step 15, Qt6Core.dll held at the look ${where}: the step passed $($record.passed), naming it $($naming.Count) time(s): $(@($record.failures) -join ' / ')" }
    if ($record.seen.qtChanged) { Fail "step 15, Qt6Core.dll held at the look ${where}: qtChanged recorded" }
    if ((Get-NotSeen $record) -notlike 'an update across a change of Qt: *could not be read*') { Fail "step 15, Qt6Core.dll held at the look ${where}: notSeen '$(Get-NotSeen $record)', not that it could not be read" }
}

# --- Every look of a step (M1): a step whose look met a file not read, or a folder not listed, fails naming it once,
# whatever it did with the look; the next step is not charged with it.
$App = New-App 'app-b'
$lock = Lock-File (Join-Path $App 'plugins\a.dll')
try {
    $failures = New-Object System.Collections.ArrayList
    [void] (Get-Installed)
    Write-Step '91' 'installed-passed-by' ([DateTime]::UtcNow) $failures @{ n = 1 } | Out-Null
    $one = Read-Record '91-installed-passed-by'
    if ($one.passed -or -not (@($one.failures) -like '*\plugins\a.dll could not be read as the step looked (not read at *').Count) { Fail "a step whose look by Get-Installed could not read a file and passed it by: passed $($one.passed): $(@($one.failures) -join ' / ')" }
    $failures = New-Object System.Collections.ArrayList
    [void] (Get-FolderSums $App)
    Write-Step '92' 'folder-sums-passed-by' ([DateTime]::UtcNow) $failures @{ n = 2 } | Out-Null
    $two = Read-Record '92-folder-sums-passed-by'
    if ($two.passed -or -not (@($two.failures) -like '*\plugins\a.dll could not be read as the step looked (not read at *').Count) { Fail "a step whose look by Get-FolderSums could not read a file: passed $($two.passed): $(@($two.failures) -join ' / ')" }
    $failures = New-Object System.Collections.ArrayList
    Test-Earlier ([pscustomobject]@{ Files = [ordered]@{}; Entry = $null }) $failures
    Write-Step '93' 'judged' ([DateTime]::UtcNow) $failures @{ n = 3 } | Out-Null
    $three = Read-Record '93-judged'
    $naming = @(@($three.failures) | Where-Object { $_ -like '*a.dll could not be read as the step looked (not read at *' })
    if ($three.passed -or $naming.Count -ne 1) { Fail "a step whose judged look could not read a file names it $($naming.Count) time(s): $(@($three.failures) -join ' / ')" }
} finally { $lock.Dispose() }
$failures = New-Object System.Collections.ArrayList
Write-Step '94' 'after' ([DateTime]::UtcNow) $failures @{ n = 4 } | Out-Null
$four = Read-Record '94-after'
if (-not $four.passed) { Fail "the step after them failed: $(@($four.failures) -join ' / ')" }
$App = New-App 'app-folder-b'
New-Item -ItemType Directory -Path (Join-Path $App 'plugins\platforms') | Out-Null
$held = [QkvmTestPending]::Hold((Join-Path $App 'plugins\platforms'))
try {
    $failures = New-Object System.Collections.ArrayList
    [void] (Get-Installed)
    Write-Step '95' 'not-listed-installed' ([DateTime]::UtcNow) $failures @{ n = 5 } | Out-Null
    $five = Read-Record '95-not-listed-installed'
    if ($five.passed -or -not (@($five.failures) -like '*app-folder-b could not be read as the step looked (not listed at *').Count) { Fail "a step whose look by Get-Installed could not list the folder: passed $($five.passed): $(@($five.failures) -join ' / ')" }
    $failures = New-Object System.Collections.ArrayList
    [void] (Get-FolderSums $App)
    Write-Step '96' 'not-listed-folder-sums' ([DateTime]::UtcNow) $failures @{ n = 6 } | Out-Null
    $six = Read-Record '96-not-listed-folder-sums'
    if ($six.passed -or -not (@($six.failures) -like '*app-folder-b could not be read as the step looked (not listed at *').Count) { Fail "a step whose look by Get-FolderSums could not list the folder: passed $($six.passed): $(@($six.failures) -join ' / ')" }
} finally { [QkvmTestPending]::Let($held) }

# --- And a fault of the suite's own in a look is no refusal: it still ends the run (last: it changes Get-Sha256).
$App = Join-Path $caseRoot 'app-whole'
function Get-Sha256([string] $File) { return $noSuchVariable }
$threw = $false
try { [void] (Get-Installed) } catch { $threw = $true }
if (-not $threw) { Fail 'a fault of the suite''s own in Get-Sha256 was taken for a file that could not be read' }
'CASES DONE'
exit 0
'@
    $setupWaitsBody = @'
PENDING_TYPE
# (Nothing in this child is judged by how long it took, on a PC however loaded: a wait by how often it looked, a hold by
# what was let go of when, a process by its start. Where a limit is on how long something may take, it only ends what
# hangs, and its failure says so: 60 s each.)
$HangSeconds = 60
# --- The waits take only Windows' refusals of a look for "not yet" (a review of 0.2.0).
function Measure-Wait([scriptblock] $Condition, [int] $Seconds) {
    try { return [string] (Wait-Until $Condition $Seconds) } catch { return "threw $($_.FullyQualifiedErrorId)" }
}
# (An error at once is told by how often its condition was looked at, once: by how long it took, under 1.5 s, a gate's
# load made 1.6 s of one, gate box33, 2026-11-29. The wait's own clock goes on by a quarter of a second at each look of it
# here, so that a wait that takes the error for "not yet" looks again, however long one look took.)
$script:steppedClock = 0.0
function Get-StepsOfAWait([scriptblock] $Condition, [int] $Seconds) {
    function Get-Clock { $script:steppedClock += 0.25; return $script:steppedClock }
    return (Measure-Wait $Condition $Seconds)
}
foreach ($case in @(
        @('a variable misspelled', { $script:looksMade++; $noSuchVariable -eq 1 }),
        @('a command misspelled', { $script:looksMade++; Test-ProgramRuning }),
        @('a property misspelled', { $script:looksMade++; $made = [pscustomobject] @{ there = 1 }; $made.notThere -eq 1 }))) {
    $script:looksMade = 0
    $gave = Get-StepsOfAWait $case[1] 3
    if ($gave -notlike 'threw *' -or $script:looksMade -ne 1) { Fail "a condition with $($case[0]) gave $gave after $($script:looksMade) looks, not an error at the first" }
}
# (And one that is only not yet is looked at again by that clock, or the looks above would tell nothing.)
$script:looksMade = 0
$gave = Get-StepsOfAWait { $script:looksMade++; $false } 3
if ($gave -ne 'False' -or $script:looksMade -lt 2) { Fail "a condition not met gave $gave after $($script:looksMade) looks" }
$heldFile = Join-Path $caseRoot 'held.txt'
[IO.File]::WriteAllText($heldFile, 'x')
$lock = Lock-File $heldFile
try {
    $gave = Measure-Wait { $open = [IO.File]::Open($heldFile, 'Open', 'Read', 'ReadWrite'); $open.Dispose(); $true } 1
    if ($gave -ne 'False') { Fail "a wait to open a file held with no sharing gave $gave, not False" }
} finally { $lock.Dispose() }
$gave = Measure-Wait { @(Get-ChildItem -LiteralPath (Join-Path $caseRoot 'not-there') -Recurse -Force).Count -gt 0 } 1
if ($gave -ne 'False') { Fail "a wait at a folder not there gave $gave, not False" }
# (Each kind of refusal by itself, as itself and wrapped as a .NET method's error comes; and what is none.)
$cim = $null
try { [void] (CimCmdlets\Get-CimInstance -ClassName Win32_QkvmTestNoSuchClass) } catch { $cim = $_.Exception }
$own = $null
try { [void] $noSuchVariable } catch { $own = $_.Exception }
$refusals = [ordered]@{
    'access denied' = (New-Object UnauthorizedAccessException 'access denied')
    'a file in use' = (New-Object IO.IOException 'in use')
    'a file not there' = (New-Object IO.FileNotFoundException 'not there')
    'a path not there' = (New-Object Management.Automation.ItemNotFoundException 'not there')
    'a file in use, wrapped' = (New-Object Management.Automation.MethodInvocationException 'Exception calling', (New-Object IO.IOException 'in use'))
    'a CIM query refused' = $cim }
foreach ($name in $refusals.Keys) {
    if ($null -eq $refusals[$name]) { Fail "no $name was made" } elseif (-not (Test-Refusal $refusals[$name])) { Fail "Test-Refusal does not take $name for one" }
}
foreach ($none in @(@('a fault of the suite''s own', $own), @('an operation not valid', (New-Object InvalidOperationException 'no')))) {
    if ($null -eq $none[1] -or (Test-Refusal $none[1])) { Fail "Test-Refusal takes $($none[0]) for a refusal" }
}

# --- Where the setup must not have started the program, a look at its mutex that Windows refused is never taken for "not
# started" (Test-StartedAgain; a review of 0.2.0; brought here by the outside review of 0.2.1): the
# suite's own Test-StartedAgain, Test-ProgramRunning and Test-Mutex, at a mutex of this case's own name that this account
# may not open, at none, and at one there.
$ProgramMutex = "Local\qkvm-test-vm-scripts-$([Guid]::NewGuid().ToString('N'))"
$security = New-Object System.Security.AccessControl.MutexSecurity
$me = [Security.Principal.WindowsIdentity]::GetCurrent().User
$security.AddAccessRule((New-Object System.Security.AccessControl.MutexAccessRule($me, [System.Security.AccessControl.MutexRights]::FullControl, [System.Security.AccessControl.AccessControlType]::Deny)))
$madeIt = $false
$denied = New-Object System.Threading.Mutex($false, $ProgramMutex, [ref] $madeIt, $security)
try {
    $refusedLook = $false
    try { [void] (Test-ProgramRunning) } catch { $refusedLook = $true }
    if (-not $refusedLook) { Fail 'the case could not make a mutex whose look is refused' }
    $said = New-Object System.Collections.ArrayList
    Test-StartedAgain 'not-started' $said $false
    if (-not $said.Count) { Fail 'Test-StartedAgain passed "not started" where every look at the mutex was refused' }
    elseif (-not (@($said) -match 'refused').Count) { Fail "Test-StartedAgain's failure does not say the look was refused: $($said -join ' / ')" }
} finally { $denied.Dispose() }
$said = New-Object System.Collections.ArrayList
Test-StartedAgain 'not-started' $said $false
if ($said.Count) { Fail "with no program running, Test-StartedAgain told not started failed: $($said -join ' / ')" }
$there = New-Object System.Threading.Mutex($false, $ProgramMutex)
try {
    $said = New-Object System.Collections.ArrayList
    Test-StartedAgain 'not-started' $said $false
    if (-not $said.Count) { Fail 'with the program''s mutex there, Test-StartedAgain told not started passed' }
} finally { $there.Dispose() }

# --- Step 44's wait after an uninstall covers the folder the looks after it are at ($case.Dir) as well as the one the
# setup went into ($went): its own condition, from the suite's syntax tree, where the setup went elsewhere (gone already)
# and the case's own folder still holds a file whose delete is pending, let go of once the condition has been looked at
# and was not met; the looks after the wait must find that folder empty.
$condition44 = [scriptblock]::Create([Text.Encoding]::UTF8.GetString([Convert]::FromBase64String('STEP44_CONDITION')))
$went = Join-Path $caseRoot 'went-elsewhere'
$dir44 = Join-Path $caseRoot 'case-dir'
New-Item -ItemType Directory -Path $dir44 | Out-Null
$left44 = Join-Path $dir44 'unins000.dat'
[IO.File]::WriteAllText($left44, 'x')
$case = [ordered]@{ Name = 'shared'; Dir = $dir44 }
$script:held44 = [QkvmTestPending]::Hold($left44)
function Stop-Holding44 { if ($script:held44 -ne [IntPtr]::Zero) { [QkvmTestPending]::Let($script:held44); $script:held44 = [IntPtr]::Zero } }
try {
    $gave = Measure-Wait {
        $met = $false
        try { $met = [bool] (& $condition44) } finally { if (-not $met) { Stop-Holding44 } }
        return $met
    } $HangSeconds
    $inside = @(Get-ChildItem -LiteralPath $dir44 -Force)
} finally { Stop-Holding44 }
# (Whether the wait came back before the file was let go of is told by the file, still listed then, and never by how
# long it took: the outside review of 0.2.1.)
if ($gave -ne 'True') { Fail "step 44's wait gave $gave, with a file of `$case.Dir let go of at its first look: it hung for $HangSeconds s, or the file was not deleted" }
if ($inside.Count) { Fail "after step 44's wait, `$case.Dir still holds $($inside.Count)" }
# --- A setup's child that began before it by the wall clock is its child only where the clock was set back by that much
# during the run, 2 s at the most (a review of 0.2.1); one before that is not; and on a clock that held still, none is
# (outside review of 0.2.1, 5.4: a process of another's whose parent's number the setup took within the 2 s was taken
# for its child, ended and its windows searched). By Get-SetupProcesses and by Stop-Tree: PING.EXE to 127.0.0.1, each
# ended by this case; Windows' list of a setup's children made by it of their own records (their starts as Windows
# keeps them). First a "setup" begun half a second after another process its list names, on the run's clock as it
# stands; then two begun before a second setup and one after it, the run's wall clock set back (as the clock cases
# below set it) by halfway between how long before the setup the two began, whatever this PC's load made of that (by
# the 2 s themselves, the case asked for starts 1 s apart, which a loaded PC does not promise).
$ping = Join-Path $env:SystemRoot 'System32\PING.EXE'
$started = New-Object System.Collections.ArrayList
function Start-Ping {
    $start = New-Object System.Diagnostics.ProcessStartInfo
    $start.FileName = $ping; $start.Arguments = '-n 900 127.0.0.1'; $start.UseShellExecute = $false; $start.CreateNoWindow = $true
    $process = [Diagnostics.Process]::Start($start)
    [void] $started.Add($process)
    return $process
}
$clockWallBegan2 = $script:ClockWallBegan
if ($ClockMoveSeconds -ne 2) { Fail "the suite holds a setup's children to $ClockMoveSeconds s, not 2" }
try {
    $stray = Start-Ping
    [Threading.Thread]::Sleep(500)
    $still = Start-Ping
    $strayRecord = CimCmdlets\Get-CimInstance Win32_Process -Filter "ProcessId = $($stray.Id)"
    $stillRecord = CimCmdlets\Get-CimInstance Win32_Process -Filter "ProcessId = $($still.Id)"
    $gapStray = ($stillRecord.CreationDate - $strayRecord.CreationDate).TotalSeconds
    if ($gapStray -le 0) { Fail "Windows does not keep the starts in their order: $gapStray s" }
    else {
        $script:ClockWallBegan = [DateTime]::UtcNow - $script:Clock.Elapsed
        $script:cimRecords["ParentProcessId = $($still.Id)"] = @($strayRecord)
        if (@(Get-SetupProcesses $still.Id) -contains $stray.Id) { Fail "Get-SetupProcesses takes a process that began $([Math]::Round($gapStray, 2)) s before the setup for its child, on a clock that held still" }
        Stop-Tree $still.Id
        [void] $still.WaitForExit($HangSeconds * 1000)
        if (-not $still.HasExited) { Fail "Stop-Tree did not end the setup (it ran on $HangSeconds s after)" }
        if ($stray.HasExited) { Fail "Stop-Tree ended a process that began $([Math]::Round($gapStray, 2)) s before the setup, on a clock that held still" }
    }
    $script:cimRecords = @{}
    # (Each begun half a second after the one before: a loaded PC may put them further apart. What this case asks is that the
    # child that began $gapWithin before the setup is within what the suite lets through, $ClockMoveSeconds at the most
    # (Get-ClockBack), and the one that began $gapEarly before it is not: a try whose child began that much before or more is
    # made again, up to five times, and the case fails for it only then. The outside re-check of 0.2.1, n5.5b: it was made
    # once, and a PC that took the starts more than 2 s apart failed it for that alone.)
    $early = $null; $within = $null; $setup = $null; $after = $null
    $records = @{}
    $gapEarly = 0.0
    $gapWithin = 0.0
    for ($try = 1; $try -le 5; $try++) {
        $early = Start-Ping
        [Threading.Thread]::Sleep(500)
        $within = Start-Ping
        [Threading.Thread]::Sleep(500)
        $setup = Start-Ping
        [Threading.Thread]::Sleep(500)
        $after = Start-Ping
        $records = @{}
        foreach ($one in $early, $within, $setup, $after) { $records[$one.Id] = CimCmdlets\Get-CimInstance Win32_Process -Filter "ProcessId = $($one.Id)" }
        $gapEarly = ($records[$setup.Id].CreationDate - $records[$early.Id].CreationDate).TotalSeconds
        $gapWithin = ($records[$setup.Id].CreationDate - $records[$within.Id].CreationDate).TotalSeconds
        if ($gapWithin -gt 0 -and $gapWithin -lt $ClockMoveSeconds -and $gapEarly -gt $gapWithin) { break }
        foreach ($one in $early, $within, $setup, $after) { if (-not $one.HasExited) { $one.Kill(); [void] $one.WaitForExit($HangSeconds * 1000) } }
    }
    if ($gapWithin -le 0 -or $gapWithin -ge $ClockMoveSeconds -or $gapEarly -le $gapWithin) { Fail "Windows does not keep the starts in their order, or this PC began the processes more than $ClockMoveSeconds s apart in five tries: $gapEarly s and $gapWithin s before the setup" }
    else {
        $script:ClockWallBegan = [DateTime]::UtcNow - $script:Clock.Elapsed + [TimeSpan]::FromSeconds(($gapEarly + $gapWithin) / 2)
        $script:cimRecords["ParentProcessId = $($setup.Id)"] = @($records[$early.Id], $records[$within.Id], $records[$after.Id])
        $ids = @(Get-SetupProcesses $setup.Id)
        if ($ids -notcontains $setup.Id) { Fail 'Get-SetupProcesses does not give the setup itself' }
        if ($ids -notcontains $within.Id) { Fail "Get-SetupProcesses does not take a child that began $([Math]::Round($gapWithin, 2)) s before the setup" }
        if ($ids -notcontains $after.Id) { Fail 'Get-SetupProcesses does not take a child that began after the setup' }
        if ($ids -contains $early.Id) { Fail "Get-SetupProcesses takes a process that began $([Math]::Round($gapEarly, 2)) s before the setup for its child" }
        # The same clock, set back before the setup began (as Invoke-Setup records where the clock stood then): the starts
        # of the setup and of what it started are all after that, so a process that began before the setup is another's,
        # and neither is taken; one that began after it still is (the outside review of 0.2.1, 5.4, once more: the setback
        # was counted from the run's beginning, and let such a process in).
        $backAfter = Get-ClockBack
        $script:ClockShiftAtSetup = Get-ClockShift
        $backBefore = Get-ClockBack
        $idsBefore = @(Get-SetupProcesses $setup.Id)
        # And the other order, the outside re-check of 0.2.1, n5.5c: the clock advanced by a second before the setup began
        # and was set back by a second after it, a net shift of nothing since the suite began, and a step back of a second
        # since the setup began: a child that began 100 ms after it seems 900 ms older, and is let through.
        $script:ClockShiftAtSetup = (Get-ClockShift) + 1.0
        $backAfterAnAdvance = Get-ClockBack
        $script:ClockShiftAtSetup = 0.0
        if ([Math]::Abs($backAfterAnAdvance - 1.0) -gt 0.1) { Fail "a clock advanced by 1 s before the setup began and set back by 1 s after it lets a child through by $backAfterAnAdvance s, not 1 s" }
        if ($backAfter -le 0) { Fail "a clock set back by $([Math]::Round(($gapEarly + $gapWithin) / 2, 2)) s since the setup began lets no child through ($backAfter s)" }
        # (Not by exactly 0: the two clocks drift apart by a few thousandths of a second between two readings.)
        if ($backBefore -gt 0.1) { Fail "a clock set back before the setup began lets a child through by $backBefore s" }
        if ($idsBefore -contains $within.Id) { Fail "Get-SetupProcesses takes a process that began $([Math]::Round($gapWithin, 2)) s before the setup for its child, where the clock was set back before the setup began" }
        if ($idsBefore -contains $early.Id) { Fail "Get-SetupProcesses takes a process that began $([Math]::Round($gapEarly, 2)) s before the setup for its child, where the clock was set back before the setup began" }
        if ($idsBefore -notcontains $after.Id) { Fail 'Get-SetupProcesses does not take a child that began after the setup, where the clock was set back before the setup began' }
        Stop-Tree $setup.Id
        $ending = [Diagnostics.Stopwatch]::StartNew()
        foreach ($one in $setup, $within, $after) { [void] $one.WaitForExit([int] [Math]::Max(0, $HangSeconds * 1000 - $ending.ElapsedMilliseconds)) }
        if (-not $setup.HasExited) { Fail "Stop-Tree did not end the setup (it ran on $HangSeconds s after)" }
        if (-not $within.HasExited) { Fail "Stop-Tree left running a child that began $([Math]::Round($gapWithin, 2)) s before the setup (it ran on $HangSeconds s after)" }
        if (-not $after.HasExited) { Fail "Stop-Tree left running a child that began after the setup (it ran on $HangSeconds s after)" }
        if ($early.HasExited) { Fail "Stop-Tree ended a process that began $([Math]::Round($gapEarly, 2)) s before the setup" }
    }
} finally {
    $script:ClockWallBegan = $clockWallBegan2
    $script:cimRecords = @{}
    foreach ($one in @($started)) { if (-not $one.HasExited) { $one.Kill(); [void] $one.WaitForExit($HangSeconds * 1000) } }
}

# --- A setup is cut in the middle of its copy (Test-CutNow): once its log names the file after the one asked for; or
# 60 s after its copy began, where it does not, and never for the time it took to begin (a setup on a loaded Windows 11
# VM took 40 s to, 2026-12-19, and was cut before it had copied anything).
$cutLog = Join-Path $caseRoot 'cut.log'
if (Test-CutNow $cutLog '\Qt6Core.dll' 200) { Fail 'a setup with no log yet was cut' }
'2026-12-19 03:14:00.000   Log opened.' | Set-Content -LiteralPath $cutLog -Encoding UTF8
if (Test-CutNow $cutLog '\Qt6Core.dll' 400) { Fail 'a setup that has copied nothing yet was cut for the time it took' }
@('Log opened.', 'Dest filename: C:\App\a.dll') | Set-Content -LiteralPath $cutLog -Encoding UTF8
if (Test-CutNow $cutLog '\Qt6Core.dll' 500) { Fail 'a setup was cut as its copy began' }
if (Test-CutNow $cutLog '\Qt6Core.dll' 559) { Fail 'a setup was cut 59 s after its copy began' }
if (-not (Test-CutNow $cutLog '\Qt6Core.dll' 561)) { Fail 'a setup whose copy never named the file was not cut 61 s after its copy began' }
# (Another setup, its log begun anew: its copy is its own.)
'Log opened.' | Set-Content -LiteralPath $cutLog -Encoding UTF8
if (Test-CutNow $cutLog '\Qt6Core.dll' 1) { Fail 'the next setup was cut before its copy' }
@('Log opened.', 'Dest filename: C:\App\a.dll', 'Dest filename: C:\App\Qt6Core.dll') | Set-Content -LiteralPath $cutLog -Encoding UTF8
if (Test-CutNow $cutLog '\Qt6Core.dll' 2) { Fail 'a setup was cut as the file asked for was begun, not once it was written' }
@('Log opened.', 'Dest filename: C:\App\a.dll', 'Dest filename: C:\App\Qt6Core.dll', 'Dest filename: C:\App\Qt6Gui.dll') | Set-Content -LiteralPath $cutLog -Encoding UTF8
if (-not (Test-CutNow $cutLog '\Qt6Core.dll' 3)) { Fail 'a setup was not cut once the file asked for was written' }

# --- What is at the program's name, looked at while a setup may move it: gone between the look and its opening, or its
# folder with it, it is not there; one that is held is no such thing, and its error stands. (Red before, 2026-12-23: the
# file gone ended the run. The look here is the suite's own, by Get-Item, after which this case does what a setup does;
# its size is read before that, since a FileInfo reads it only when it is asked for.)
$checkFolder = Join-Path $caseRoot 'check-at'
$checkFile = Join-Path $checkFolder 'qkvm-desktop.exe'
$checkAside = Join-Path $caseRoot 'moved-aside'
$script:afterLook = $null
function Get-Item([string] $LiteralPath, [switch] $Force, [string] $ErrorAction = 'Stop') {
    $found = Microsoft.PowerShell.Management\Get-Item -LiteralPath $LiteralPath -Force:$Force -ErrorAction $ErrorAction
    if ($found) { [void] $found.Length }
    if ($found -and $script:afterLook) { & $script:afterLook }
    return $found
}
function Get-CheckSeen($AfterLook) {
    if (Test-Path -LiteralPath $checkAside) { [IO.Directory]::Delete($checkAside, $true) }
    [void] [IO.Directory]::CreateDirectory($checkFolder)
    [IO.File]::WriteAllText($checkFile, 'MZ, and what follows')
    $script:afterLook = $AfterLook
    try { return [string] (Test-AnyUpdateCheckAt $checkFile) } catch { return "threw $($_.Exception.GetBaseException().GetType().Name)" } finally { $script:afterLook = $null }
}
$seen = Get-CheckSeen $null
if ($seen -ne 'True') { Fail "a small Windows program at the program's name gave $seen, not True" }
$seen = Get-CheckSeen { [IO.File]::Move($checkFile, "$checkFile.old-update") }
if ($seen -ne 'False') { Fail "a file moved aside between the look and its opening gave $seen, not False" }
[IO.File]::Delete("$checkFile.old-update")
$seen = Get-CheckSeen { [IO.Directory]::Move($checkFolder, $checkAside) }
if ($seen -ne 'False') { Fail "a folder gone between the look and the opening gave $seen, not False" }
$script:checkLock = $null
$seen = Get-CheckSeen { $script:checkLock = Lock-File $checkFile }
$script:checkLock.Dispose()
if ($seen -ne 'threw IOException') { Fail "a file held with no sharing gave $seen, where only one that is gone is not there" }

# --- A call of UI Automation's out past its bound ends the setup it was made at and fails the step (3ad8dc5b): the
# suite's own type, its calls held out by this case (BeginCall, as a look that never comes back holds one); its bound
# 1 s here (120 s in the suite). (Within its bound, by the run's own turns: the first turn at which the call has
# been out that long, by a watch begun after it, ends the setup; a second such turn is a run that goes on past it.)
ADD_TYPES
$AutomationHungSeconds = 1
$script:outCall = 0
$script:outWatch = $null
$script:turnsPastBound = 0
$run = Invoke-Setup $ping '-n 900 127.0.0.1' $HangSeconds {
    param($process, $gone)
    if (-not $script:outCall) {
        $script:outCall = [QkvmVm]::BeginCall('a look made by this test that never comes back')
        $script:outWatch = [Diagnostics.Stopwatch]::StartNew()
        return $false
    }
    if ($script:outWatch.ElapsedMilliseconds -ge 1000) { $script:turnsPastBound++ }
    return ($script:turnsPastBound -gt 1)
}
[QkvmVm]::EndCall($script:outCall)
$failures = New-Object System.Collections.ArrayList
Write-Step '81' 'hung' ([DateTime]::UtcNow) $failures @{ run = $run } | Out-Null
$hung = Read-Record '81-hung'
if ($run.Exit -ne 'automation-hung') { Fail "a setup at which a call of UI Automation's was out past its bound ended $($run.Exit), after $($script:turnsPastBound) turns past it, not automation-hung at the first (timeout: it hung for $HangSeconds s)" }
if ($hung.passed -or -not (@($hung.failures) -like 'UI Automation did not come back within 1 s from a look made by this test that never comes back*').Count) { Fail "the step of a hung call does not fail saying so: $(@($hung.failures) -join ' / ')" }
$failures = New-Object System.Collections.ArrayList
Write-Step '82' 'after-hung' ([DateTime]::UtcNow) $failures @{ n = 2 } | Out-Null
if (-not (Read-Record '82-after-hung').passed) { Fail 'the step after a hung call was charged with it' }
# (A call out from before the run is not this run's, though it is past its bound as the run begins: at the run's second
# turn this case ends the setup itself, and that end is the run's.)
$before = [QkvmVm]::BeginCall('a look made before the setup ran')
$waited = [Diagnostics.Stopwatch]::StartNew()
while ($waited.ElapsedMilliseconds -lt 1100) { [Threading.Thread]::Sleep(50) }
$script:quietTurns = 0
$quiet = Invoke-Setup $ping '-n 900 127.0.0.1' $HangSeconds {
    param($process, $gone)
    $script:quietTurns++
    if ($script:quietTurns -eq 2) { $process.Kill(); [void] $process.WaitForExit($HangSeconds * 1000) }
    return $false
}
[QkvmVm]::EndCall($before)
if ($quiet.Exit -ne -1 -or $script:quietTurns -ne 2) { Fail "a setup run while a call made before it was out ended $($quiet.Exit) at turn $($script:quietTurns), not by this case's own end of it (-1) at the second (timeout: it hung for $HangSeconds s)" }
# (Each look and each press is a call while it is out, and is no more once it is back; a look past its bound is counted,
# and the step's record says how many. That look is one of the type's own, by its private road for every look of it
# (Bounded), held by this case until it was given up: one that comes back by itself may do so before its bound is looked
# at, a bound of 0 ms included, where this PC takes this thread off its core meanwhile.)
$from = [QkvmVm]::CallsMade()
for ($at = 0; $at -lt 5; $at++) { [void] [QkvmVm]::NamesByAutomation([IntPtr]::Zero, 0) }
[QkvmVm]::Press($null)
if ([QkvmVm]::CallsMade() - $from -ne 6) { Fail "five looks and a press made $([QkvmVm]::CallsMade() - $from) calls, not 6" }
function Wait-TillBack([string] $What) {
    $waited = [Diagnostics.Stopwatch]::StartNew()
    while ([QkvmVm]::HungAfter($from, 0) -and $waited.Elapsed.TotalSeconds -lt $HangSeconds) { [Threading.Thread]::Sleep(20) }
    if ([QkvmVm]::HungAfter($from, 0)) { Fail "$What still out, hung for $HangSeconds s: $([QkvmVm]::HungAfter($from, 0))" }
}
Wait-TillBack 'the looks and the press that came back are'
[void] [QkvmVm]::TakeLate()
$let = New-Object System.Threading.ManualResetEvent $false
$heldLook = [Delegate]::CreateDelegate([Func[bool]], $let, [Threading.WaitHandle].GetMethod('WaitOne', [Type[]] @()))
$bounded = [QkvmVm].GetMethod('Bounded', [Reflection.BindingFlags] 'NonPublic, Static').MakeGenericMethod([bool])
$found = $bounded.Invoke($null, [object[]] @($heldLook, $false, 100, 'a look held by this test'))
if ($found) { Fail 'a look that was given up found something' }
if ([QkvmVm]::HungAfter($from, 0) -notlike 'a look held by this test*') { Fail 'a look that was given up is no call out any more, though it is not back' }
[void] $let.Set()
Wait-TillBack 'the look this case let go of is'
$failures = New-Object System.Collections.ArrayList
Write-Step '83' 'late' ([DateTime]::UtcNow) $failures @{ n = 3 } | Out-Null
$late = Read-Record '83-late'
if (-not $late.PSObject.Properties['automationLate'] -or [int] $late.automationLate -ne 1) { Fail 'the look past its bound was not counted, once, in the step''s record' }
if (-not $late.passed) { Fail "a step with looks past their bound, none hung, failed: $(@($late.failures) -join ' / ')" }
[Console]::Out.WriteLine("`r`nCASES DONE")
exit 0
'@
    if (-not $setupReady) {
        Check 'the setup suite''s safeguards are driven' { 'nothing of the setup suite was driven: it lacks what is driven here, or calls what is not listed (above)' }
    } else {
        $looks = Invoke-SetupChild 'looks' $setupLooks $setupLooksBody.Replace('PENDING_TYPE', $setupPendingType).Replace('OLDER_TEXT', (ConvertTo-Base64 $olderText)).Replace('JUDGED_LOOK', (ConvertTo-Base64 $judgedLook)).Replace('JUDGED_TEXT', (ConvertTo-Base64 $judgedText))
        Check 'the setup suite''s looks never end the run on what they could not read, and every step that met it fails naming it once; step 15 never takes it for a change of Qt' { Get-ChildFailures $looks }
        # (The suite's own C# of UI Automation, as it adds it; nothing of it runs but the calls the case makes.)
        $addTypes = @($setupTree.FindAll({ param($node) $node -is [System.Management.Automation.Language.CommandAst] -and [string] $node.GetCommandName() -eq 'Add-Type' -and
                    $node.Extent.Text.Contains('UIAutomationClient') }, $true) | ForEach-Object { $_.Extent.Text })
        $waits = Invoke-SetupChild 'waits' $setupWaits $setupWaitsBody.Replace('PENDING_TYPE', $setupPendingType).Replace('STEP44_CONDITION', (ConvertTo-Base64 $condition44)).Replace('ADD_TYPES', ($addTypes -join "`n"))
        Check 'the setup suite''s waits take only refusals for not yet, its setups'' children are held to 2 s, and a call of UI Automation''s out past its bound ends the setup and fails the step' { Get-ChildFailures $waits }
        # The clock (383aa54e; a review of 0.2.0): a step of the wall clock made by moving the suite's own reference
        # of it, a change of the offset from UTC by moving the offset it remembers; a child for each, as Write-Step ends the
        # run with exit.
        $clockEnd = "`n`$summary = Write-Summary`nif (-not `$summary.passed) { exit 1 }`nexit 0`n"
        $steps = @{ 1 = "Write-Step '01' 'a' ([DateTime]::UtcNow) (New-Object System.Collections.ArrayList) @{ n = 1 }"; 2 = "Write-Step '02' 'b' ([DateTime]::UtcNow) (New-Object System.Collections.ArrayList) @{ n = 2 }"
            3 = "Write-Step '03' 'c' ([DateTime]::UtcNow) (New-Object System.Collections.ArrayList) @{ n = 3 }"; 4 = "Write-Step '04' 'd' ([DateTime]::UtcNow) (New-Object System.Collections.ArrayList) @{ n = 4 }" }
        function Read-ClockRun($Ran) {
            $summaryFile = Join-Path $Ran.Folder 'results\summary.json'
            $records = @{}
            foreach ($file in @(Get-ChildItem -LiteralPath (Join-Path $Ran.Folder 'results') -Filter '0*.json')) { $records[$file.BaseName] = Get-Content -LiteralPath $file.FullName -Raw | ConvertFrom-Json }
            return [pscustomobject]@{ Exit = $Ran.Exit; Said = ($Ran.Said -join ' | '); Steps = $records
                Summary = $(if (Test-Path -LiteralPath $summaryFile) { Get-Content -LiteralPath $summaryFile -Raw | ConvertFrom-Json } else { $null }) }
        }
        $still = Read-ClockRun (Invoke-SetupChild 'clock-still' $setupClock ("$($steps[1])`n$($steps[2])`n$($steps[3])" + $clockEnd))
        $back = Read-ClockRun (Invoke-SetupChild 'clock-back' $setupClock ("$($steps[1])`n`$script:ClockWallBegan = `$script:ClockWallBegan.AddSeconds(28800)`n$($steps[2])`n$($steps[3])" + $clockEnd))
        $zone = Read-ClockRun (Invoke-SetupChild 'clock-zone' $setupClock ("$($steps[1])`n`$script:ClockOffset = `$script:ClockOffset + [TimeSpan]::FromHours(1)`n$($steps[2])`n$($steps[3])" + $clockEnd))
        $small = Read-ClockRun (Invoke-SetupChild 'clock-small' $setupClock ("$($steps[1])`n`$script:ClockWallBegan = `$script:ClockWallBegan.AddSeconds(1)`n$($steps[2])`n`$script:ClockWallBegan = `$script:ClockWallBegan.AddSeconds(-3)`n$($steps[3])`n$($steps[4])" + $clockEnd))
        Check 'the setup suite''s steps pass with the clock still, each with its drift, and the summary says no clock moved' {
            if ($still.Exit -ne 0) { "with the clock still, the run ended with $($still.Exit): $($still.Said)" }
            if ($still.Steps.Count -ne 3) { "with the clock still, $($still.Steps.Count) steps were written, not 3" }
            if (-not $still.Summary -or -not $still.Summary.passed -or -not $still.Summary.PSObject.Properties['clockMoved'] -or @($still.Summary.clockMoved).Count) { "with the clock still, the summary does not pass with an empty clockMoved: $($still.Said)" }
            foreach ($step in $still.Steps.Values) {
                if (-not $step.PSObject.Properties['clockDrift'] -or [Math]::Abs([double] $step.clockDrift) -gt 0.5) { "with the clock still, step $($step.step) does not record a drift near 0" }
                if ($step.PSObject.Properties['clockMoved']) { "with the clock still, step $($step.step) is marked clockMoved" }
            }
        }
        Check 'the setup suite stops after a step during which the wall clock was stepped, the step failed and marked, the summary written' {
            if ($back.Exit -eq 0) { 'with the wall clock stepped back, the run ended 0' }
            if ($back.Steps.ContainsKey('03-c')) { 'with the wall clock stepped back during step 02, step 03 still ran' }
            if (-not $back.Steps.ContainsKey('02-b')) { "with the wall clock stepped back, the record of step 02 was not written: $($back.Said)" }
            else {
                $two = $back.Steps['02-b']
                if ($two.passed) { 'with the wall clock stepped back during it, step 02 passed' }
                if (-not (@($two.failures) -match 'wall clock was moved by -28800 s').Count) { "step 02's failure does not say the wall clock moved by -28800 s: $(@($two.failures) -join ' / ')" }
                if (-not $two.PSObject.Properties['clockMoved'] -or [double] $two.clockMoved.seconds -ne -28800) { 'the record of step 02 has no clockMoved marker of -28800 s' }
            }
            if (-not $back.Summary) { "where the run stopped, no summary was written: $($back.Said)" }
            else {
                if ($back.Summary.passed) { 'where the run stopped for the clock, the summary passes' }
                if (-not $back.Summary.PSObject.Properties['clockMoved'] -or (@($back.Summary.clockMoved) -join ',') -ne '02-b') { "the summary's clockMoved does not name step 02" }
                if (-not $back.Summary.PSObject.Properties['stoppedAfter'] -or $back.Summary.stoppedAfter -ne '02-b') { 'the summary does not say the run stopped after step 02' }
                $entry = @($back.Summary.steps | Where-Object { $_.step -eq '02-b' })
                if ($entry.Count -ne 1 -or -not $entry[0].PSObject.Properties['clockMoved']) { "the summary's entry of step 02 is not marked clockMoved" }
            }
            if ($back.Said -notmatch 'Stopped after 02-b') { "the run does not say where it stopped: $($back.Said)" }
        }
        Check 'the setup suite stops after a step during which the offset from UTC changed' {
            if ($zone.Exit -eq 0 -or $zone.Steps.ContainsKey('03-c')) { 'with the UTC offset changed during step 02, the run went on' }
            if ($zone.Steps.ContainsKey('02-b')) {
                $two = $zone.Steps['02-b']
                if ($two.passed -or -not (@($two.failures) -match 'offset of this machine''s local time from UTC').Count) { "with the UTC offset changed, step 02 does not fail saying so: $(@($two.failures) -join ' / ')" }
                if (-not $two.PSObject.Properties['clockMoved']) { 'with the UTC offset changed, step 02 is not marked clockMoved' }
            } else { "with the UTC offset changed, the record of step 02 was not written: $($zone.Said)" }
            if (-not $zone.Summary -or -not $zone.Summary.PSObject.Properties['stoppedAfter'] -or $zone.Summary.stoppedAfter -ne '02-b') { 'with the UTC offset changed, the summary does not say the run stopped after step 02' }
            # (The offset as Windows says it now: .NET keeps what it read once until told to forget it.)
            $body = if ($setupDefined.ContainsKey('Get-UtcOffset')) { $setupDefined['Get-UtcOffset'].Body.Extent.Text } else { '' }
            $clears = $body.IndexOf('[TimeZoneInfo]::ClearCachedData()', [StringComparison]::Ordinal)
            $reads = $body.IndexOf('[TimeZoneInfo]::Local', [StringComparison]::Ordinal)
            if ($clears -lt 0 -or $reads -lt 0 -or $clears -gt $reads) { 'Get-UtcOffset does not have .NET forget the offset it read before it reads it' }
        }
        # What a step cannot go on from (a program that is not there to be started, after a step before it failed; the
        # x64 suite of 0.4.0's release ended so, with no summary.json, 2026-12-19): the suite's own trap, over steps of this
        # case's; and before the machine was judged, thrown on as it always was, with nothing written.
        $traps = @($setupTree.EndBlock.Traps)
        $trapText = if ($traps.Count -eq 1) { $traps[0].Extent.Text } else { '' }
        $stopping = @'
$judged = JUDGED
TRAP
$began = [DateTime]::UtcNow
$failures = New-Object System.Collections.ArrayList
STEP_ONE
$failures = New-Object System.Collections.ArrayList
[void] $failures.Add('found before it')
$started = Start-Process -FilePath (Join-Path $caseRoot 'no-such-program.exe') -PassThru
STEP_TWO
'@
        $stopping = $stopping.Replace('TRAP', $trapText).Replace('STEP_ONE', $steps[1]).Replace('STEP_TWO', $steps[2])
        $stopped = Read-ClockRun (Invoke-SetupChild 'stopped' $setupStops ($stopping.Replace('JUDGED', '$true') + $clockEnd))
        $early = Read-ClockRun (Invoke-SetupChild 'stopped-early' $setupStops ($stopping.Replace('JUDGED', '$false') + $clockEnd))
        Check 'the setup suite records what a step could not go on from, and writes its summary' {
            if ($traps.Count -ne 1) { "the suite has $($traps.Count) traps at its top level, not 1" }
            if ($stopped.Exit -ne 1) { "the run ended with $($stopped.Exit), not 1: $($stopped.Said)" }
            if ($stopped.Steps.ContainsKey('02-b')) { 'the step went on past what it could not start' }
            if (-not $stopped.Summary) { "no summary was written: $($stopped.Said)" }
            else {
                if ($stopped.Summary.passed) { 'the summary passes' }
                if (-not $stopped.Summary.PSObject.Properties['stoppedAfter'] -or $stopped.Summary.stoppedAfter -ne '01-a') { 'the summary does not say the run stopped after step 01' }
                if ((@($stopped.Summary.steps | ForEach-Object { $_.step }) -join ',') -ne '01-a,99-stopped') { "the summary's steps are $(@($stopped.Summary.steps | ForEach-Object { $_.step }) -join ',')" }
            }
            $record = Join-Path $setupScratch 'stopped\results\99-stopped.json'
            if (-not (Test-Path -LiteralPath $record)) { 'what it stopped at was not recorded' }
            else {
                $why = Get-Content -LiteralPath $record -Raw | ConvertFrom-Json
                if ($why.passed -or -not (@($why.failures) -match 'the step after 01-a could not go on, at line \d+: .').Count) { "its record does not say what it could not go on from: $(@($why.failures) -join ' / ')" }
                if (@($why.failures) -notcontains 'found before it') { 'its record lost what the step had found before it' }
            }
            if ($early.Exit -eq 0 -or $early.Summary) { "before the machine was judged, the run ended with $($early.Exit) and $(if ($early.Summary) { 'a' } else { 'no' }) summary" }
        }
        Check 'the setup suite cuts no setup by the time since it was started' {
            foreach ($line in @(Select-String -LiteralPath $SetupScript -Pattern '-or \$gone -gt')) { "line $($line.LineNumber): $($line.Line.Trim())" }
        }
        Check 'the setup suite lets a move of the wall clock of 1 s through, and stops at one of 3 s' {
            if (-not $small.Steps.ContainsKey('02-b') -or -not $small.Steps['02-b'].passed) { "a move of 1 s back failed step 02: $($small.Said)" }
            if (-not $small.Steps.ContainsKey('03-c') -or $small.Steps['03-c'].passed) { 'a move of 3 s forward did not fail step 03' }
            if ($small.Steps.ContainsKey('04-d')) { 'after a move of 3 s forward during step 03, step 04 still ran' }
        }
    }

    # Everything the driven functions wrote, they wrote in the scratch folder (a refusal they swallowed is kept).
    Check 'nothing was written outside the scratch folder' { @($script:outside | ForEach-Object { "refused: $_" }) }
    # (And the stand-ins themselves refuse every way out: a place beside it, one by "..", none at all; nothing is made.)
    Check 'the file commands refuse every place outside the scratch folder' {
        $away = Join-Path ([IO.Path]::GetTempPath()) "qkvm-test-vm-scripts-outside-$([Guid]::NewGuid().ToString('N'))"
        $up = Join-Path $Out "..\..\qkvm-test-vm-scripts-up-$([Guid]::NewGuid().ToString('N'))"
        $tries = @(
            { New-Item -ItemType Directory -Path $away },
            { New-Item -ItemType Directory -Path $up },
            { 'x' | Set-Content -LiteralPath $away },
            { Set-Content -Value 'x' },
            { Copy-Item -LiteralPath (Join-Path $App 'a.dll') -Destination $away },
            { Copy-Item -LiteralPath (Join-Path $App 'a.dll') })
        foreach ($try in $tries) {
            $refused = $false
            try { & $try | Out-Null } catch { $refused = $true }
            if (-not $refused) { "it let { $($try.ToString().Trim()) } be" }
        }
        foreach ($made in $away, [IO.Path]::GetFullPath($up)) {
            if (Test-Path -LiteralPath $made) { "it made $made"; Microsoft.PowerShell.Management\Remove-Item -LiteralPath $made -Recurse -Force }
        }
        if ($script:outside.Count -ne $tries.Count) { "it kept $($script:outside.Count) refusals, not $($tries.Count)" }
        $script:outside.Clear()
    }
} finally {
    # Only the folder made above, and only where it is that still (Test-MadeScratch). (PowerShell's own command, by its
    # module: no function of this run comes before it.)
    if (Test-MadeScratch $madeScratch) {
        Microsoft.PowerShell.Management\Remove-Item -LiteralPath $madeScratch -Recurse -Force -ErrorAction SilentlyContinue
    } else {
        $failed.Add("the scratch folder was not removed: $madeScratch is not as this test made it")
        Write-Output "NOT REMOVED: $madeScratch is not as this test made it"
    }
}

Write-Output ''
if ($failed.Count) { Write-Output "$($failed.Count) of $($failed.Count + $passedCount) checks FAILED"; exit 1 }
Write-Output "All $passedCount checks passed"
exit 0
