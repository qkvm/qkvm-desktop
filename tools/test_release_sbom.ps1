#Requires -Version 7.6
<#
tools/release_sbom.ps1 on made-up release files and a made-up build record: the SBOM names every file of both ZIPs by
its SHA-256 as shipped, each as a file of its part, the versions the record names, every release file by its SHA-256,
and the same input makes the same bytes; a ZIP's file of no part it knows, a submodule it does not know, and a record
without what it reads, are each refused, with nothing made. Every failed check is a "FAIL:" line, and the script then
fails.
#>
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\release_sbom.ps1"
Add-Type -AssemblyName System.IO.Compression.FileSystem

$failures = 0
function Check([bool] $Condition, [string] $Message) {
    if (-not $Condition) { Write-Host "FAIL: $Message"; $script:failures++ }
}
function Get-Sha256Of([byte[]] $Bytes) { [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($Bytes)).ToLowerInvariant() }
$work = Join-Path (Split-Path -Parent $PSScriptRoot) "build/sbom-tests/$([guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Force -Path $work | Out-Null

# A package of each kind, as the release's ZIPs hold them (one folder, the program's files in it).
$package = [ordered]@{
    'qkvm-desktop.exe' = 'the program'; 'qt.conf' = '[Paths]'; 'START-HERE.txt' = 'start'; 'THIRD-PARTY.md' = 'notices'
    'package-manifest.json' = '{}'; 'licenses/AGPL-3.0.txt' = 'AGPL'; 'licenses/qt-sbom/qtbase-6.12.0.spdx.json' = '{}'
    'qml/Qkvm/qmldir' = 'module Qkvm'; 'qml/QtQuick/qtquick2plugin.dll' = 'Qt Quick plugin'; 'qml/QML/qmldir' = 'module QML'
    'Qt6Core.dll' = 'Qt Core'; 'plugins/platforms/qwindows.dll' = 'platform plugin'; 'avcodec-63.dll' = 'avcodec'
    'avutil-61.dll' = 'avutil'; 'datachannel.dll' = 'datachannel'; 'vcruntime140.dll' = 'C runtime'; 'msvcp140_1.dll' = 'C++ runtime'
}
function New-Zip([string] $Path, [string] $Top, [Collections.IDictionary] $Files) {
    $archive = [IO.Compression.ZipFile]::Open($Path, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($name in $Files.Keys) {
            $entry = $archive.CreateEntry("$Top/$name")
            $stream = $entry.Open()
            try { $bytes = [Text.Encoding]::UTF8.GetBytes([string] $Files[$name]); $stream.Write($bytes, 0, $bytes.Length) } finally { $stream.Dispose() }
        }
    } finally { $archive.Dispose() }
}
function New-Files([string] $Name, [Collections.IDictionary] $X64 = $package, [Collections.IDictionary] $Arm64 = $package) {
    $folder = Join-Path $work $Name
    New-Item -ItemType Directory -Force -Path $folder | Out-Null
    $files = [ordered]@{}
    foreach ($kind in 'x64', 'arm64') {
        $zip = "qKVM-Desktop-0.4.0-windows-$kind.zip"
        New-Zip (Join-Path $folder $zip) "qKVM-Desktop-0.4.0-windows-$kind" $(if ($kind -ceq 'x64') { $X64 } else { $Arm64 })
        $files[$zip] = Join-Path $folder $zip
    }
    foreach ($other in 'qKVM-Desktop-0.4.0-windows-setup.exe', 'qKVM-Desktop-0.4.0-source.zip', 'qKVM-Desktop-0.4.0-third-party-sources.zip') {
        [IO.File]::WriteAllText((Join-Path $folder $other), "made-up $other")
        $files[$other] = Join-Path $folder $other
    }
    return $files
}
# The build record as build_release.ps1 writes it, of what the SBOM reads.
function New-Record {
    [pscustomobject]@{
        tools = [pscustomobject]@{ x64 = [pscustomobject]@{ vcRedist = '14.44.35112' }; arm64 = [pscustomobject]@{ vcRedist = '14.44.35112' } }
        dependencies = [pscustomobject]@{
            qt = @([pscustomobject]@{ archive = '6.12.0-0-202609280346qtbase-Windows-X86_64.7z' }, [pscustomobject]@{ archive = '6.12.0-0-202609280346qtsvg-Windows-ARM64.7z' })
            ffmpeg = [pscustomobject]@{ record = [pscustomobject]@{
                sources = @([pscustomobject]@{ archive = 'ffmpeg-9.0.2.tar.xz'; sha256 = 'a' * 64 }, [pscustomobject]@{ archive = 'zlib-1.3.2.tar.gz'; sha256 = 'b' * 64 })
                builds = @(
                    [pscustomobject]@{ architecture = 'x64'; pins = [pscustomobject]@{ toolchain = @("gcc-mingw-w64-x86-64-win32_13.2.0-6ubuntu1+26.1_amd64.deb 1 $('1' * 64)", "mingw-w64-x86-64-dev_11.0.1-3build1_all.deb 1 $('2' * 64)", "make_4.3-4.1build2_amd64.deb 1 $('3' * 64)") } }
                    [pscustomobject]@{ architecture = 'arm64'; pins = [pscustomobject]@{ toolchain = @("llvm-mingw-20261104-msvcrt-ubuntu-22.04-x86_64.tar.xz 1 $('4' * 64)") } }) } }
            webrtc = [pscustomobject]@{ libdatachannel = 'c' * 40; mbedtls = 'd' * 64
                submodules = @("-$('e' * 40) deps/json", "$('1' * 40) deps/libjuice (v1)", "$('2' * 40) deps/libsrtp (v2)", "$('3' * 40) deps/plog (v3)", "$('4' * 40) deps/usrsctp (v4)") }
            inno = [pscustomobject]@{ version = '6.7.4' }
        }
    }
}
function Invoke-Sbom($Files, $Record) {
    New-ReleaseSbom -Version '0.4.0' -Commit ('f' * 40) -Record $Record -Files $Files -MbedTls 'mbedtls-3.6.7.tar.bz2'
}
function Expect-Refused([scriptblock] $Action, [string] $Words, [string] $Message) {
    try { $null = & $Action; Check $false "$Message (an SBOM was made)" }
    catch { Check ($_.Exception.Message -match "\ANo SBOM was made: .*$Words") "$Message (refused otherwise: $($_.Exception.Message))" }
}

