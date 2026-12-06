#Requires -Version 7.2
<#
tools/verify_release.ps1 on made-up published files: a folder, and the same served on this PC's own address
(127.0.0.1, by Python's http.server), signed with a throwaway key held in memory alone, and run as it is run: by
pwsh -File, every place in one -From as release_commands.ps1 prints it. What was built passes; every changed file,
list, signature and feed fails, so does a redirect from anywhere but GitHub, a package the feed names that is not
the ZIP built, and a run with no place to check. Nothing is asked of any host but this PC's own. Every failed check
is a "FAIL:" line, and the script then fails.
#>
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\build_common.ps1"

$failures = 0
function Check([bool] $Condition, [string] $Message) {
    if (-not $Condition) { Write-Host "FAIL: $Message"; $script:failures++ }
}
# The words of a command release_commands.ps1 printed, as PowerShell itself reads them (a path or a place is a single-quoted
# literal there, its quotes taken off and a doubled one made one): none where it is not one plain command of words and
# names of parameters, which is then a check that fails.
function Get-PrintedWords([string] $Line) {
    $errors = $null
    $ast = [Management.Automation.Language.Parser]::ParseInput($Line, [ref] $null, [ref] $errors)
    $statements = @($ast.EndBlock.Statements)
    if ($errors.Count -or $statements.Count -ne 1 -or $statements[0] -isnot [Management.Automation.Language.PipelineAst] -or
        $statements[0].PipelineElements.Count -ne 1 -or $statements[0].PipelineElements[0] -isnot [Management.Automation.Language.CommandAst]) {
        return @()
    }
    $words = [Collections.Generic.List[string]]::new()
    foreach ($element in $statements[0].PipelineElements[0].CommandElements) {
        if ($element -is [Management.Automation.Language.CommandParameterAst]) { $words.Add($element.Extent.Text) }
        elseif ($element -is [Management.Automation.Language.StringConstantExpressionAst]) { $words.Add($element.Value) }
        elseif ($element -is [Management.Automation.Language.ArrayLiteralAst] -and
            @($element.Elements | Where-Object { $_ -isnot [Management.Automation.Language.StringConstantExpressionAst] }).Count -eq 0) {
            # (Places with a comma between them and no space, as a native command is handed them: one word.)
            $words.Add(($element.Elements | ForEach-Object { $_.Value }) -join ',')
        } else { return @() }
    }
    return $words.ToArray()
}
# Whether a printed command has the parameter -Feed as a word of its own, as PowerShell reads the line: a folder named
# ` -Feed ` has the same letters inside its one quoted word, and is no parameter (the third re-check of the outside
# review of 0.2.1, t5.8: the line was told apart by looking for those letters in it).
function Test-PrintedFeed([string] $Line) { return @(Get-PrintedWords $Line) -ccontains '-Feed' }
$work = Join-Path (Split-Path -Parent $PSScriptRoot) "build/release-tests/$([guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Path $work | Out-Null
$signer = [Security.Cryptography.ECDsa]::Create([Security.Cryptography.ECCurve+NamedCurves]::nistP256)
$other = [Security.Cryptography.ECDsa]::Create([Security.Cryptography.ECCurve+NamedCurves]::nistP256)
$q = $signer.ExportParameters($false).Q
$publicKey = ([Convert]::ToHexString($q.X) + [Convert]::ToHexString($q.Y)).ToLowerInvariant()
function Sign([byte[]] $Data, $Key = $signer) {
    return $Key.SignData($Data, [Security.Cryptography.HashAlgorithmName]::SHA256,
        [Security.Cryptography.DSASignatureFormat]::IeeeP1363FixedFieldConcatenation)
}
$names = Get-ReleaseFileNames '0.1.0'
$zipName = 'qKVM-Desktop-0.1.0-windows-x64.zip'
$armZipName = 'qKVM-Desktop-0.1.0-windows-arm64.zip'
$setupName = 'qKVM-Desktop-0.1.0-windows-setup.exe'

# The stand-in host, first: what each case publishes is served from the folder it is written to.
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
$host_ = "http://127.0.0.1:$port"
$python = (Get-Command python -CommandType Application | Select-Object -First 1).Source
$served = Start-Process -FilePath $python -ArgumentList @('-I', '-m', 'http.server', '--bind', '127.0.0.1', "$port", '--directory', $work) -PassThru -WindowStyle Hidden

function Write-Feed($Context, [string] $File, [hashtable] $Change = @{}, [switch] $Setup, [switch] $Arm) {
    # (-Setup: installed copies' own feed, stable-setup.json; -Arm: Windows on Arm's, stable-arm64.json, or with -Setup
    # stable-arm64-setup.json.)
    $from = if ($Arm -and $Setup) { $Context.ArmSetupPayload } elseif ($Arm) { $Context.ArmPayload } elseif ($Setup) { $Context.SetupPayload } else { $Context.Payload }
    $payload = [ordered]@{}
    foreach ($key in $from.Keys) { $payload[$key] = $from[$key] }
    foreach ($key in $Change.Keys) { $payload[$key] = $Change[$key] }
    $bytes = [Text.UTF8Encoding]::new($false).GetBytes(($payload | ConvertTo-Json -Compress))
    $key = if ($Arm -and $Setup) { $Context.ArmSetupFeedKey } elseif ($Arm) { $Context.ArmFeedKey } elseif ($Setup) { $Context.SetupFeedKey } else { $Context.FeedKey }
    [ordered]@{ payload = [Convert]::ToBase64String($bytes); signature = [Convert]::ToBase64String((Sign $bytes $key)) } |
        ConvertTo-Json -Compress | Set-Content -LiteralPath $File -Encoding utf8 -NoNewline
}
# (-Shipping: what release_commands.ps1 holds a release to besides, review armp-1 M1: each ZIP as package.ps1 makes it,
# FFmpeg's DLLs and the package manifest in it; the FFmpeg part's record, kept twice of the same pins in a folder of
# records as build_release.ps1 -Part ffmpeg keeps them, and the run's copy of it; and the setup's record of the
# packages it was made of.)
function Get-TextFile([string] $Path, [string] $Text) {
    $bytes = [Text.Encoding]::UTF8.GetBytes($Text)
    return [ordered]@{ path = $Path; bytes = $bytes.Length; sha256 = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes)).ToLowerInvariant() }
}
$ffmpegDlls = @{ x64 = [ordered]@{ 'avcodec-63.dll' = 'made-up x64 avcodec'; 'avutil-61.dll' = 'made-up x64 avutil' }
    arm64 = [ordered]@{ 'avcodec-63.dll' = 'made-up ARM64 avcodec'; 'avutil-61.dll' = 'made-up ARM64 avutil' } }
