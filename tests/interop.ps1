param([Parameter(Mandatory)][string]$Plugin, [Parameter(Mandatory)][string]$Cli, [string]$SaveArchive, [string]$ReadArchive, [ValidateRange(0,5)][int]$Level=1, [switch]$Mirror, [switch]$Benchmark, [switch]$Unicode)
$ErrorActionPreference = 'Stop'
$Plugin = (Resolve-Path $Plugin).Path
$Cli = (Resolve-Path $Cli).Path
if ($SaveArchive) { $SaveArchive = [IO.Path]::GetFullPath($SaveArchive) }
if ($ReadArchive) { $ReadArchive = (Resolve-Path $ReadArchive).Path }
$work = New-Item -ItemType Directory (Join-Path ([IO.Path]::GetTempPath()) ("zpaq-test-" + [guid]::NewGuid()))
$names = @('empty.bin','repeat.txt','данные.bin')
Add-Type -TypeDefinition (@"
using System;
using System.Runtime.InteropServices;
public static class Wcx {
    [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)]
    public struct OpenData {
        public string archive;
        public int mode, result;
        public IntPtr comment;
        public int capacity, length, state;
    }
    [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Ansi)]
    public struct Defaults {
        public int size, low, high;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=260)] public string ini;
    }
    [DllImport(@"$Plugin", ExactSpelling=true)] public static extern void PackSetDefaultParams(ref Defaults data);
    public delegate int Progress(IntPtr name, int size);
    public static Progress progress = delegate { return 1; };
    [DllImport(@"$Plugin", ExactSpelling=true)] public static extern void SetProcessDataProcW(IntPtr archive, Progress callback);
    [DllImport(@"$Plugin", ExactSpelling=true, CharSet=CharSet.Unicode)] public static extern int PackFilesW(string archive, string sub, string src, string files, int flags);
    [DllImport(@"$Plugin", ExactSpelling=true)] public static extern IntPtr OpenArchiveW(ref OpenData data);
    [DllImport(@"$Plugin", ExactSpelling=true)] public static extern int ReadHeaderExW(IntPtr archive, IntPtr header);
    [DllImport(@"$Plugin", ExactSpelling=true, CharSet=CharSet.Unicode)] public static extern int ProcessFileW(IntPtr archive, int op, string path, string name);
    [DllImport(@"$Plugin", ExactSpelling=true)] public static extern int CloseArchive(IntPtr archive);
    [DllImport("kernel32",CharSet=CharSet.Unicode)] public static extern IntPtr LoadLibraryW(string path);
    [DllImport("kernel32", ExactSpelling=true, CharSet=CharSet.Ansi)] public static extern IntPtr GetProcAddress(IntPtr dll, string name);
}
"@)
$module = [Wcx]::LoadLibraryW($Plugin)
foreach ($export in (Get-Content "$PSScriptRoot/../src/wcx_zpaq.def" | Select-Object -Skip 1)) {
    if ($export.Trim() -and [Wcx]::GetProcAddress($module,$export.Trim()) -eq [IntPtr]::Zero) { throw "Missing export $export" }
}
function Extract-Wcx($archive, $output) {
    $data = New-Object Wcx+OpenData
    $data.archive = $archive
    $data.mode = 1
    $handle = [Wcx]::OpenArchiveW([ref]$data)
    if ($handle -eq [IntPtr]::Zero) { throw "Open failed $($data.result)" }
    $header = [Runtime.InteropServices.Marshal]::AllocHGlobal(8192)
    try {
        [Wcx]::SetProcessDataProcW($handle,[Wcx]::progress)
        while (($code = [Wcx]::ReadHeaderExW($handle,$header)) -eq 0) {
            $name = [Runtime.InteropServices.Marshal]::PtrToStringUni([IntPtr]::Add($header,2048))
            if ([Array]::IndexOf([string[]]$names,$name) -lt 0) { throw "Unexpected entry $name" }
            $code = [Wcx]::ProcessFileW($handle,2,$null,(Join-Path $output $name))
            if ($code) { throw "Extract $name failed $code" }
        }
        if ($code -ne 10) { throw "Enumeration failed $code" }
    } finally {
        [Runtime.InteropServices.Marshal]::FreeHGlobal($header)
        $close = [Wcx]::CloseArchive($handle)
        if ($close) { throw "Close failed $close" }
    }
}
Push-Location $work
try {
    $ini = Join-Path $work 'test.ini'
    $settings = @('[ZPAQ]', "CompressionLevel=$Level", 'Threads=1', 'MemoryWarning=0')
    if ($Mirror) { $settings += 'KeepDeletedFiles=0' }
    $settings | Set-Content $ini -Encoding ASCII
    $defaults = New-Object Wcx+Defaults
    $defaults.size = [Runtime.InteropServices.Marshal]::SizeOf($defaults)
    $defaults.high = 2
    $defaults.low = 21
    $defaults.ini = $ini
    [Wcx]::PackSetDefaultParams([ref]$defaults)
    $null = New-Item -ItemType Directory via-cli,via-wcx
    [IO.File]::WriteAllBytes((Join-Path $work $names[0]),[byte[]]@())
    [IO.File]::WriteAllText((Join-Path $work $names[1]),('ZPAQ' * 65536))
    $random = New-Object byte[] 131072
    (New-Object Random 84).NextBytes($random)
    [IO.File]::WriteAllBytes((Join-Path $work $names[2]),$random)
    if ($Unicode) {
        $more = @('東京-資料.txt','مرحبا.txt','ё-é.txt',("e" + [char]0x0301 + '.txt'),'🔭-𠀋.bin')
        foreach ($name in $more) {
            [IO.File]::WriteAllText((Join-Path $work $name),$name)
        }
        $names += $more
    }
    if ($Benchmark) {
        # An 8 MiB corpus with repeated records and deterministic binary noise.
        $block = New-Object byte[] 32768
        (New-Object Random 84).NextBytes($block)
        $stream = [IO.File]::Create((Join-Path $work $names[1]))
        try {
            for ($n=0; $n -lt 128; $n++) {
                $block[0] = $n
                $stream.Write($block,0,$block.Length)
            }
        } finally { $stream.Dispose() }
        $noise = New-Object byte[] 4194304
        (New-Object Random 85).NextBytes($noise)
        [IO.File]::WriteAllBytes((Join-Path $work $names[2]),$noise)
    }
    [Wcx]::SetProcessDataProcW([IntPtr](-1),[Wcx]::progress)
    $packed = Join-Path $work 'plugin.zpaq'
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $result = [Wcx]::PackFilesW($packed,$null,$work.FullName,(($names -join [char]0) + [char]0 + [char]0),2)
    $packMs = $clock.Elapsed.TotalMilliseconds
    if ($result) { throw "Pack failed $result" }
    if ($SaveArchive) { Copy-Item -LiteralPath $packed -Destination $SaveArchive }
    & $Cli x $packed -to via-cli -threads 1
    if ($LASTEXITCODE) { throw 'CLI extraction failed' }
    & $Cli a cli.zpaq @names -method $Level -threads 1
    if ($LASTEXITCODE) { throw 'CLI packing failed' }
    $clock.Restart()
    Extract-Wcx (Join-Path $work 'cli.zpaq') (Join-Path $work 'via-wcx')
    $extractMs = $clock.Elapsed.TotalMilliseconds
    $outputs = @('via-cli','via-wcx')
    if ($ReadArchive) {
        $other = New-Item -ItemType Directory via-other
        Extract-Wcx $ReadArchive $other.FullName
        $outputs += 'via-other'
    }
    foreach ($name in $names) {
        $hash = (Get-FileHash -LiteralPath $name).Hash
        foreach ($out in $outputs) {
            if ((Get-FileHash -LiteralPath (Join-Path $out $name)).Hash -ne $hash) { throw "Mismatch $out/$name" }
        }
    }
    if ($Benchmark) {
        [pscustomobject]@{packed=(Get-Item $packed).Length; packMs=$packMs; extractMs=$extractMs} | ConvertTo-Json -Compress
        return
    }
    # Modify a file and force a distinct ZPAQ timestamp for the next snapshot.
    $changed = Join-Path $work $names[1]
    $timestamp = [IO.File]::GetLastWriteTimeUtc($changed)
    [IO.File]::AppendAllText($changed, ' revision 2')
    [IO.File]::SetLastWriteTimeUtc($changed, $timestamp.AddSeconds(10))
    $added = 'копия с пробелами.bin'
    Copy-Item $names[2] $added
    # Append to the WCX-created archive with the original CLI and extract with WCX.
    & $Cli a $packed $added -method $Level -threads 1
    if ($LASTEXITCODE) { throw 'CLI append failed' }
    $originalNames = $names
    $names += $added
    $cliUpdated = New-Item -ItemType Directory cli-updated
    Extract-Wcx $packed $cliUpdated.FullName
    foreach ($name in $names) {
        $expected = if ($name -eq $added) { $added } else { Join-Path 'via-cli' $name }
        if ((Get-FileHash "cli-updated/$name").Hash -ne (Get-FileHash $expected).Hash) { throw "CLI append mismatch $name" }
    }
    $cliArchive = Join-Path $work 'cli.zpaq'
    $result = [Wcx]::PackFilesW($cliArchive,$null,$work.FullName,($names[1] + [char]0 + $added + [char]0 + [char]0),2)
    if ($result) { throw "Incremental pack failed $result" }
    & $Cli x $cliArchive -to latest -threads 1
    if ($LASTEXITCODE) { throw 'Latest snapshot extraction failed' }
    & $Cli x $cliArchive -until 1 -to original -threads 1
    if ($LASTEXITCODE) { throw 'Historical extraction failed' }
    $latestNames = if ($Mirror) { @($names[1],$added) } else { $names }
    if ((Get-ChildItem latest -File).Count -ne $latestNames.Count) { throw 'Incorrect latest snapshot file count' }
    foreach ($name in $latestNames) {
        if ((Get-FileHash "latest/$name").Hash -ne (Get-FileHash $name).Hash) { throw "Latest snapshot mismatch $name" }
    }
    foreach ($name in $originalNames) {
        if ((Get-FileHash "original/$name").Hash -ne (Get-FileHash "via-cli/$name").Hash) { throw "First snapshot mismatch $name" }
    }
    if ($Unicode) {
        $names = @('🌌.txt')
        $out = New-Item -ItemType Directory utf8
        Extract-Wcx "$PSScriptRoot/fixtures/utf8.zpaq" $out.FullName
        if ([IO.File]::ReadAllText((Join-Path $out $names[0])) -cne 'ZPAQ UTF-8') { throw 'Four-byte UTF-8 fixture mismatch' }
    }
    Write-Output "PASS $Plugin (both directions, three SHA-256 comparisons per direction)"
} finally {
    Pop-Location
    $tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
    if ($work.Parent.FullName.TrimEnd('\') -eq $tempRoot.TrimEnd('\') -and $work.Name -match '^zpaq-test-[0-9a-f-]{36}$') {
        Remove-Item -LiteralPath $work.FullName -Recurse -Force
    }
}





