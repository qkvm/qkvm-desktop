#Requires -Version 7.6
<#
The SBOM of a release (from 0.4.0): qKVM-Desktop-<version>-sbom.cdx.json, a CycloneDX 1.5 JSON of what the release
ships, made by tools/release_files.ps1 from the run's two ZIPs and its build record, and listed in SHA256SUMS, so that
the owner's signature covers it as it does the rest (the web's way since its 0.4.0: an SBOM per release, signed with
it). Dot-sourced; New-ReleaseSbom returns its text.

The program is the subject (metadata.component): its version, licence, commit, and each release file of it (both ZIPs,
the setup, the program's source and the third-party sources) by its address and SHA-256. Every file in each ZIP is a
file of one part, by the rules below (the first that matches), with its SHA-256 as shipped: Qt, FFmpeg, libdatachannel,
the Visual C++ runtime, or the program's own (its program, its QML module's description, its notices). A file no rule
claims stops it: nothing is released with a file the SBOM cannot say whose it is. What is inside a file is a part of its
own, with no file: zlib, the MinGW-w64 runtime and libgcc (compiler-rt's builtins and llvm-mingw's runtime for ARM64)
inside FFmpeg's DLLs; libjuice, libsrtp, usrsctp, plog and Mbed TLS inside datachannel.dll; the Feather icons and
Unicode CLDR's keyboard data inside the program; Inno Setup and what it carries inside the setup. The versions are the
build record's, as the run built them: Qt's of its archives, FFmpeg's and zlib's of the FFmpeg part's sources, the
toolchains' of its pins (for ARM64, the MinGW-w64 runtime's and LLVM's that the pinned llvm-mingw carries, from the
table below), libdatachannel's and each submodule's commits, the Visual C++ runtime's of each kind's tools, Inno
Setup's. The Feather icons and Pascal Script have none recorded, and say so. A submodule the build checked out that is
not known here stops it too, as does one named twice, an llvm-mingw not in the table, a Visual C++ runtime of two
versions, and a record without what is asked of it (FFmpeg's and zlib's archives each by a whole SHA-256).
THIRD-PARTY.md says the same in words; the parts and licences here follow it. The same input makes the same bytes, under
any culture (its serial number is made of its content), and only CycloneDX 1.5's own fields and words are used.
#>

Set-StrictMode -Version Latest

# The release tools are tested on PowerShell 7.6.10, and run on that or a later one alone: an older one is refused at
# their start, in plain words, as #Requires reads a major and a minor version alone (the outside review of 0.4.0, F8 and
# Q6). Dot-sourced by tools/release_files.ps1 before it does anything.
function Assert-ReleaseToolHost([Version] $Running = [Version]::new($PSVersionTable.PSVersion.Major, $PSVersionTable.PSVersion.Minor, $PSVersionTable.PSVersion.Patch)) {
    $tested = [Version] '7.6.10'
    if ($Running -lt $tested) {
        throw "The release tools are tested on PowerShell $tested and later; this is PowerShell ${Running}: run them with PowerShell $tested or later."
    }
}
Assert-ReleaseToolHost

function Get-SbomName([Parameter(Mandatory)] [string] $Version) { "qKVM-Desktop-$Version-sbom.cdx.json" }

# A version 5 UUID (RFC 4122, SHA-1) of $Name in the URL namespace, as Python's uuid.uuid5(NAMESPACE_URL, name).
function Get-NameUuid([string] $Name) {
    $space = [byte[]] @(0x6b, 0xa7, 0xb8, 0x11, 0x9d, 0xad, 0x11, 0xd1, 0x80, 0xb4, 0x00, 0xc0, 0x4f, 0xd4, 0x30, 0xc8)
    $hash = [Security.Cryptography.SHA1]::HashData([byte[]] ($space + [Text.Encoding]::UTF8.GetBytes($Name)))
    $hash[6] = ($hash[6] -band 0x0f) -bor 0x50
    $hash[8] = ($hash[8] -band 0x3f) -bor 0x80
    $hex = [Convert]::ToHexString($hash, 0, 16).ToLowerInvariant()
    return "$($hex.Substring(0, 8))-$($hex.Substring(8, 4))-$($hex.Substring(12, 4))-$($hex.Substring(16, 4))-$($hex.Substring(20, 12))"
}