function New-KeptFFmpeg([string] $BuiltAt, [string[]] $Reproduces = @()) {
    $sources = @((Get-TextFile 'ffmpeg-9.0.2.tar.xz' 'made-up ffmpeg source'), (Get-TextFile 'zlib-1.3.2.tar.gz' 'made-up zlib source'))
    $builds = foreach ($kind in 'x64', 'arm64') {
        $pins = [ordered]@{ ffmpeg = "$($sources[0].path) $($sources[0].bytes) $($sources[0].sha256)"; zlib = "$($sources[1].path) $($sources[1].bytes) $($sources[1].sha256)"
            toolchain = @("$kind-made-up-compiler 1234 $('a' * 64)"); scripts = @("build_ffmpeg.ps1 $('b' * 64)", "build_ffmpeg.sh $('c' * 64)") }
        $dlls = @($ffmpegDlls[$kind].Keys | ForEach-Object { Get-TextFile "bin/$_" $ffmpegDlls[$kind][$_] })
        [ordered]@{ architecture = $kind; pins = $pins; pinsDigest = Get-FFmpegPinsDigest $pins $kind
            dlls = @($dlls | ForEach-Object { [ordered]@{ name = $_.path; bytes = $_.bytes; sha256 = $_.sha256 } }); files = $dlls }
    }
    return [ordered]@{ schema = 1; part = 'ffmpeg'; version = '0.1.0'; builtAt = $BuiltAt; source = [ordered]@{ commit = 'c' * 40; tree = 'd' * 40 }
        sources = @($sources | ForEach-Object { [ordered]@{ archive = $_.path; bytes = $_.bytes; sha256 = $_.sha256 } }); builds = @($builds); reproduces = @($Reproduces) }
}
function New-ShippingZip([string] $Zip, [string] $Kind) {
    $folder = Join-Path $work "zip-$([guid]::NewGuid().ToString('N'))/qKVM-Desktop-0.1.0-windows-$Kind"
    New-Item -ItemType Directory -Force -Path $folder | Out-Null
    $inside = [ordered]@{ 'qkvm-desktop.exe' = "made-up $Kind program" }
    foreach ($name in $ffmpegDlls[$Kind].Keys) { $inside[$name] = $ffmpegDlls[$Kind][$name] }
    foreach ($name in $inside.Keys) { [IO.File]::WriteAllText((Join-Path $folder $name), $inside[$name]) }
    [ordered]@{ product = 'qKVM'; version = '0.1.0'; architecture = $Kind; files = @($inside.Keys | ForEach-Object { Get-TextFile $_ $inside[$_] }) } |
        ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $folder 'package-manifest.json') -Encoding utf8
    [IO.Compression.ZipFile]::CreateFromDirectory($folder, $Zip, [IO.Compression.CompressionLevel]::Optimal, $true)
    return Get-Sha256 (Join-Path $folder 'package-manifest.json')
}
Add-Type -AssemblyName System.IO.Compression.FileSystem
function New-Published([string] $Name, [scriptblock] $Change = {}, [switch] $Shipping) {
    $case = Join-Path $work $Name
    $run = (New-Item -ItemType Directory -Path "$case/run" -Force).FullName
    $files = (New-Item -ItemType Directory -Path "$case/published" -Force).FullName
    $manifests = [ordered]@{}
    if ($Shipping) { foreach ($kind in 'x64', 'arm64') { $manifests[$kind] = New-ShippingZip (Join-Path $files "qKVM-Desktop-0.1.0-windows-$kind.zip") $kind } }
    foreach ($file in $names | Where-Object { $_ -cne 'SHA256SUMS' -and -not ($Shipping -and $_ -like '*-windows-*.zip') }) { [IO.File]::WriteAllText((Join-Path $files $file), "made-up $file") }
    $sums = (($names | Where-Object { $_ -cne 'SHA256SUMS' } | Sort-Object -CaseSensitive |
        ForEach-Object { "$(Get-Sha256 (Join-Path $files $_))  $_`n" }) -join '')
    [IO.File]::WriteAllBytes("$files/SHA256SUMS", [Text.Encoding]::ASCII.GetBytes($sums))
    [IO.File]::WriteAllBytes("$files/SHA256SUMS.sig", (Sign ([IO.File]::ReadAllBytes("$files/SHA256SUMS"))))
    $zip = Join-Path $files $zipName
    $armZip = Join-Path $files $armZipName
    $record = [ordered]@{ schema = 2; version = '0.1.0'; trial = $false; source = [ordered]@{ commit = 'c' * 40 }
        updates = [ordered]@{ publicKey = $publicKey }
        packages = @(
            [ordered]@{ architecture = 'x64'; archive = $zipName; bytes = (Get-Item $zip).Length; sha256 = Get-Sha256 $zip }
            [ordered]@{ architecture = 'arm64'; archive = $armZipName; bytes = (Get-Item $armZip).Length; sha256 = Get-Sha256 $armZip })
        setup = [ordered]@{ name = $setupName; bytes = (Get-Item (Join-Path $files $setupName)).Length; sha256 = Get-Sha256 (Join-Path $files $setupName) } }
    $records = "$case/ffmpeg-records"
    if ($Shipping) {
        New-Item -ItemType Directory -Force -Path $records | Out-Null
        $first = New-KeptFFmpeg '2026-11-20T10:00:00.0000000Z'
        $second = New-KeptFFmpeg '2026-11-20T11:00:00.0000000Z' @('ffmpeg-0.1.0-first.json (x64)', 'ffmpeg-0.1.0-first.json (arm64)')
        $first | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath "$records/ffmpeg-0.1.0-first.json" -Encoding utf8
        $second | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath "$records/ffmpeg-0.1.0-second.json" -Encoding utf8
        Copy-Item -LiteralPath "$records/ffmpeg-0.1.0-second.json" -Destination (Join-Path $run $FFmpegRecordName)
        $record.source['tree'] = 'd' * 40
        $record['dependencies'] = [ordered]@{ ffmpeg = [ordered]@{ record = $second; recordSha256 = Get-Sha256 (Join-Path $run $FFmpegRecordName) } }
        $record.packages[0]['manifestSha256'] = $manifests['x64']
        $record.packages[1]['manifestSha256'] = $manifests['arm64']
        # (What build_setup.ps1's record, which the build record keeps as setup.made, says of the setup it made and of the
        # packages it was made of, and each kind's beta audit of the run, audit-beta-<kind>.json, of the setup it checked:
        # release_commands.ps1 holds the setup to both, outside review of 0.2.1, 5.7.)
        $setupAsMade = [ordered]@{ name = $setupName; bytes = $record.setup.bytes; sha256 = $record.setup.sha256 }
        $record.setup['made'] = [ordered]@{ setup = $setupAsMade
            packages = @([ordered]@{ architecture = 'x64'; manifestSha256 = $manifests['x64'] }, [ordered]@{ architecture = 'arm64'; manifestSha256 = $manifests['arm64'] }) }
        foreach ($kind in 'x64', 'arm64') {
            [ordered]@{ setup = $setupAsMade } | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $run "audit-beta-$kind.json") -Encoding utf8
        }
        # (And the record of the ARM64 ZIP's start checks, made on Windows on Arm, as release_files.ps1 keeps it with the
        # run: review armp-1 M3; made by the export's tools, which the run's build record names: review r2 of arm and
        # armp, L2.)
        $startTools = [ordered]@{ 'tools/test_package_archive.ps1' = '5' * 64; 'tools/test_package.ps1' = '6' * 64; 'tools/build_common.ps1' = '7' * 64
            'tools/image-protections.json' = '8' * 64 }
        $record['checks'] = [ordered]@{ arm64StartupTools = $startTools }
        [ordered]@{ schema = 1; product = 'qKVM Desktop'; check = 'tools/test_package_archive.ps1'; tools = $startTools; passed = $true; archive = $armZipName
            bytes = $record.packages[1].bytes; sha256 = $record.packages[1].sha256; architecture = 'arm64'; version = '0.1.0'
            windows = [ordered]@{ machine = 'arm64'; process = 'arm64' }; at = '2026-11-22T10:00:00.0000000Z' } |
            ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $run $Arm64StartupName) -Encoding utf8
    }
    $written = [ordered]@{ version = '0.1.0'; commit = 'c' * 40; files = @($names | ForEach-Object {
        [ordered]@{ name = $_; bytes = (Get-Item (Join-Path $files $_)).Length; sha256 = Get-Sha256 (Join-Path $files $_) } }) }
    $now = [DateTime]::UtcNow
    $payload = [ordered]@{ schema = 1; product = 'qkvm-desktop'; platform = 'windows-x64-portable'; channel = 'stable'
        version = '0.1.0'; published = $now.AddHours(-1).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'")
        expires = $now.AddDays(29).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'")
        package = "$host_/$Name/published/$zipName"; bytes = $record.packages[0].bytes; sha256 = $record.packages[0].sha256
        notes = 'made-up notes' }
    $setupPayload = [ordered]@{ schema = 1; product = 'qkvm-desktop'; platform = 'windows-x64-setup'; channel = 'stable'
        version = '0.1.0'; published = $payload.published; expires = $payload.expires
        package = "$host_/$Name/published/$setupName"; bytes = $record.setup.bytes; sha256 = $record.setup.sha256
        notes = 'made-up notes' }
    # (Windows on Arm's two: of the ARM64 ZIP, and of the one setup.)
    $armPayload = [ordered]@{ schema = 1; product = 'qkvm-desktop'; platform = 'windows-arm64-portable'; channel = 'stable'
        version = '0.1.0'; published = $payload.published; expires = $payload.expires
        package = "$host_/$Name/published/$armZipName"; bytes = $record.packages[1].bytes; sha256 = $record.packages[1].sha256
        notes = 'made-up notes' }
    $armSetupPayload = [ordered]@{ schema = 1; product = 'qkvm-desktop'; platform = 'windows-arm64-setup'; channel = 'stable'
        version = '0.1.0'; published = $payload.published; expires = $payload.expires
        package = "$host_/$Name/published/$setupName"; bytes = $record.setup.bytes; sha256 = $record.setup.sha256
        notes = 'made-up notes' }
    $context = [pscustomobject]@{ Name = $Name; Case = $case; Run = $run; Files = $files; Record = $record; Written = $written; Records = $records
        Payload = $payload; FeedKey = $signer; Feed = "$case/stable.json"; Served = "$host_/$Name/published"
        SetupPayload = $setupPayload; SetupFeedKey = $signer; SetupFeed = "$case/stable-setup.json"
        ArmPayload = $armPayload; ArmFeedKey = $signer; ArmFeed = "$case/stable-arm64.json"
        ArmSetupPayload = $armSetupPayload; ArmSetupFeedKey = $signer; ArmSetupFeed = "$case/stable-arm64-setup.json" }
    & $Change $context
    $context.Record | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath "$run/build-record.json" -Encoding utf8
    $context.Written | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath "$run/release-files.json" -Encoding utf8
    Write-Feed $context $context.Feed
    Write-Feed $context $context.SetupFeed -Setup
    Write-Feed $context $context.ArmFeed -Arm
    Write-Feed $context $context.ArmSetupFeed -Arm -Setup
    return $context
}
function Invoke-Line([string[]] $Arguments) {
    $said = & (Get-Process -Id $PID).Path -NoProfile -NonInteractive @Arguments 2>&1
    return [pscustomobject]@{ Ended = $LASTEXITCODE; Said = ($said | ForEach-Object { "$_" }) -join "`n" }
}
function Invoke-Verify($Context, [string[]] $From, [switch] $RequireSignature, [switch] $NoFeed) {
    # (As the owner runs it: pwsh -File, and every place in one -From, a comma between them.)
    $arguments = @('-File', "$PSScriptRoot/verify_release.ps1", '-Run', $Context.Run)
    if ($From.Count) { $arguments += @('-From', ($From -join ',')) }
    if (-not $NoFeed) { $arguments += @('-Feed', $Context.Feed, '-SetupFeed', $Context.SetupFeed, '-Arm64Feed', $Context.ArmFeed, '-Arm64SetupFeed', $Context.ArmSetupFeed) }
    if ($RequireSignature) { $arguments += '-RequireSignature' }
    return Invoke-Line $arguments
}
function Expect-Failure($Context, [string] $Expected, [string] $Message, [string[]] $From = @($Context.Files, $Context.Served), [switch] $RequireSignature) {
    $result = Invoke-Verify $Context $From -RequireSignature:$RequireSignature
    Check ($result.Ended -ne 0 -and $result.Said -match "FAIL: $Expected") "$Message (exit $($result.Ended): $($result.Said))"
}