# --- A release's SBOM.
$files = New-Files 'good'
$text = Invoke-Sbom $files (New-Record)
$again = Invoke-Sbom $files (New-Record)
Check ($text -ceq $again) 'the same input makes the same bytes'
Check ($text -cnotmatch "`r" -and $text.EndsWith("`n") -and $text -cnotmatch '[^\x00-\x7f]') 'ASCII alone, with line feeds'
$sbom = $text | ConvertFrom-Json
Check ($sbom.bomFormat -ceq 'CycloneDX' -and $sbom.specVersion -ceq '1.5' -and $sbom.version -eq 1) 'a CycloneDX 1.5 document'
# (Of CycloneDX 1.5's words alone: its external reference types as its schema, bom-1.5.schema.json, lists them; a
# source archive is a "distribution" there, "source-distribution" being 1.6's. The outside review of 0.4.0's SBOM, F7.)
$types15 = @('vcs', 'issue-tracker', 'website', 'advisories', 'bom', 'mailing-list', 'social', 'chat', 'documentation', 'support',
    'distribution', 'distribution-intake', 'license', 'build-meta', 'build-system', 'release-notes', 'security-contact', 'model-card',
    'log', 'configuration', 'evidence', 'formulation', 'attestation', 'threat-model', 'adversary-model', 'risk-assessment',
    'vulnerability-assertion', 'exploitability-statement', 'pentest-report', 'static-analysis-report', 'dynamic-analysis-report',
    'runtime-analysis-report', 'component-analysis-report', 'maturity-report', 'certification-report', 'codified-infrastructure',
    'quality-metrics', 'poam', 'other')