function New-ReleaseSbom {
    param(
        [Parameter(Mandatory)] [string] $Version,
        [Parameter(Mandatory)] [string] $Commit,
        # The run's build record (build-record.json, as read).
        [Parameter(Mandatory)] $Record,
        # Each release file's path by its name: both ZIPs, the setup, the source and the third-party sources.
        [Parameter(Mandatory)] [Collections.IDictionary] $Files,
        # The Mbed TLS archive the run built datachannel.dll from, by its name (mbedtls-<version>.tar.bz2).
        [Parameter(Mandatory)] [string] $MbedTls
    )
    $refuse = { param([string] $Why) throw "No SBOM was made: $Why" }
    $kinds = @('x64', 'arm64')
    $sha256 = { param([byte[]] $Bytes) [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($Bytes)).ToLowerInvariant() }
    $field = {
        param($Object, [string[]] $Path)
        foreach ($name in $Path) {
            if ($null -eq $Object -or $Object -isnot [pscustomobject] -or -not $Object.PSObject.Properties[$name]) { return $null }
            $Object = $Object.$name
        }
        return $Object
    }
    $download = "https://github.com/qkvm/qkvm-desktop/releases/download/v$Version"

    # --- Versions, from the build record.
    $qtVersions = @(@(& $field $Record @('dependencies', 'qt')) | Where-Object { $null -ne $_ } | ForEach-Object {
        if ([string] $_.archive -cmatch '\A(\d+\.\d+\.\d+)-') { $Matches[1] } else { 'unknown' } } | Sort-Object -Unique)
    if ($qtVersions.Count -ne 1 -or $qtVersions[0] -ceq 'unknown') { & $refuse "the build record does not name Qt's archives of one version ($($qtVersions -join ', '))." }
    $qt = $qtVersions[0]
    $ffmpegRecord = & $field $Record @('dependencies', 'ffmpeg', 'record')
    $sources = @{}
    foreach ($part in @(& $field $ffmpegRecord @('sources'))) {
        if ($null -ne $part -and [string] $part.archive -cmatch '\A(ffmpeg|zlib)-(\d+(?:\.\d+)+)\.tar\.\w+\z') { $sources[$Matches[1]] = [pscustomobject]@{ Version = $Matches[2]; Archive = [string] $part.archive; Sha256 = [string] $part.sha256 } }
    }
    if (-not $sources.ContainsKey('ffmpeg') -or -not $sources.ContainsKey('zlib')) { & $refuse 'the FFmpeg part''s record does not name FFmpeg''s and zlib''s archives.' }
    # (Each by a whole SHA-256, as Mbed TLS's below: the outside review of 0.4.0, F12.)
    foreach ($name in 'ffmpeg', 'zlib') {
        if ($sources[$name].Sha256 -cnotmatch '\A[0-9a-f]{64}\z') { & $refuse "the FFmpeg part's record does not name the SHA-256 of $(@{ ffmpeg = 'FFmpeg'; zlib = 'zlib' }[$name])'s source archive." }
    }
    $toolchain = @{}
    foreach ($kind in $kinds) {
        $built = @(@(& $field $ffmpegRecord @('builds')) | Where-Object { $null -ne $_ -and [string] $_.architecture -ceq $kind })
        if ($built.Count -ne 1) { & $refuse "the FFmpeg part's record does not name its $kind build once." }
        $toolchain[$kind] = @(@(& $field $built[0] @('pins', 'toolchain')) | ForEach-Object { ([string] $_ -split ' ')[0] })
    }
    $pinned = { param([string] $Kind, [string] $Pattern, [string] $What)
        $found = @($toolchain[$Kind] | Where-Object { $_ -cmatch $Pattern } | ForEach-Object { if ($_ -cmatch $Pattern) { $Matches[1] } })
        if ($found.Count -ne 1) { & $refuse "the FFmpeg part's record does not name the $What its $Kind build was made with." }
        $found[0]
    }
    $mingw = & $pinned 'x64' '\Amingw-w64-x86-64-dev_([^_]+)_all\.deb\z' 'MinGW-w64 runtime'
    $gcc = & $pinned 'x64' '\Agcc-mingw-w64-x86-64-win32_([^_]+)_amd64\.deb\z' 'GCC'
    $llvmMingw = & $pinned 'arm64' '\Allvm-mingw-(\d+)-[^ ]*\.tar\.xz\z' 'llvm-mingw'
    # What each llvm-mingw release carries for ARM64, as its release names them (THIRD-PARTY.md says the same): the
    # MinGW-w64 runtime it builds, and the LLVM of its compiler-rt builtins. Each part at its own version, the toolchain
    # that carried it a property (the outside review of 0.4.0's SBOM, F11).
    $carried = @{
        '20261104' = @{ mingw = '15.0.0'; llvm = '23.1.5' }
    }
    if (-not $carried.ContainsKey($llvmMingw)) { & $refuse "llvm-mingw $llvmMingw is not known here: say which MinGW-w64 and LLVM it carries in tools/release_sbom.ps1, and in THIRD-PARTY.md." }
    $redist = [ordered]@{}
    foreach ($kind in $kinds) {
        $said = [string] (& $field $Record @('tools', $kind, 'vcRedist'))
        if ($said -cnotmatch '\A\d+(\.\d+)+\z') { & $refuse "the build record does not name the Visual C++ runtime its $kind package took." }
        $redist[$kind] = $said
    }
    # (One runtime for both kinds, as the release builds them with one toolset: two versions would be one part of a
    # version that is neither. Should that ever change, each version is to be a part of its own, with its files; the
    # outside review of 0.4.0, F5.)
    if ($redist['x64'] -cne $redist['arm64']) { & $refuse "the build record names a Visual C++ runtime of two versions (x64 $($redist['x64']), arm64 $($redist['arm64'])): build both kinds with one toolset." }
    $vc = $redist['x64']
    $inno = [string] (& $field $Record @('dependencies', 'inno', 'version'))
    if ($inno -cnotmatch '\A\d+(\.\d+)+\z') { & $refuse 'the build record does not name the Inno Setup the setup was made with.' }
    $datachannel = [string] (& $field $Record @('dependencies', 'webrtc', 'libdatachannel'))
    if ($datachannel -cnotmatch '\A[0-9a-f]{40}\z') { & $refuse 'the build record does not name libdatachannel''s commit.' }
    $mbedtlsSha = [string] (& $field $Record @('dependencies', 'webrtc', 'mbedtls'))
    $mbedtlsVersion = if ($MbedTls -cmatch '\Ambedtls-(\d+(?:\.\d+)+)\.tar\.bz2\z') { $Matches[1] } else { '' }
    if (-not $mbedtlsVersion -or $mbedtlsSha -cnotmatch '\A[0-9a-f]{64}\z') { & $refuse 'the build record does not name the Mbed TLS archive datachannel.dll was built from.' }
    # libdatachannel's submodules the build checked out, each a part known here, by its commit.
    $known = [ordered]@{
        'deps/libjuice' = @{ name = 'libjuice'; repository = 'paullouisageneau/libjuice'; licence = 'MPL-2.0' }
        'deps/libsrtp' = @{ name = 'libsrtp'; repository = 'cisco/libsrtp'; licence = 'BSD-3-Clause' }
        'deps/usrsctp' = @{ name = 'usrsctp'; repository = 'sctplab/usrsctp'; licence = 'BSD-3-Clause' }
        'deps/plog' = @{ name = 'plog'; repository = 'SergiusTheBest/plog'; licence = 'MIT' }
    }
    $modules = @()
    $once = @{}
    foreach ($line in @(& $field $Record @('dependencies', 'webrtc', 'submodules'))) {
        if ("$line" -cnotmatch '\A([-+U]?)([0-9a-f]{40}) (\S+)') { & $refuse "the build record names a submodule as git does not: $line" }
        $state, $at, $path = $Matches[1], $Matches[2], $Matches[3]
        # (Once each, as git says them: one named twice would be two parts of one name.)
        if ($once.ContainsKey($path)) { & $refuse "the build record names the submodule $path more than once." }
        $once[$path] = $true
        if ($state) { continue }
        if (-not $known.Contains($path)) { & $refuse "the build checked out $path, a part of datachannel.dll the SBOM does not know: say what it is in tools/release_sbom.ps1, and in THIRD-PARTY.md." }
        $modules += [pscustomobject]@{ Path = $path; Commit = $at; Part = $known[$path] }
    }

    # --- The files each ZIP ships, each of the first part whose rule matches its path in the package folder.
    $rules = @(
        @{ part = 'qt'; like = @('Qt6*.dll', 'plugins/*', 'qml/QtQml/*', 'qml/QtQuick/*', 'qml/QML/*', 'licenses/qt-sbom/*') }
        @{ part = 'ffmpeg'; like = @('avcodec-*.dll', 'avutil-*.dll') }
        @{ part = 'libdatachannel'; like = @('datachannel.dll') }
        @{ part = 'msvc'; like = @('concrt140.dll', 'msvcp140.dll', 'msvcp140_*.dll', 'vccorlib140.dll', 'vcruntime140.dll', 'vcruntime140_*.dll') }
        @{ part = 'qkvm'; like = @('qkvm-desktop.exe', 'qml/Qkvm/*', 'qt.conf', 'START-HERE.txt', 'THIRD-PARTY.md', 'package-manifest.json', 'licenses/*') }
    )
    $shipped = @{}
    foreach ($rule in $rules) { $shipped[$rule.part] = [Collections.Generic.List[object]]::new() }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    foreach ($kind in $kinds) {
        $zipName = "qKVM-Desktop-$Version-windows-$kind.zip"
        if (-not $Files.Contains($zipName)) { & $refuse "$zipName is not among the release files given." }
        $top = "qKVM-Desktop-$Version-windows-$kind/"
        $archive = [IO.Compression.ZipFile]::OpenRead($Files[$zipName])
        try {
            # (In ordinal order, the same under every culture: Sort-Object's follows the PC's.)
            $entries = [Collections.Generic.List[object]]::new($archive.Entries)
            $entries.Sort([Comparison[object]] { param($one, $other) [string]::CompareOrdinal($one.FullName, $other.FullName) })
            foreach ($entry in $entries) {
                if ($entry.FullName.EndsWith('/')) { continue }
                if (-not $entry.FullName.StartsWith($top, [StringComparison]::Ordinal)) { & $refuse "$zipName holds $($entry.FullName), outside its folder." }
                $path = $entry.FullName.Substring($top.Length)
                $rule = @($rules | Where-Object { $r = $_; @($r.like | Where-Object { $path -clike $_ }).Count } | Select-Object -First 1)
                if (-not $rule.Count) { & $refuse "$kind/$path is of no part the SBOM knows: say whose it is in tools/release_sbom.ps1, and in THIRD-PARTY.md." }
                # (A stream hashed as .NET 6 can, PowerShell 7.2's: SHA256.HashData of a stream is .NET 7's.)
                $stream = $entry.Open()
                $hasher = [Security.Cryptography.SHA256]::Create()
                try { $hash = [Convert]::ToHexString($hasher.ComputeHash($stream)).ToLowerInvariant() } finally { $hasher.Dispose(); $stream.Dispose() }
                $shipped[$rule[0].part].Add([ordered]@{ type = 'file'; name = "$kind/$path"; hashes = @([ordered]@{ alg = 'SHA-256'; content = $hash }) })
            }
        } finally {
            $archive.Dispose()
        }
    }

    # --- The parts.
    $licence = { param([string] $Id) , @([ordered]@{ license = [ordered]@{ id = $Id } }) }
    $named = { param([string] $Name) , @([ordered]@{ license = [ordered]@{ name = $Name } }) }
    $expression = { param([string] $Text) , @([ordered]@{ expression = $Text }) }
    $property = { param([string] $Name, [string] $Value) [ordered]@{ name = $Name; value = $Value } }
    $hashOf = { param([string] $Hex) , @([ordered]@{ alg = 'SHA-256'; content = $Hex }) }
    # (A source archive: CycloneDX 1.5 has no "source-distribution", which is 1.6's; a "distribution" said to be one.)
    $sourceArchive = { param([string] $Url, [string] $Hex) [ordered]@{ type = 'distribution'; url = $Url; comment = 'source archive'; hashes = (& $hashOf $Hex) } }
    $part = {
        param([string] $Ref, [string] $Name, [string] $At, $Licences, [string] $Purl, $References = @(), $Properties = @(), [string] $Files = '')
        $component = [ordered]@{ type = 'library'; 'bom-ref' = $Ref; name = $Name }
        if ($At) { $component.version = $At }
        $component.licenses = @($Licences)
        if ($Purl) { $component.purl = $Purl }
        if (@($References).Count) { $component.externalReferences = @($References) }
        if (@($Properties).Count) { $component.properties = @($Properties) }
        if ($Files) { $component.components = @($shipped[$Files]) }
        return $component
    }
    $components = @(
        (& $part 'qt' 'Qt' $qt (& $licence 'LGPL-3.0-only') "pkg:generic/qt@$qt" @(
            [ordered]@{ type = 'website'; url = 'https://www.qt.io/' }
            [ordered]@{ type = 'distribution'; url = "https://download.qt.io/archive/qt/$($qt -replace '\.\d+$', '')/$qt/" }) @(
            (& $property 'qkvm:parts' 'Qt''s own SBOMs of its modules, with the parts of other projects inside them: licenses/qt-sbom/ in each package')) 'qt')
        (& $part 'ffmpeg' 'FFmpeg' $sources['ffmpeg'].Version (& $licence 'LGPL-3.0-or-later') "pkg:generic/ffmpeg@$($sources['ffmpeg'].Version)" @(
            (& $sourceArchive "https://ffmpeg.org/releases/$($sources['ffmpeg'].Archive)" $sources['ffmpeg'].Sha256)) @(
            (& $property 'qkvm:built' 'the project''s own build, with --enable-version3, without GPL or non-free parts: the H.264, JPEG and PNG decoders, the H.264 parser, Direct3D 11 decoding')) 'ffmpeg')
        (& $part 'zlib' 'zlib' $sources['zlib'].Version (& $licence 'Zlib') "pkg:generic/zlib@$($sources['zlib'].Version)" @(
            (& $sourceArchive "https://github.com/madler/zlib/releases/download/v$($sources['zlib'].Version)/$($sources['zlib'].Archive)" $sources['zlib'].Sha256)) @(
            (& $property 'qkvm:inside' 'avcodec')))
        (& $part 'mingw-w64-runtime-x64' 'MinGW-w64 runtime' $mingw (& $named 'ZPL-2.1, and the licences of its other parts (licenses/mingw-w64-runtime.txt)') "pkg:deb/ubuntu/mingw-w64-x86-64-dev@$([Uri]::EscapeDataString($mingw))" @() @(
            (& $property 'qkvm:inside' 'avcodec, avutil'), (& $property 'qkvm:targets' 'x64')))
        (& $part 'libgcc-x64' 'libgcc' $gcc (& $expression 'GPL-3.0-or-later WITH GCC-exception-3.1') "pkg:deb/ubuntu/gcc-mingw-w64-x86-64-win32@$([Uri]::EscapeDataString($gcc))" @() @(
            (& $property 'qkvm:inside' 'avcodec, avutil'), (& $property 'qkvm:targets' 'x64')))
        (& $part 'mingw-w64-runtime-arm64' 'MinGW-w64 runtime' $carried[$llvmMingw].mingw (& $named 'ZPL-2.1, and the licences of its other parts (licenses/mingw-w64-runtime.txt)') "pkg:generic/mingw-w64@$($carried[$llvmMingw].mingw)" @() @(
            (& $property 'qkvm:inside' 'avcodec, avutil'), (& $property 'qkvm:targets' 'arm64'), (& $property 'qkvm:built-by' "llvm-mingw $llvmMingw (pkg:github/mstorsjo/llvm-mingw@$llvmMingw)")))
        (& $part 'compiler-rt-arm64' 'LLVM compiler-rt builtins' $carried[$llvmMingw].llvm (& $expression 'Apache-2.0 WITH LLVM-exception') "pkg:github/llvm/llvm-project@llvmorg-$($carried[$llvmMingw].llvm)" @() @(
            (& $property 'qkvm:inside' 'avcodec, avutil'), (& $property 'qkvm:targets' 'arm64'), (& $property 'qkvm:built-by' "llvm-mingw $llvmMingw (pkg:github/mstorsjo/llvm-mingw@$llvmMingw)")))
        (& $part 'libdatachannel' 'libdatachannel' $datachannel (& $licence 'MPL-2.0') "pkg:github/paullouisageneau/libdatachannel@$datachannel" @() @() 'libdatachannel')
    )
    foreach ($module in $modules) {
        $components += & $part $module.Part.name $module.Part.name $module.Commit (& $licence $module.Part.licence) "pkg:github/$($module.Part.repository)@$($module.Commit)" @() @(
            (& $property 'qkvm:inside' 'datachannel.dll'))
    }
    $components += @(
        (& $part 'mbedtls' 'Mbed TLS' $mbedtlsVersion (& $expression 'Apache-2.0 OR GPL-2.0-or-later') "pkg:generic/mbedtls@$mbedtlsVersion" @(
            (& $sourceArchive "https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-$mbedtlsVersion/$MbedTls" $mbedtlsSha)) @(
            (& $property 'qkvm:inside' 'datachannel.dll'), (& $property 'qkvm:licence-chosen' 'Apache-2.0')))
        (& $part 'msvc-runtime' 'Microsoft Visual C++ runtime' $vc (& $named 'Microsoft Visual C++ redistributable software terms') '' @(
            [ordered]@{ type = 'website'; url = 'https://learn.microsoft.com/en-us/visualstudio/releases/2022/redistribution' }) @() 'msvc')
        (& $part 'feather' 'Feather icons' '' (& $licence 'MIT') 'pkg:github/feathericons/feather' @() @(
            (& $property 'qkvm:inside' 'qkvm-desktop.exe, as the web page has them'),
            (& $property 'qkvm:version' 'none recorded: the icons as the web page has them, which names no version of the set')))
        (& $part 'cldr' 'Unicode CLDR keyboard data' '43' (& $named 'Unicode License (licenses/Unicode-CLDR.txt)') 'pkg:github/unicode-org/cldr@release-43' @() @(
            (& $property 'qkvm:inside' 'qkvm-desktop.exe')))
        (& $part 'inno-setup' 'Inno Setup' $inno (& $named 'Inno Setup License (licenses/Inno-Setup-license.txt)') "pkg:github/jrsoftware/issrc@is-$($inno -replace '\.', '_')" @() @(
            (& $property 'qkvm:inside' "qKVM-Desktop-$Version-windows-setup.exe, and the unins000.exe it leaves; with zlib's decompressor and the LZMA SDK's (public domain)")))
        (& $part 'pascal-script' 'RemObjects Pascal Script' '' (& $named 'RemObjects Pascal Script licence (licenses/RemObjects-Pascal-Script-license.md)') 'pkg:github/remobjects/pascalscript' @() @(
            (& $property 'qkvm:inside' 'the setup and its uninstaller'), (& $property 'qkvm:version' "none recorded: as Inno Setup $inno carries it")))
    )

    # --- The program, the subject, with each release file of it.
    $references = @(
        [ordered]@{ type = 'website'; url = 'https://qkvm.com/' }
        [ordered]@{ type = 'vcs'; url = 'https://github.com/qkvm/qkvm-desktop' })
    foreach ($name in [Linq.Enumerable]::OrderBy([string[]] @($Files.Keys), [Func[string, string]] { param($one) $one }, [StringComparer]::Ordinal)) {
        $hex = & $sha256 ([IO.File]::ReadAllBytes($Files[$name]))
        $references += if ($name -clike '*-source.zip' -or $name -clike '*-third-party-sources.zip') { & $sourceArchive "$download/$name" $hex }
        else { [ordered]@{ type = 'distribution'; url = "$download/$name"; hashes = (& $hashOf $hex) } }
    }
    $subject = [ordered]@{ type = 'application'; 'bom-ref' = 'qkvm-desktop'; name = 'qKVM Desktop'; version = $Version
        licenses = (& $expression 'AGPL-3.0-only'); purl = "pkg:github/qkvm/qkvm-desktop@v$Version"; externalReferences = $references
        properties = @((& $property 'qkvm:commit' $Commit), (& $property 'qkvm:targets' 'x64 arm64')); components = @($shipped['qkvm']) }
    $dependencies = @(
        [ordered]@{ ref = 'qkvm-desktop'; dependsOn = @('cldr', 'feather', 'ffmpeg', 'inno-setup', 'libdatachannel', 'msvc-runtime', 'qt') }
        [ordered]@{ ref = 'ffmpeg'; dependsOn = @('compiler-rt-arm64', 'libgcc-x64', 'mingw-w64-runtime-arm64', 'mingw-w64-runtime-x64', 'zlib') }
        [ordered]@{ ref = 'libdatachannel'; dependsOn = @([Linq.Enumerable]::OrderBy([string[]] (@($modules | ForEach-Object { $_.Part.name }) + 'mbedtls'), [Func[string, string]] { param($one) $one }, [StringComparer]::Ordinal)) }
        [ordered]@{ ref = 'inno-setup'; dependsOn = @('pascal-script') })
    $document = [ordered]@{
        bomFormat = 'CycloneDX'; specVersion = '1.5'; serialNumber = ''; version = 1
        metadata = [ordered]@{
            tools = [ordered]@{ components = @([ordered]@{ type = 'application'; name = 'release_sbom.ps1'; version = $Version; description = 'qKVM Desktop''s release tools (tools/release_sbom.ps1, from tools/release_files.ps1)' }) }
            component = $subject }
        components = $components
        dependencies = $dependencies
    }
    # (Its serial number made of its content without it: the same input makes the same bytes.)
    $body = $document | ConvertTo-Json -Depth 12 -Compress
    $document.serialNumber = "urn:uuid:$(Get-NameUuid ('https://qkvm.com/desktop/sbom/' + (& $sha256 ([Text.Encoding]::UTF8.GetBytes($body)))))"
    $text = ($document | ConvertTo-Json -Depth 12 -EscapeHandling EscapeNonAscii) -replace "`r`n", "`n"
    return "$text`n"
}