try {
    $ready = $false
    for ($try = 0; $try -lt 50 -and -not $ready; ++$try) {
        try { $client = [Net.Sockets.TcpClient]::new('127.0.0.1', $port); $client.Dispose(); $ready = $true } catch { Start-Sleep -Milliseconds 100 }
    }
    Check $ready 'the stand-in host answers'

    # --- What was built, as published: in a folder and on a host, both in one -From, and the feed.
    $good = New-Published 'good'
    $result = Invoke-Verify $good @($good.Files, $good.Served) -RequireSignature
    Check ($result.Ended -eq 0 -and $result.Said -match 'What is published is what was built: qKVM Desktop 0\.1\.0, 2 place\(s\) and the four feeds') "what was built passes ($($result.Said))"
    Check ($result.Said -match 'ok: the ZIP Windows on Arm''s feed names is the one built') 'the ARM64 ZIP Windows on Arm''s feed names is fetched and checked'
    Check ($result.Said -match 'ok: the setup Windows on Arm''s installed copies'' feed names is the one built') 'the setup Windows on Arm''s installed copies'' feed names is fetched and checked'
    Check ($result.Said -match 'ok: the arm64 ZIP written is the ZIP built' -and $result.Said -match 'ok: the x64 ZIP written is the ZIP built') 'each kind''s ZIP is checked against the build record'
    Check ($result.Said.Contains("--- $($good.Files)") -and $result.Said.Contains("--- $($good.Served)")) "each place is checked as itself ($($result.Said))"
    Check ($result.Said -match 'ok: the ZIP the feed names is the one built') 'the ZIP the feed names is fetched and checked'
    Check ($result.Said -match 'ok: the setup installed copies'' feed names is the one built') 'the setup installed copies'' feed names is fetched and checked'

    # --- Nothing to check is no pass.
    $result = Invoke-Verify $good @() -NoFeed
    Check ($result.Ended -ne 0 -and $result.Said -match 'no place') "a run with no place to check fails ($($result.Said))"
    $result = Invoke-Verify $good @()
    Check ($result.Ended -ne 0 -and $result.Said -match 'no place') "a run with a feed and no place fails ($($result.Said))"
    $result = Invoke-Verify $good @(',')
    Check ($result.Ended -ne 0 -and $result.Said -match 'empty place') "a -From with nothing in it fails ($($result.Said))"
    $result = Invoke-Verify $good @($good.Files, '')
    Check ($result.Ended -ne 0 -and $result.Said -match 'empty place') "a -From with an empty place in it fails ($($result.Said))"

    # --- Files, lists and signatures that are not what was written (in the folder and on the host alike).
    Expect-Failure (New-Published 'zip' { param($c) [IO.File]::AppendAllText((Join-Path $c.Files $zipName), 'x') }) "$([regex]::Escape($zipName)) is the one written" 'a changed ZIP fails'
    Expect-Failure (New-Published 'sums' { param($c) [IO.File]::AppendAllText((Join-Path $c.Files 'SHA256SUMS'), "0  extra`n") }) 'SHA256SUMS is the one written' 'a changed SHA256SUMS fails'
    Expect-Failure (New-Published 'missing' { param($c) Remove-Item (Join-Path $c.Files 'qKVM-Desktop-0.1.0-source.zip') }) 'qKVM-Desktop-0.1.0-source.zip is the one written' 'a missing file fails'
    Expect-Failure (New-Published 'extra' { param($c) [IO.File]::WriteAllText((Join-Path $c.Files 'qkvm-setup.exe'), 'x') }) 'the folder holds the release files and nothing else' 'a folder with another file fails'
    Expect-Failure (New-Published 'built' { param($c) $c.Record.packages[0].sha256 = '0' * 64 }) 'the x64 ZIP written is the ZIP built' 'a ZIP that is not the one built fails'
    # (Both kinds: Windows on Arm's ZIP as published, and as built.)
    Expect-Failure (New-Published 'arm-zip' { param($c) [IO.File]::AppendAllText((Join-Path $c.Files $armZipName), 'x') }) "$([regex]::Escape($armZipName)) is the one written" 'a changed ARM64 ZIP fails'
    Expect-Failure (New-Published 'arm-built' { param($c) $c.Record.packages[1].sha256 = '0' * 64 }) 'the arm64 ZIP written is the ZIP built' 'an ARM64 ZIP that is not the one built fails'
    Expect-Failure (New-Published 'x64-alone' { param($c) $c.Record.packages = @($c.Record.packages[0]) }) 'the arm64 ZIP written is the ZIP built' 'a run of x64 alone fails'
    Expect-Failure (New-Published 'schema-1' { param($c) $c.Record.schema = 1 }) 'the run is of both kinds of Windows' 'a record of a run before both kinds fails'
    Expect-Failure (New-Published 'arm-missing' { param($c) Remove-Item (Join-Path $c.Files $armZipName) }) "$([regex]::Escape($armZipName)) is the one written" 'a missing ARM64 ZIP fails'
    # The setup, as published: the one written, and the one built.
    Expect-Failure (New-Published 'setup' { param($c) [IO.File]::AppendAllText((Join-Path $c.Files $setupName), 'x') }) "$([regex]::Escape($setupName)) is the one written" 'a changed setup fails'
    Expect-Failure (New-Published 'setup-missing' { param($c) Remove-Item (Join-Path $c.Files $setupName) }) "$([regex]::Escape($setupName)) is the one written" 'a missing setup fails'
    Expect-Failure (New-Published 'setup-built' { param($c) $c.Record.setup.sha256 = '0' * 64 }) 'the setup written is the setup built' 'a setup that is not the one built fails'
    Expect-Failure (New-Published 'setup-unrecorded' { param($c) $c.Record.Remove('setup') }) 'the setup written is the setup built' 'a run that recorded no setup fails'
    Expect-Failure (New-Published 'trial' { param($c) $c.Record.trial = $true }) 'the run is no trial' 'a trial fails'
    Expect-Failure (New-Published 'signature' { param($c) [IO.File]::WriteAllBytes((Join-Path $c.Files 'SHA256SUMS.sig'), (Sign ([IO.File]::ReadAllBytes((Join-Path $c.Files 'SHA256SUMS'))) $other)) }) 'SHA256SUMS.sig is signed by the key the program pins' 'a signature by another key fails'
    $unsigned = New-Published 'unsigned' { param($c) Remove-Item (Join-Path $c.Files 'SHA256SUMS.sig') }
    Expect-Failure $unsigned 'SHA256SUMS.sig is there' 'no signature fails where one is asked for' -RequireSignature
    Check ((Invoke-Verify $unsigned @($unsigned.Files, $unsigned.Served)).Ended -eq 0) 'no signature passes before the owner has signed'
    # (The second place of one -From is checked as well as the first.)
    $second = New-Published 'second' { param($c) New-Item -ItemType Directory -Path "$($c.Case)/mirror" | Out-Null
        foreach ($file in Get-ChildItem -LiteralPath $c.Files) { Copy-Item -LiteralPath $file.FullName -Destination "$($c.Case)/mirror" }
        [IO.File]::AppendAllText("$($c.Case)/mirror/$zipName", 'x') }
    Expect-Failure $second "$([regex]::Escape($zipName)) is the one written" 'a changed ZIP at the second place fails' -From @($second.Served, "$host_/second/mirror")

    # --- Feeds that are not this release's.
    Expect-Failure (New-Published 'feed-key' { param($c) $c.FeedKey = $other }) 'the feed is signed by the key the program pins' 'a feed signed by another key fails'
    Expect-Failure (New-Published 'feed-version' { param($c) $c.Payload.version = '0.1.1' }) 'the feed offers 0.1.0' 'a feed of another version fails'
    Expect-Failure (New-Published 'feed-sha' { param($c) $c.Payload.sha256 = '0' * 64 }) 'the feed names the ZIP built' 'a feed of another ZIP fails'
    Expect-Failure (New-Published 'feed-bytes' { param($c) $c.Payload.bytes = 1 }) 'the feed names the ZIP built' 'a feed of another size fails'
    Expect-Failure (New-Published 'feed-name' { param($c) $c.Payload.package = "$host_/feed-name/published/other.zip" }) 'the feed names' 'a feed naming another file fails'
    Expect-Failure (New-Published 'feed-http' { param($c) $c.Payload.package = "http://download.qkvm.com/desktop/0.1.0/$zipName" }) 'the feed names' 'a feed with an http address fails'
    Expect-Failure (New-Published 'feed-msix' { param($c) $c.Payload.platform = 'windows-x64-msix' }) 'the feed is of qKVM Desktop.s stable portable release' 'a feed of an MSIX fails'
    Expect-Failure (New-Published 'feed-old' { param($c) $c.Payload.published = '2026-01-01T00:00:00Z'; $c.Payload.expires = '2026-01-20T00:00:00Z' }) 'the feed is valid now' 'an expired feed fails'
    Expect-Failure (New-Published 'feed-future' { param($c) $c.Payload.published = [DateTime]::UtcNow.AddDays(2).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'") }) 'the feed is valid now' 'a feed published later than now fails'
    Expect-Failure (New-Published 'feed-long' { param($c) $c.Payload.expires = [DateTime]::UtcNow.AddDays(40).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'") }) 'the feed is valid for no more than 31 days' 'a feed valid for longer than a month fails'
    # The package the feed names is fetched and checked itself: where it is not the ZIP built, or not there, or on a
    # host that is not among the places checked (it is then not fetched at all).
    $elsewhere = New-Published 'feed-elsewhere' { param($c) New-Item -ItemType Directory -Path "$($c.Case)/other" | Out-Null
        # (Of the same size: what tells it apart is its SHA-256.)
        [IO.File]::WriteAllText("$($c.Case)/other/$zipName", "made-up $($zipName.ToUpperInvariant())")
        $c.Payload.package = "$host_/feed-elsewhere/other/$zipName" }
    Expect-Failure $elsewhere 'the ZIP the feed names is the one built' 'a feed naming another ZIP of the same name fails'
    Expect-Failure (New-Published 'feed-gone' { param($c) $c.Payload.package = "$host_/feed-gone/nothing-here/$zipName" }) 'the ZIP the feed names is the one built' 'a feed naming a ZIP that is not there fails'
    # (Another host, here this PC on a port nothing answers on: it is not asked.)
    $unused = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $unused.Start(); $unusedPort = $unused.LocalEndpoint.Port; $unused.Stop()
    $offPlace = New-Published 'feed-off-place' { param($c) $c.Payload.package = "http://127.0.0.1:$unusedPort/desktop/0.1.0/$zipName" }
    $result = Invoke-Verify $offPlace @($offPlace.Served)
    Check ($result.Ended -ne 0 -and $result.Said -match 'FAIL: the feed names .* on a host that is checked' -and $result.Said -notmatch 'the ZIP the feed names is the one built') "a feed naming a host that is not checked fails, and is not asked ($($result.Said))"

    # --- Installed copies' feed (stable-setup.json): signed by the key the program pins, of the setup platform, this
    # version, the setup built, current; and the setup at the address it names is fetched and is the one built.
    Expect-Failure (New-Published 'setup-feed-key' { param($c) $c.SetupFeedKey = $other }) 'installed copies'' feed is signed by the key the program pins' 'a setup feed signed by another key fails'
    Expect-Failure (New-Published 'setup-feed-version' { param($c) $c.SetupPayload.version = '0.1.1' }) 'installed copies'' feed offers 0.1.0' 'a setup feed of another version fails'
    Expect-Failure (New-Published 'setup-feed-sha' { param($c) $c.SetupPayload.sha256 = '0' * 64 }) 'installed copies'' feed names the setup built' 'a setup feed of another setup fails'
    Expect-Failure (New-Published 'setup-feed-bytes' { param($c) $c.SetupPayload.bytes = 1 }) 'installed copies'' feed names the setup built' 'a setup feed of another size fails'
    Expect-Failure (New-Published 'setup-feed-portable' { param($c) $c.SetupPayload.platform = 'windows-x64-portable' }) 'installed copies'' feed is of qKVM Desktop.s stable setup' 'a setup feed of the portable ZIP fails'
    Expect-Failure (New-Published 'setup-feed-name' { param($c) $c.SetupPayload.package = "$host_/setup-feed-name/published/$zipName" }) 'installed copies'' feed names .* at an https address' 'a setup feed naming another file fails'
    Expect-Failure (New-Published 'setup-feed-gone' { param($c) $c.SetupPayload.package = "$host_/setup-feed-gone/nothing-here/$setupName" }) 'the setup installed copies'' feed names is the one built' 'a setup feed naming a setup that is not there fails'
    Expect-Failure (New-Published 'setup-feed-old' { param($c) $c.SetupPayload.published = '2026-01-01T00:00:00Z'; $c.SetupPayload.expires = '2026-01-20T00:00:00Z' }) 'installed copies'' feed is valid now' 'an expired setup feed fails'
    Expect-Failure (New-Published 'setup-feed-long' { param($c) $c.SetupPayload.expires = [DateTime]::UtcNow.AddDays(40).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'") }) 'installed copies'' feed is valid for no more than 31 days' 'a setup feed valid for longer than a month fails'
    $noSetupFeed = New-Published 'setup-feed-missing'
    Remove-Item -LiteralPath $noSetupFeed.SetupFeed
    Expect-Failure $noSetupFeed 'installed copies'' feed could be read' 'a setup feed that is not there fails'
    Expect-Failure (New-Published 'setup-feed-of-arm' { param($c) $c.SetupPayload.platform = 'windows-arm64-setup' }) 'installed copies'' feed is of qKVM Desktop.s stable setup' 'an x64 setup feed of Windows on Arm''s platform fails'
    Expect-Failure (New-Published 'feed-of-arm' { param($c) $c.Payload.platform = 'windows-arm64-portable' }) 'the feed is of qKVM Desktop.s stable portable release' 'an x64 feed of Windows on Arm''s platform fails'

    # --- Windows on Arm's two feeds (stable-arm64.json, stable-arm64-setup.json): the same, of its own platforms, the
    # ARM64 ZIP and the one setup.
    Expect-Failure (New-Published 'arm-feed-key' { param($c) $c.ArmFeedKey = $other }) 'Windows on Arm.s feed is signed by the key the program pins' 'an Arm feed signed by another key fails'
    Expect-Failure (New-Published 'arm-feed-x64' { param($c) $c.ArmPayload.platform = 'windows-x64-portable' }) 'Windows on Arm.s feed is of qKVM Desktop.s stable portable release' 'an Arm feed of x64''s platform fails'
    Expect-Failure (New-Published 'arm-feed-of-x64-zip' { param($c) $c.ArmPayload.bytes = $c.Payload.bytes; $c.ArmPayload.sha256 = $c.Payload.sha256 }) 'Windows on Arm.s feed names the ZIP built' 'an Arm feed naming the x64 ZIP''s bytes fails'
    Expect-Failure (New-Published 'arm-feed-name' { param($c) $c.ArmPayload.package = "$host_/arm-feed-name/published/$zipName" }) 'Windows on Arm.s feed names .* at an https address' 'an Arm feed naming the x64 ZIP fails'
    Expect-Failure (New-Published 'arm-feed-version' { param($c) $c.ArmPayload.version = '0.1.1' }) 'Windows on Arm.s feed offers 0\.1\.0' 'an Arm feed of another version fails'
    Expect-Failure (New-Published 'arm-feed-gone' { param($c) $c.ArmPayload.package = "$host_/arm-feed-gone/nothing-here/$armZipName" }) 'the ZIP Windows on Arm.s feed names is the one built' 'an Arm feed naming a ZIP that is not there fails'
    Expect-Failure (New-Published 'arm-setup-feed-key' { param($c) $c.ArmSetupFeedKey = $other }) 'Windows on Arm.s installed copies'' feed is signed by the key the program pins' 'an Arm setup feed signed by another key fails'
    Expect-Failure (New-Published 'arm-setup-feed-x64' { param($c) $c.ArmSetupPayload.platform = 'windows-x64-setup' }) 'Windows on Arm.s installed copies'' feed is of qKVM Desktop.s stable setup' 'an Arm setup feed of x64''s platform fails'
    Expect-Failure (New-Published 'arm-setup-feed-sha' { param($c) $c.ArmSetupPayload.sha256 = '0' * 64 }) 'Windows on Arm.s installed copies'' feed names the setup built' 'an Arm setup feed of another setup fails'
    Expect-Failure (New-Published 'arm-setup-feed-long' { param($c) $c.ArmSetupPayload.expires = [DateTime]::UtcNow.AddDays(40).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'") }) 'Windows on Arm.s installed copies'' feed is valid for no more than 31 days' 'an Arm setup feed valid for longer than a month fails'

    # --- A redirect, and a place with nothing.
    $moved = New-Published 'moved' { param($c) Remove-Item (Join-Path $c.Files 'SHA256SUMS'); New-Item -ItemType Directory -Path (Join-Path $c.Files 'SHA256SUMS') | Out-Null }
    $result = Invoke-Verify $moved @($moved.Served) -NoFeed
    Check ($result.Ended -ne 0 -and $result.Said -match 'a redirect') "a redirect is refused ($($result.Said))"
    $result = Invoke-Verify $good @("$host_/good/nothing-here") -NoFeed
    Check ($result.Ended -ne 0 -and $result.Said -match 'FAIL: SHA256SUMS is the one written') "a place with nothing fails ($($result.Said))"

    # --- The command release_commands.ps1 prints, run as printed: its places (GitHub's and the direct host's) and its
    # feed swapped for this PC's own, every other word as it is.
    $printed = New-Published 'printed' -Shipping { param($c) New-Item -ItemType Directory -Path "$($c.Case)/mirror" | Out-Null
        foreach ($file in Get-ChildItem -LiteralPath $c.Files) { Copy-Item -LiteralPath $file.FullName -Destination "$($c.Case)/mirror" } }
    $realFeed = "$($printed.Case)/stable-as-published.json"
    Write-Feed $printed $realFeed @{ package = "https://download.qkvm.com/desktop/0.1.0/$zipName" }
    $realSetupFeed = "$($printed.Case)/stable-setup-as-published.json"
    Write-Feed $printed $realSetupFeed @{ package = "https://download.qkvm.com/desktop/0.1.0/$setupName" } -Setup
    $realArmFeed = "$($printed.Case)/stable-arm64-as-published.json"
    Write-Feed $printed $realArmFeed @{ package = "https://download.qkvm.com/desktop/0.1.0/$armZipName" } -Arm
    $realArmSetupFeed = "$($printed.Case)/stable-arm64-setup-as-published.json"
    Write-Feed $printed $realArmSetupFeed @{ package = "https://download.qkvm.com/desktop/0.1.0/$setupName" } -Arm -Setup
    $commands = Invoke-Line @('-File', "$PSScriptRoot/release_commands.ps1", '-Run', $printed.Run, '-Files', $printed.Files, '-Bucket', 'qkvm-downloads', '-Feed', $realFeed, '-SetupFeed', $realSetupFeed,
        '-Arm64Feed', $realArmFeed, '-Arm64SetupFeed', $realArmSetupFeed, '-Records', $printed.Records)
    $checks = @($commands.Said -split "`n" | Where-Object { $_ -like 'pwsh -File tools\verify_release.ps1 *' })
    $line = @($checks | Where-Object { Test-PrintedFeed $_ })
    $draftLine = @($checks | Where-Object { -not (Test-PrintedFeed $_) })
    Check ($commands.Ended -eq 0 -and $checks.Count -eq 2 -and $line.Count -eq 1 -and $draftLine.Count -eq 1) "release_commands.ps1 prints the draft's check and the last one ($($commands.Said))"
    if ($draftLine.Count -eq 1) {
        # The draft's check, run as printed: its folder (made here as gh release download makes it, the release files
        # alone) and the direct host's place, swapped for this PC's own, in the one quoted word it is printed as.
        $draft = Join-Path (Split-Path -Parent (Resolve-Path -LiteralPath $printed.Files).Path) 'draft-v0.1.0'
        # (The word is read as PowerShell reads it, not looked for as printed: a folder with an apostrophe in its name is
        # printed with that apostrophe doubled, and is the same word.)
        $printedWords = @(Get-PrintedWords $draftLine[0])
        $fromAt = [Array]::IndexOf($printedWords, '-From')
        Check ($fromAt -ge 0 -and $fromAt + 1 -lt $printedWords.Count -and
            $printedWords[$fromAt + 1] -ceq "$draft,https://download.qkvm.com/desktop/0.1.0" -and
            $draftLine[0].EndsWith(' -RequireSignature')) "the draft's check names its folder and the direct host in one word (a literal, as release_commands.ps1 says every path), and no feed ($($draftLine[0]))"
        New-Item -ItemType Directory -Path $draft | Out-Null
        foreach ($file in Get-ChildItem -LiteralPath $printed.Files) { Copy-Item -LiteralPath $file.FullName -Destination $draft }
        $asRun = $draftLine[0].Replace('https://download.qkvm.com/desktop/0.1.0', "$host_/printed/mirror")
        $words = @(Get-PrintedWords $asRun)
        Check ($words.Count -gt 1 -and $words[0] -ceq 'pwsh' -and $words[1] -ceq '-File') "the draft's check is run by pwsh -File ($asRun)"
        Push-Location (Split-Path -Parent $PSScriptRoot)
        try { $result = Invoke-Line @($words[1..($words.Count - 1)]) } finally { Pop-Location }
        Check ($result.Ended -eq 0 -and $result.Said -match '2 place\(s\)' -and $result.Said.Contains("--- $draft") -and
            $result.Said.Contains("--- $host_/printed/mirror")) "the draft's check as printed checks the draft's folder and the direct host ($($result.Said))"
        [IO.File]::AppendAllText("$draft/$zipName", 'x')
        Push-Location (Split-Path -Parent $PSScriptRoot)
        try { $result = Invoke-Line @($words[1..($words.Count - 1)]) } finally { Pop-Location }
        Check ($result.Ended -ne 0 -and $result.Said -match "FAIL: $([regex]::Escape($zipName)) is the one written") "the draft's check as printed fails on a file of the draft ($($result.Said))"
    }
    # The same, where the release files are in a folder with an apostrophe in its name (a person's name: O'Brien): the
    # printed word has it doubled, and is read back as the folder it is (the second re-check of the outside review of
    # 0.2.1, r5.6).
    $apostrophe = Join-Path $work "o'brien"
    New-Item -ItemType Directory -Path "$apostrophe/published" | Out-Null
    foreach ($file in Get-ChildItem -LiteralPath $printed.Files) { Copy-Item -LiteralPath $file.FullName -Destination "$apostrophe/published" }
    $quoted = Invoke-Line @('-File', "$PSScriptRoot/release_commands.ps1", '-Run', $printed.Run, '-Files', "$apostrophe/published", '-Bucket', 'qkvm-downloads', '-Feed', $realFeed, '-SetupFeed', $realSetupFeed,
        '-Arm64Feed', $realArmFeed, '-Arm64SetupFeed', $realArmSetupFeed, '-Records', $printed.Records)
    $quotedDraft = @($quoted.Said -split "`n" | Where-Object { $_ -like 'pwsh -File tools\verify_release.ps1 *' -and -not (Test-PrintedFeed $_) })
    Check ($quoted.Ended -eq 0 -and $quotedDraft.Count -eq 1) "release_commands.ps1 prints the draft's check for a folder with an apostrophe in its name ($($quoted.Said))"
    if ($quotedDraft.Count -eq 1) {
        $quotedWords = @(Get-PrintedWords $quotedDraft[0])
        $quotedFrom = [Array]::IndexOf($quotedWords, '-From')
        $quotedFolder = Join-Path (Split-Path -Parent (Resolve-Path -LiteralPath "$apostrophe/published").Path) 'draft-v0.1.0'
        Check ($quotedDraft[0].Contains("o''brien") -and $quotedFrom -ge 0 -and $quotedFrom + 1 -lt $quotedWords.Count -and
            $quotedWords[$quotedFrom + 1] -ceq "$quotedFolder,https://download.qkvm.com/desktop/0.1.0") "the draft's check names a folder with an apostrophe as that folder, the apostrophe doubled in print ($($quotedDraft[0]))"
    }
    # And where the folder's name holds ` -Feed ` (December -Feed builds): the same letters as the parameter, inside the one
    # quoted word of the path, which the draft's check is told apart from the last one by words and not by letters (the
    # third re-check of the outside review of 0.2.1, t5.8: the draft's check was taken for the last one and dropped).
    $optionLike = Join-Path $work 'December -Feed builds'
    New-Item -ItemType Directory -Path "$optionLike/published" | Out-Null
    foreach ($file in Get-ChildItem -LiteralPath $printed.Files) { Copy-Item -LiteralPath $file.FullName -Destination "$optionLike/published" }
    $optioned = Invoke-Line @('-File', "$PSScriptRoot/release_commands.ps1", '-Run', $printed.Run, '-Files', "$optionLike/published", '-Bucket', 'qkvm-downloads', '-Feed', $realFeed, '-SetupFeed', $realSetupFeed,
        '-Arm64Feed', $realArmFeed, '-Arm64SetupFeed', $realArmSetupFeed, '-Records', $printed.Records)
    $optionedChecks = @($optioned.Said -split "`n" | Where-Object { $_ -like 'pwsh -File tools\verify_release.ps1 *' })
    $optionedDraft = @($optionedChecks | Where-Object { -not (Test-PrintedFeed $_) })
    $optionedLast = @($optionedChecks | Where-Object { Test-PrintedFeed $_ })
    Check ($optioned.Ended -eq 0 -and $optionedChecks.Count -eq 2 -and $optionedDraft.Count -eq 1 -and $optionedLast.Count -eq 1) "release_commands.ps1 prints the draft's check and the last one for a folder with ' -Feed ' in its name ($($optioned.Said))"
    if ($optionedDraft.Count -eq 1) {
        $optionedWords = @(Get-PrintedWords $optionedDraft[0])
        $optionedFrom = [Array]::IndexOf($optionedWords, '-From')
        $optionedFolder = Join-Path (Split-Path -Parent (Resolve-Path -LiteralPath "$optionLike/published").Path) 'draft-v0.1.0'
        Check ($optionedFrom -ge 0 -and $optionedFrom + 1 -lt $optionedWords.Count -and
            $optionedWords[$optionedFrom + 1] -ceq "$optionedFolder,https://download.qkvm.com/desktop/0.1.0" -and
            $optionedDraft[0].Contains(' -Feed builds')) "the draft's check names a folder with ' -Feed ' in its name as that folder in one word ($($optionedDraft[0]))"
    }
    if ($line.Count -eq 1) {
        $swaps = [ordered]@{
            'https://github.com/qkvm/qkvm-desktop/releases/download/v0.1.0' = $printed.Served
            'https://download.qkvm.com/desktop/0.1.0' = "$host_/printed/mirror"
            'https://download.qkvm.com/desktop/stable.json' = "$host_/printed/stable.json"
            'https://download.qkvm.com/desktop/stable-setup.json' = "$host_/printed/stable-setup.json"
            'https://download.qkvm.com/desktop/stable-arm64.json' = "$host_/printed/stable-arm64.json"
            'https://download.qkvm.com/desktop/stable-arm64-setup.json' = "$host_/printed/stable-arm64-setup.json"
        }
        $asRun = $line[0]
        foreach ($swap in $swaps.GetEnumerator()) {
            Check (([regex]::Matches($asRun, [regex]::Escape("$($swap.Key)") + '(?=[ ,]|$)')).Count -eq 1) "the printed check names $($swap.Key) once ($asRun)"
            $asRun = [regex]::Replace($asRun, [regex]::Escape("$($swap.Key)") + '(?=[ ,]|$)', $swap.Value.Replace('$', '$$'))
        }
        $words = @(Get-PrintedWords $asRun)
        Check ($words.Count -gt 1 -and $words[0] -ceq 'pwsh' -and $words[1] -ceq '-File') "the check is run by pwsh -File ($asRun)"
        Push-Location (Split-Path -Parent $PSScriptRoot)
        try { $result = Invoke-Line @($words[1..($words.Count - 1)]) } finally { Pop-Location }
        Check ($result.Ended -eq 0 -and $result.Said -match '2 place\(s\) and the four feeds' -and $result.Said.Contains("--- $($printed.Served)") -and
            $result.Said.Contains("--- $host_/printed/mirror")) "the check as printed checks both places and the four feeds ($($result.Said))"
        [IO.File]::AppendAllText("$($printed.Case)/mirror/$zipName", 'x')
        Push-Location (Split-Path -Parent $PSScriptRoot)
        try { $result = Invoke-Line @($words[1..($words.Count - 1)]) } finally { Pop-Location }
        Check ($result.Ended -ne 0 -and $result.Said -match "FAIL: $([regex]::Escape($zipName)) is the one written") "the check as printed fails on its second place ($($result.Said))"
    }
} finally {
    Stop-Process -Id $served.Id -Force -ErrorAction SilentlyContinue
    $served.WaitForExit(5000) | Out-Null
}
$signer.Dispose(); $other.Dispose()

if ($failures) { Write-Host "$failures verify-release check(s) failed."; exit 1 }
Remove-Item -LiteralPath $work -Recurse -Force
Write-Output 'Published-release checks passed: what was built passes, from a folder and from a host, as release_commands.ps1 prints the check; every other file, list, signature, feed, package and redirect fails, and so does nothing to check.'