$used = @(@($sbom.metadata.component) + @($sbom.components) | Where-Object { $_.PSObject.Properties['externalReferences'] } | ForEach-Object { $_.externalReferences } | ForEach-Object { $_.type })
$other = @($used | Where-Object { $types15 -cnotcontains $_ } | Sort-Object -Unique)
Check ($used.Count -gt 0 -and $other.Count -eq 0) "every external reference of a type CycloneDX 1.5 has ($($other -join ', '))"
$sourceZip = @($sbom.metadata.component.externalReferences | Where-Object url -clike '*/qKVM-Desktop-0.4.0-source.zip')
Check ($sourceZip.Count -eq 1 -and $sourceZip[0].type -ceq 'distribution' -and $sourceZip[0].comment -ceq 'source archive') 'the program''s source archive is a distribution said to be its source'
# (The same bytes under any culture: a file's place among the rest by ordinal order, not the PC's; Danish puts "aa"
# after "z". F14 there.)
$cultured = [ordered]@{}; foreach ($key in $package.Keys) { $cultured[$key] = $package[$key] }
# (Put in the ZIPs last first: their order there is no order of names.)
$cultured['licenses/zz-last.txt'] = 'z'; $cultured['licenses/aa-first.txt'] = 'a'
$cultureFiles = New-Files 'cultures' -X64 $cultured -Arm64 $cultured
$culture = [Globalization.CultureInfo]::CurrentCulture
try {
    [Globalization.CultureInfo]::CurrentCulture = 'en-US'
    $english = Invoke-Sbom $cultureFiles (New-Record)
    [Globalization.CultureInfo]::CurrentCulture = 'da-DK'
    $danish = Invoke-Sbom $cultureFiles (New-Record)
} finally { [Globalization.CultureInfo]::CurrentCulture = $culture }
Check ($english -ceq $danish) 'the same input makes the same bytes under English and Danish ways of sorting'
$order = @(($english | ConvertFrom-Json).metadata.component.components | ForEach-Object name | Where-Object { $_ -clike 'x64/licenses/*' })
Check (($order -join '|') -ceq 'x64/licenses/AGPL-3.0.txt|x64/licenses/aa-first.txt|x64/licenses/zz-last.txt') "its files in ordinal order ($($order -join ', '))"
Check ($sbom.serialNumber -cmatch '\Aurn:uuid:[0-9a-f]{8}-[0-9a-f]{4}-5[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}\z') "its serial number a name-based UUID ($($sbom.serialNumber))"
Check ((Get-NameUuid 'https://qkvm.com/') -ceq 'fac468c9-46f8-59d5-90a8-bf617da3df2a') 'that UUID is RFC 4122''s version 5, as Python''s uuid5 makes it'
$subject = $sbom.metadata.component
Check ($subject.name -ceq 'qKVM Desktop' -and $subject.version -ceq '0.4.0' -and $subject.licenses[0].expression -ceq 'AGPL-3.0-only' -and
    @($subject.properties | Where-Object { $_.name -ceq 'qkvm:commit' -and $_.value -ceq ('f' * 40) }).Count -eq 1) 'the program is its subject, with its version, licence and commit'
foreach ($name in $files.Keys) {
    $reference = @($subject.externalReferences | Where-Object url -ceq "https://github.com/qkvm/qkvm-desktop/releases/download/v0.4.0/$name")
    Check ($reference.Count -eq 1 -and $reference[0].hashes[0].alg -ceq 'SHA-256' -and $reference[0].hashes[0].content -ceq (Get-Sha256Of ([IO.File]::ReadAllBytes($files[$name])))) "$name is named by its address and SHA-256"
}
# Every file of both ZIPs once, of its part, by its SHA-256 as shipped.
$owners = [ordered]@{
    'qkvm-desktop.exe' = 'qKVM Desktop'; 'qt.conf' = 'qKVM Desktop'; 'START-HERE.txt' = 'qKVM Desktop'; 'THIRD-PARTY.md' = 'qKVM Desktop'
    'package-manifest.json' = 'qKVM Desktop'; 'licenses/AGPL-3.0.txt' = 'qKVM Desktop'; 'qml/Qkvm/qmldir' = 'qKVM Desktop'
    'licenses/qt-sbom/qtbase-6.12.0.spdx.json' = 'Qt'; 'qml/QtQuick/qtquick2plugin.dll' = 'Qt'; 'qml/QML/qmldir' = 'Qt'; 'Qt6Core.dll' = 'Qt'
    'plugins/platforms/qwindows.dll' = 'Qt'; 'avcodec-63.dll' = 'FFmpeg'; 'avutil-61.dll' = 'FFmpeg'; 'datachannel.dll' = 'libdatachannel'
    'vcruntime140.dll' = 'Microsoft Visual C++ runtime'; 'msvcp140_1.dll' = 'Microsoft Visual C++ runtime'
}
$all = @($subject) + @($sbom.components)
$listed = @($all | ForEach-Object { $owner = $_.name; if ($_.PSObject.Properties['components']) { $_.components | ForEach-Object { [pscustomobject]@{ Owner = $owner; File = $_ } } } })
Check ($listed.Count -eq 2 * $owners.Count) "every file of both ZIPs once ($($listed.Count) named, $(2 * $owners.Count) shipped)"
foreach ($kind in 'x64', 'arm64') {
    foreach ($path in $owners.Keys) {
        $found = @($listed | Where-Object { $_.File.name -ceq "$kind/$path" })
        Check ($found.Count -eq 1 -and $found[0].Owner -ceq $owners[$path] -and $found[0].File.type -ceq 'file' -and
            $found[0].File.hashes[0].content -ceq (Get-Sha256Of ([Text.Encoding]::UTF8.GetBytes($package[$path])))) "$kind/$path is $($owners[$path])'s, by its SHA-256"
    }
}
# The versions the build record names.
function Get-Part([string] $Ref) { @($sbom.components | Where-Object { $_.'bom-ref' -ceq $Ref }) }
foreach ($want in @(@('qt', '6.12.0', 'LGPL-3.0-only'), @('ffmpeg', '9.0.2', 'LGPL-3.0-or-later'), @('zlib', '1.3.2', 'Zlib'),
    @('libdatachannel', ('c' * 40), 'MPL-2.0'), @('libjuice', ('1' * 40), 'MPL-2.0'), @('libsrtp', ('2' * 40), 'BSD-3-Clause'),
    @('plog', ('3' * 40), 'MIT'), @('usrsctp', ('4' * 40), 'BSD-3-Clause'), @('mbedtls', '3.6.7', $null), @('mingw-w64-runtime-x64', '11.0.1-3build1', $null),
    @('libgcc-x64', '13.2.0-6ubuntu1+26.1', $null), @('mingw-w64-runtime-arm64', '15.0.0', $null), @('compiler-rt-arm64', '23.1.5', $null),
    @('msvc-runtime', '14.44.35112', $null), @('inno-setup', '6.7.4', $null), @('cldr', '43', $null))) {
    $found = Get-Part $want[0]
    $licence = if ($found.Count -eq 1) { $found[0].licenses[0] } else { $null }
    Check ($found.Count -eq 1 -and $found[0].version -ceq $want[1] -and ($null -eq $want[2] -or ($licence.PSObject.Properties['license'] -and $licence.license.id -ceq $want[2]))) "$($want[0]) at $($want[1]) ($($found | ConvertTo-Json -Depth 8 -Compress))"
}
Check (@(Get-Part 'json').Count -eq 0) 'a submodule the build did not check out is no part'
# Each part at its own version, by its own identifier, and the toolchain that carried it as a property; one whose
# version is not recorded has none, and says so (the outside review of 0.4.0's SBOM, F11).
$runtime = (Get-Part 'mingw-w64-runtime-arm64')[0]; $builtins = (Get-Part 'compiler-rt-arm64')[0]
Check ($runtime.purl -ceq 'pkg:generic/mingw-w64@15.0.0' -and $builtins.purl -ceq 'pkg:github/llvm/llvm-project@llvmorg-23.1.5' -and
    @(@($runtime.properties) + @($builtins.properties) | Where-Object { $_.name -ceq 'qkvm:built-by' -and $_.value -clike 'llvm-mingw 20261104 *' }).Count -eq 2) "the ARM64 runtime and builtins by their own identifiers, llvm-mingw as what built them ($($runtime.purl), $($builtins.purl))"
