# CTest's own list of the tests of a build folder, asked from a folder of its own. Taken in with:
#
#   . "$PSScriptRoot\ctest_list.ps1"
#
# `ctest --test-dir <build folder> --show-only` runs nothing, but begins that folder's Testing\Temporary\LastTest.log anew:
# asked in the middle of a leg, by a test of that very build, it took the words of every program that had ended by then (73
# of 225 in a release leg, 2026-12-26). So it is asked of a folder of its own, whose one line leads into the build folder,
# and what it writes goes with that folder. Nothing else in tools/ asks for the list (tools/test_review_guards.ps1).
function Get-CTestList([string] $BuildDir, [string] $Ctest = 'ctest') {
    $folder = Join-Path ([IO.Path]::GetTempPath()) "qkvm-ctest-list-$([guid]::NewGuid().ToString('N'))"
    New-Item -ItemType Directory -Path $folder | Out-Null
    try {
        # (A folder that is not there is passed over by CTest without a word: the list is then empty, which every caller
        # takes for a fault.)
        $build = [IO.Path]::GetFullPath($BuildDir).Replace('\', '/')
        Set-Content -LiteralPath (Join-Path $folder 'CTestTestfile.cmake') -Value "subdirs([==[$build]==])"
        & $Ctest --test-dir $folder --show-only=json-v1 | ConvertFrom-Json
    } finally {
        Remove-Item -LiteralPath $folder -Recurse -Force
    }
}
