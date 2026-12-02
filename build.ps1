[CmdletBinding()]
param([ValidateSet('O2','O3')][string]$BenchmarkOptimization, [switch]$TestPlatform)
$ErrorActionPreference = 'Stop'

function Install-ReleaseAsset($asset, $directory, $executable) {
    if (Test-Path -LiteralPath $executable -PathType Leaf) { return }
    if (!$asset -or $asset.digest -notmatch '^sha256:[0-9a-f]{64}$') {
        throw 'Missing release asset or SHA-256 digest'
    }
    $archive = Join-Path $directory $asset.name
    if (!(Test-Path $archive) -or "sha256:$((Get-FileHash $archive).Hash)" -ne $asset.digest) {
        curl.exe --fail --location --silent --show-error --retry 2 -o $archive $asset.browser_download_url
        if ($LASTEXITCODE) { throw "Download failed for $($asset.name)" }
        if ("sha256:$((Get-FileHash $archive).Hash)" -ne $asset.digest) { throw 'Checksum mismatch' }
    }
    if ($archive.EndsWith('.zst')) {
        $sevenZip = Join-Path $env:ProgramFiles '7-Zip/7z.exe'
        if (!(Test-Path $sevenZip)) { throw 'Install 7-Zip to unpack the official LLVM distribution' }
        & $sevenZip x -y "-o$directory" $archive | Out-Host
        if ($LASTEXITCODE) { throw 'Zstandard decompression failed' }
        $archive = [IO.Path]::ChangeExtension($archive, $null)
    }
    tar -xf $archive -C $directory
    if ($LASTEXITCODE -or !(Test-Path $executable)) { throw "Cannot unpack $($asset.name)" }
    if ($archive.EndsWith('.tar')) { Remove-Item -LiteralPath $archive }
}

Push-Location $PSScriptRoot
try {
    $githubHeaders = @{}
    if ($env:GH_TOKEN) { $githubHeaders.Authorization = "Bearer " + $env:GH_TOKEN }
    $metadata = Get-Content src/versions.h -Raw
    $franzVersion = [regex]::Match($metadata, '(?m)^#define FRANZ_VERSION "([^"]+)"').Groups[1].Value
    $franzCommit = [regex]::Match($metadata, '(?m)^#define FRANZ_COMMIT "([0-9a-f]{40})"').Groups[1].Value
    $franz = Invoke-RestMethod -Headers $githubHeaders -Uri https://api.github.com/repos/fcorbelli/zpaqfranz/releases/latest
    if ($franz.draft -or $franz.prerelease -or $franz.tag_name -ne $franzVersion) {
        throw "Update the vendored zpaqfranz encoder and run compatibility tests for release $($franz.tag_name)"
    }
    $revision = Invoke-RestMethod -Headers $githubHeaders -Uri "https://api.github.com/repos/fcorbelli/zpaqfranz/commits/$franzVersion"
    if ($revision.sha -ne $franzCommit) { throw 'Unexpected zpaqfranz tag commit' }
    $llvm = Invoke-RestMethod -Headers $githubHeaders -Uri https://api.github.com/repos/llvm/llvm-project/releases/latest
    if ($llvm.draft -or $llvm.prerelease -or $llvm.tag_name -notmatch '^llvmorg-(\d+\.\d+\.\d+)$') {
        throw 'Cannot verify the latest stable LLVM release'
    }
    $version = $Matches[1]
    $tools = (New-Item -ItemType Directory -Force .build/.tools).FullName
    $distribution = "clang+llvm-$version-x86_64-pc-windows-msvc"
    $clang = Join-Path $tools "$distribution/bin/clang++.exe"
    Install-ReleaseAsset ($llvm.assets | Where-Object name -eq "$distribution.tar.zst") $tools $clang
    $banner = @(& $clang --version)[0]
    if ($LASTEXITCODE -or $banner -notmatch '^clang version (\d+\.\d+\.\d+)(?:\s|$)' -or $Matches[1] -ne $version) {
        throw "Expected stable Clang $version, found '$banner'"
    }

    # Use LLVM-MinGW for Windows headers and target libraries for both architectures.
    $mingw = Invoke-RestMethod -Headers $githubHeaders -Uri https://api.github.com/repos/mstorsjo/llvm-mingw/releases/latest
    $sdkName = "llvm-mingw-$($mingw.tag_name)-ucrt-x86_64"
    $sdk = Join-Path $tools $sdkName
    $windres = Join-Path $sdk 'bin/llvm-windres.exe'
    Install-ReleaseAsset ($mingw.assets | Where-Object name -eq "$sdkName.zip") $tools $windres
    $optimization = if ($BenchmarkOptimization) { $BenchmarkOptimization } else { 'O2' }
    $output = if ($TestPlatform) { ".build/test-platform" } elseif ($BenchmarkOptimization) { ".build/bench-$optimization" } else { '.build' }
    New-Item -ItemType Directory -Force $output | Out-Null
    Write-Host "Clang $version (-$optimization), Windows UCRT SDK $($mingw.tag_name)"
    $testFlags = @()
    if ($TestPlatform) { $testFlags = @('-include','tests/test-platform.hpp') }
    $stamp = [DateTime]::UtcNow.ToString('yyyy-MM-dd', [Globalization.CultureInfo]::InvariantCulture)
    @("#define ZPAQ_CLANG_VERSION L`"$version`"", "#define ZPAQ_BUILD_DATE L`"$stamp UTC`"") | Set-Content (Join-Path $output 'build_info.h') -Encoding ascii
    foreach ($arch in 'x86_64','i686') {
        $target = "$arch-w64-mingw32"
        $name = if ($arch -eq 'i686') { 'zpaq.wcx' } else { 'zpaq.wcx64' }
        $targetRoot = Join-Path $sdk $target
        $resource = "$output/$arch-res.o"
        & "$sdk/bin/$target-windres.exe" -I src -c 1252 src/wcx_zpaq.rc $resource
        if ($LASTEXITCODE) { throw "Resource compilation failed for $target" }
        $resourceDir = Join-Path $sdk "lib/clang/$($version.Split('.')[0])"
        & $clang "-I$output" @testFlags "--target=$target" "--sysroot=$targetRoot" "-resource-dir=$resourceDir" "-L$targetRoot/lib" "-isystem" "$sdk/include/c++/v1" "-idirafter" "$sdk/include" -stdlib=libc++ -rtlib=compiler-rt -unwindlib=libunwind -fuse-ld=lld -std=c++14 "-$optimization" -s -DNDEBUG -DUNICODE -D_UNICODE -DNOMINMAX -shared -static '-Wl,--kill-at' src/zpaq.cpp src/libzpaq.cpp $resource -lshell32 -lgdi32 -luser32 -ladvapi32 -lcomctl32 -o "$output/$name"
        if ($LASTEXITCODE) { throw "Compilation failed for $target" }
    }
    if ($BenchmarkOptimization -or $TestPlatform) { return }
    New-Item -ItemType Directory -Force dist | Out-Null
    Compress-Archive -Path package/pluginst.inf,package/zpaq.lng,.build/zpaq.wcx,.build/zpaq.wcx64,package/NOTICE.txt,package/GUIDE.ru.txt,package/GUIDE.en.txt,LICENSE -DestinationPath dist/ZPAQ-ng-2.12.zip -Force
} finally {
    Pop-Location
}