foreach ($ref in 'feather', 'pascal-script') {
    $found = (Get-Part $ref)[0]
    Check (-not $found.PSObject.Properties['version'] -and @($found.properties | Where-Object { $_.name -ceq 'qkvm:version' -and $_.value -clike 'none recorded*' }).Count -eq 1) "$ref says it has no version recorded ($($found | ConvertTo-Json -Depth 4 -Compress))"
}
Check ((Get-Part 'ffmpeg')[0].externalReferences[0].hashes[0].content -ceq ('a' * 64)) 'FFmpeg''s source by the SHA-256 the record names'
$refs = @($subject.'bom-ref') + @($sbom.components | ForEach-Object { $_.'bom-ref' })
$dangling = @($sbom.dependencies | ForEach-Object { @($_.ref) + @($_.dependsOn) } | Where-Object { $refs -cnotcontains $_ })
Check ($dangling.Count -eq 0 -and @($refs | Sort-Object -Unique).Count -eq $refs.Count) "every dependency names a part, and no two parts one name ($($dangling -join ', '))"

# --- Refused, with nothing made.
$stray = [ordered]@{}; foreach ($key in $package.Keys) { $stray[$key] = $package[$key] }; $stray['helper.dll'] = 'who knows'
Expect-Refused { Invoke-Sbom (New-Files 'stray' -Arm64 $stray) (New-Record) } 'arm64/helper\.dll is of no part the SBOM knows' 'a file of no known part is refused'
$qml = [ordered]@{}; foreach ($key in $package.Keys) { $qml[$key] = $package[$key] }; $qml['qml/Other/plugin.dll'] = 'another module'
Expect-Refused { Invoke-Sbom (New-Files 'qml' -X64 $qml) (New-Record) } 'x64/qml/Other/plugin\.dll is of no part' 'a QML module of no known part is refused'
$record = New-Record; $record.dependencies.webrtc.submodules += "$('5' * 40) deps/libnew (v5)"
Expect-Refused { Invoke-Sbom $files $record } 'checked out deps/libnew, a part of datachannel\.dll the SBOM does not know' 'a submodule it does not know is refused'
$record = New-Record; $record.dependencies.webrtc.submodules += "$('3' * 40) deps/plog (v3)"
Expect-Refused { Invoke-Sbom $files $record } 'names the submodule deps/plog more than once' 'a submodule named twice is refused (F9 of the outside review of 0.4.0''s SBOM)'
$record = New-Record; $record.dependencies.ffmpeg.record.builds[1].pins.toolchain = @("llvm-mingw-20270101-msvcrt-ubuntu-22.04-x86_64.tar.xz 1 $('4' * 64)")
Expect-Refused { Invoke-Sbom $files $record } 'llvm-mingw 20270101 is not known here' 'an llvm-mingw whose runtime and LLVM are not known is refused'
$record = New-Record; $record.dependencies.qt += [pscustomobject]@{ archive = '6.12.1-0-202610010000qtbase-Windows-X86_64.7z' }
Expect-Refused { Invoke-Sbom $files $record } 'Qt''s archives of one version' 'Qt of two versions is refused'
$record = New-Record; $record.tools.arm64.vcRedist = ''
Expect-Refused { Invoke-Sbom $files $record } 'Visual C\+\+ runtime its arm64 package took' 'a record without the runtime''s version is refused'
$record = New-Record; $record.dependencies.inno.version = $null
Expect-Refused { Invoke-Sbom $files $record } 'Inno Setup' 'a record without Inno Setup''s version is refused'
$record = New-Record; $record.dependencies.ffmpeg.record.builds[1].pins.toolchain = @()
Expect-Refused { Invoke-Sbom $files $record } 'llvm-mingw its arm64 build' 'a record without the ARM64 toolchain is refused'
$record = New-Record; $record.dependencies.ffmpeg.record.sources = @($record.dependencies.ffmpeg.record.sources[0])
Expect-Refused { Invoke-Sbom $files $record } 'FFmpeg''s and zlib''s archives' 'a record without zlib''s archive is refused'
# Each source archive of the FFmpeg part by a whole SHA-256 (64 hex digits), as Mbed TLS's: one empty, short or not
# hex makes no SBOM (the outside review of 0.4.0, F12).
foreach ($which in 0, 1) {
    foreach ($bad in '', ('a' * 63), ('g' * 64), ('A' * 64), "$('a' * 64) ") {
        $record = New-Record; $record.dependencies.ffmpeg.record.sources[$which].sha256 = $bad
        Expect-Refused { Invoke-Sbom $files $record } 'SHA-256 of (FFmpeg|zlib)''s source archive' "a source archive of the FFmpeg part with the SHA-256 '$bad' is refused"
    }
}
# One Visual C++ runtime for both kinds, as the release builds them from one toolset: two versions would make one part
# of a version that is neither (the outside review of 0.4.0, F5).
$record = New-Record; $record.tools.arm64.vcRedist = '14.44.35207'
Expect-Refused { Invoke-Sbom $files $record } 'Visual C\+\+ runtime of two versions \(x64 14\.44\.35112, arm64 14\.44\.35207\)' 'a record of two Visual C++ runtimes is refused'
# The release tools run on the PowerShell they are tested on, 7.6.10, or a later one, and refuse an older one at their
# start in plain words (#Requires reads a major and a minor version alone; the outside review of 0.4.0, F8 and Q6).
foreach ($older in '7.2.24', '7.5.4', '7.6.9') {
    try { Assert-ReleaseToolHost ([version] $older); Check $false "PowerShell $older is let run the release tools" }
    catch { Check ($_.Exception.Message -match "tested on PowerShell 7\.6\.10 and later; this is PowerShell $([regex]::Escape($older))") "PowerShell $older is refused in plain words ($($_.Exception.Message))" }
}
foreach ($newer in '7.6.10', '7.6.11', '7.7.0', '8.0.0') {
    try { Assert-ReleaseToolHost ([version] $newer) } catch { Check $false "PowerShell $newer is refused ($($_.Exception.Message))" }
}
$noArm = [ordered]@{}; foreach ($key in $files.Keys) { if ($key -cnotlike '*arm64.zip') { $noArm[$key] = $files[$key] } }
Expect-Refused { Invoke-Sbom $noArm (New-Record) } 'windows-arm64\.zip is not among the release files' 'release files without the ARM64 ZIP are refused'

Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
if ($failures) { Write-Host "$failures SBOM check(s) failed."; exit 1 }
Write-Output 'SBOM checks passed: every shipped file of its part by its SHA-256, the versions the record names, and every refusal.'
