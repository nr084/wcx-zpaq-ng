param([Parameter(Mandatory)][string]$Plugin, [Parameter(Mandatory)][string]$Cli, [string]$SaveArchive, [string]$ReadArchive, [ValidateRange(0,6)][int]$Level=1, [switch]$Franz, [switch]$EngineSwitch, [switch]$Mirror, [switch]$Benchmark, [ValidateSet('Mixed','Text','Binary')][string]$Workload='Mixed', [ValidateRange(1,16)][int]$Workers=1, [switch]$Unicode, [switch]$CancelAppend, [switch]$Extended, [switch]$BatchProgress, [switch]$ParallelProgress, [ValidateRange(1,1024)][int]$MiBPerFile=48, [switch]$History, [switch]$LargeFile, [ValidateSet('Legacy','Unicode','Portable')][string]$ProfileFormat, [switch]$ProfileChild, [switch]$TestPlatform, [switch]$Recovery, [switch]$MeasureMemory, [string]$TipLanguage, [switch]$ProfileSaveFailure)
$ErrorActionPreference = 'Stop'
if ($Level -eq 6 -and !$Franz) {throw "Method 6 requires zpaqfranz"}
$referenceLevel = [Math]::Min(5,$Level)
$Plugin = (Resolve-Path $Plugin).Path
$Cli = (Resolve-Path $Cli).Path
if ($SaveArchive) { $SaveArchive = [IO.Path]::GetFullPath($SaveArchive) }
if ($ReadArchive) { $ReadArchive = (Resolve-Path $ReadArchive).Path }
$work = New-Item -ItemType Directory (Join-Path ([IO.Path]::GetTempPath()) ("zpaq-test-" + [guid]::NewGuid()))
if ($ProfileFormat -and !$ProfileChild) {
    $location = New-Item -ItemType Directory (Join-Path $work '設定-🌿')
    try {
        Copy-Item $Plugin $location
        Copy-Item "$PSScriptRoot/../package/zpaq.lng" $location
        $copy = Join-Path $location (Split-Path $Plugin -Leaf)
        & (Get-Process -Id $PID).Path -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath $copy $Cli -ProfileFormat $ProfileFormat -ProfileChild
        if ($LASTEXITCODE) {throw 'Isolated profile test failed'}
    } finally {
        if ($work.Parent.FullName -eq ([IO.Path]::GetTempPath()).TrimEnd('\') -and $work.Name -match '^zpaq-test-[0-9a-f-]{36}$') {
            Remove-Item -LiteralPath $work.FullName -Recurse -Force
        }
    }
    return
}
$location = (Get-Item $Plugin).Directory
$names = @('empty.bin','repeat.txt','данные.bin')
Add-Type -TypeDefinition (@"
using System;
using System.Runtime.InteropServices;
public static partial class Wcx {
    [DllImport(@"$Plugin", ExactSpelling=true, CharSet=CharSet.Unicode)] public static extern bool CanYouHandleThisFileW(string path);
    [DllImport(@"$Plugin", ExactSpelling=true)] public static extern int GetBackgroundFlags();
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
    [DllImport(@"$Plugin", ExactSpelling=true)] public static extern void ConfigurePacker(IntPtr parent,IntPtr module);
    public delegate int Progress(IntPtr name, int size);
    public static int cancelAfterPercent;
    public static bool canceled;
    public static System.Diagnostics.Stopwatch cancelLatency = new System.Diagnostics.Stopwatch();
    public static Progress cancel = delegate(IntPtr name, int percent) {
        if (!canceled && percent < 0 && -percent >= cancelAfterPercent) { cancelLatency.Restart(); canceled = true; }
        return canceled ? 0 : 1;
    };
    public static long processedBytes;
    public static int namedUpdates;
    public static bool invalidByteUpdate;
    public static int byteUpdates;
    public static Progress progress = delegate(IntPtr filename,int size) {
        if(filename!=IntPtr.Zero) namedUpdates++;
        if(size>0) {processedBytes+=size;byteUpdates++;if(filename!=IntPtr.Zero) invalidByteUpdate=true;}
        return 1;
    };
    [DllImport(@"$Plugin", ExactSpelling=true)] public static extern void SetProcessDataProcW(IntPtr archive, Progress callback);
    [DllImport(@"$Plugin", ExactSpelling=true, CharSet=CharSet.Unicode)] public static extern int PackFilesW(string archive, string sub, string src, string files, int flags);
    [DllImport(@"$Plugin", ExactSpelling=true)] public static extern IntPtr OpenArchiveW(ref OpenData data);
    [DllImport(@"$Plugin", ExactSpelling=true)] public static extern int ReadHeaderExW(IntPtr archive, IntPtr header);
    [DllImport(@"$Plugin", ExactSpelling=true, CharSet=CharSet.Unicode)] public static extern int ProcessFileW(IntPtr archive, int op, string path, string name);
    [DllImport(@"$Plugin", ExactSpelling=true)] public static extern int CloseArchive(IntPtr archive);
    [DllImport("kernel32",CharSet=CharSet.Unicode)] public static extern IntPtr LoadLibraryW(string path);
    [DllImport("kernel32", ExactSpelling=true, CharSet=CharSet.Ansi)] public static extern IntPtr GetProcAddress(IntPtr dll, string name);
}
$(Get-Content "$PSScriptRoot/scenario-api.cs" -Raw)
$(Get-Content "$PSScriptRoot/parallel-progress.cs" -Raw)
"@)
$module = [Wcx]::LoadLibraryW($Plugin)
foreach ($export in (Get-Content "$PSScriptRoot/../src/wcx_zpaq.def" | Select-Object -Skip 1)) {
    if ($export.Trim() -and [Wcx]::GetProcAddress($module,$export.Trim()) -eq [IntPtr]::Zero) { throw "Missing export $export" }
}
function Extract-Wcx($archive, $output, $callback = [Wcx]::progress) {
    $data = New-Object Wcx+OpenData
    $data.archive = $archive
    $data.mode = 1
    $handle = [Wcx]::OpenArchiveW([ref]$data)
    if ($handle -eq [IntPtr]::Zero) { throw "Open failed $($data.result)" }
    $header = [Runtime.InteropServices.Marshal]::AllocHGlobal(8192)
    try {
        [Wcx]::SetProcessDataProcW($handle,$callback)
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
    $settings = @('[ZPAQ]', "CompressionLevel=$Level", "FranzEncoder=$([int]$Franz.IsPresent)", "Threads=$Workers", 'MemoryWarning=0')
    if ($TestPlatform -or $BatchProgress -or $LargeFile) { $settings += 'SupportTextSearch=0' }
    if ($ParallelProgress) { $settings += 'SupportTextSearch=0','BackgroundOpWarning=0' }
    if ($TipLanguage) { $settings += "Language=$TipLanguage" }
    if ($MeasureMemory) { $settings += "BlockSize=2" }
    if ($CancelAppend) { $settings += 'DiscardPackAbort=1','BlockSize=0' }
    if ($Extended) { $settings += 'StoreAds=1','ExtractAds=1','MultiPartDigits=2','BackgroundOpWarning=0' }
    if ($History) { $settings += 'ShowAllVersions=1','ShowVersionsAsDate=1','ShowArchiveDefaultView=0' }
    if ($Mirror) { $settings += 'KeepDeletedFiles=0' }
    $settings | Set-Content $ini -Encoding ASCII
    $defaults = New-Object Wcx+Defaults
    $defaults.size = [Runtime.InteropServices.Marshal]::SizeOf($defaults)
    $defaults.high = 2
    $defaults.low = 21
    $defaults.ini = $ini
    if ($ProfileFormat) {
        $profilePath = Join-Path $location 'zpaq.ini'
        $expected = 'История-東京'
        $updated = 'Снимки-🌿'
        $prefix = "[Foreign]`r`nUntouched=84`r`n[ZPAQ]`r`nLanguage=Russian`r`nShowAllVersions=1`r`nShowArchiveDefaultView=1`r`nDefaultViewDirName="
        $captions = @('Архив','История','Дополнительно')
        if ($ProfileFormat -eq 'Portable') {
            $prefix = $prefix.Replace('Language=Russian','Language=(default)')
            $captions = @('Archive','History','Advanced')
        }
        switch ($ProfileFormat) {
            Legacy {
                $bytes = [Text.Encoding]::ASCII.GetBytes($prefix) + [byte[]](239,187,191) + [Text.Encoding]::UTF8.GetBytes($expected)
                [IO.File]::WriteAllBytes($profilePath,$bytes)
            }
            Unicode { [IO.File]::WriteAllText($profilePath,$prefix+$expected,[Text.Encoding]::Unicode) }
            Portable {
                $encoded = 'zpaq-u16:' + (($expected.ToCharArray() | ForEach-Object { '{0:X4}' -f [int]$_ }) -join '')
                [IO.File]::WriteAllText($profilePath,$prefix+$encoded,[Text.Encoding]::ASCII)
            }
        }
    }
    [Wcx]::PackSetDefaultParams([ref]$defaults)
    if ($ParallelProgress) { [Wcx]::Stress($work.FullName,$MiBPerFile); return }
    if ($ProfileFormat) {
        [Wcx]::CheckDialogLayouts($module)
        [Wcx]::CheckAbout($module)
        [Wcx]::CheckProfile($module,$expected,$updated,$captions)
        $saved = [IO.File]::ReadAllText($profilePath)
        $encoded = 'zpaq-u16:' + (($updated.ToCharArray() | ForEach-Object { '{0:X4}' -f [int]$_ }) -join '')
        if (!$saved.Contains($encoded) -or !$saved.Contains('Untouched=84')) {throw 'INI write or unrelated setting mismatch'}
        Write-Output "PASS $ProfileFormat profile, 32 dialog layouts and keyboard navigation"
        return
    }
    if ($TipLanguage) {
        $langFile=Join-Path (Split-Path $Plugin -Parent) 'zpaq.lng'
        $section=''
        $tip=$null
        foreach($line in Get-Content $langFile -Encoding utf8) {
            if ($line -match '^\[(.+)\]') {$section=$Matches[1]}
            if ($section -eq $TipLanguage -and $line -match '^5016=(.+)') {$tip=$Matches[1]}
        }
        if (!$tip) {throw "Missing translation $TipLanguage"}
        [Wcx]::ChooseEncoder($module,1,6,$false,$tip)
        [Wcx]::ChooseEncoder($module,0,4,$false,$tip)
        Write-Output "PASS $TipLanguage localized method tooltip, franz and classic"
        return
    }
    if ($MeasureMemory) {
        $file = 'records.bin'
        [Wcx]::WriteRecords((Join-Path $work $file))
        $archive = Join-Path $work 'bench.zpaq'
        # Two 4 MiB blocks or more allow two workers to actually compress concurrently.
        # The profile is loaded before the WCX operation starts.
        $measure = [Wcx]::MeasurePack($archive,$work.FullName,$file)
        & $Cli x $archive -to restored -threads 1
        if ($LASTEXITCODE -or (Get-FileHash "restored/$file").Hash -ne (Get-FileHash $file).Hash) {throw 'Benchmark verification failed'}
        [pscustomobject]@{method=$Level;workers=$Workers;baseline=$measure[0];peak=$measure[1];extra=$measure[1]-$measure[0];ms=$measure[2];bytes=(Get-Item $archive).Length} | ConvertTo-Json -Compress
        return
    }
    if ($ProfileSaveFailure) {
        if ((Split-Path (Split-Path $Plugin -Parent) -Leaf) -ne "test-platform") {throw "Expected instrumented DLL"}
        $env:ZPAQ_TEST_PROFILE_FAILURE = "1"
        $iniFile = Get-Item $ini
        try {
            $iniFile.IsReadOnly = $true
            [Wcx]::ChooseEncoder($module,1,6,$false,$null)
            if ($env:ZPAQ_TEST_PROFILE_REPORTED -ne "1") {throw "Missing profile failure feedback"}
            if (Select-String -Quiet -LiteralPath $ini -Pattern "^EncoderPresetV1=") {throw "Failed save changed preset"}
        } finally { $iniFile.IsReadOnly = $false }
        [Wcx]::ChooseEncoder($module,1,6,$false,$null)
        if (!(Select-String -Quiet -LiteralPath $ini -Pattern "^EncoderPresetV1=franz:6$")) {throw "Retry failed"}
        Write-Output "PASS failed save preserved preset, profile error reported and writable retry succeeded"
        return
    }
    if ($EngineSwitch) {
        $archive = Join-Path $work 'switch.zpaq'
        $name = 'records.bin'
        $path = Join-Path $work $name
        $expected = @()
        $components = @()
        foreach ($revision in 1..3) {
            $engine = [int]($revision -eq 2)
            $method = if ($engine) {6} else {4}
            [Wcx]::ChooseEncoder($module,$engine,$method,$false,$null)
            $preset = if ($engine) {"franz:6"} else {"classic:4"}
            if (!(Select-String -Quiet -LiteralPath $ini -Pattern "^EncoderPresetV1=$preset$")) {throw "Incomplete encoder preset"}
            $rng = New-Object Random (100+$revision)
            $bytes = New-Object byte[] 1048576
            $rng.NextBytes($bytes)
            for ($n=0; $n -lt $bytes.Length; $n+=16) { [Array]::Clear($bytes,$n,8) }
            [IO.File]::WriteAllBytes($path,$bytes)
            [IO.File]::SetLastWriteTimeUtc($path,[DateTime]::UtcNow.AddMinutes($revision))
            $expected += (Get-FileHash $path).Hash
            $before = if (Test-Path $archive) {(Get-Item $archive).Length} else {0}
            if ([Wcx]::PackFilesW($archive,$null,$work.FullName,($name+[char]0+[char]0),2)) {throw "Pack revision $revision"}
            $data = [IO.File]::ReadAllBytes($archive)
            $raw = [Text.Encoding]::GetEncoding(28591).GetString($data)
            $segment = [regex]::Match($raw.Substring($before),'jDC[0-9]{14}d[0-9]{10}')
            if (!$segment.Success) {throw 'Missing data segment'}
            $magic = $raw.LastIndexOf('zPQ',$before+$segment.Index,[StringComparison]::Ordinal)
            $components += $data[$magic+11]
        }
        if ($components[0] -ne $components[2] -or $components[1] -ne $components[0]+3) {throw "Unexpected model component counts $components"}
        foreach ($revision in 1..3) {
            & $Cli x $archive -until $revision -to "snapshot-$revision" -threads 1
            if ($LASTEXITCODE -or (Get-FileHash "snapshot-$revision/$name").Hash -ne $expected[$revision-1]) {throw "Snapshot mismatch $revision"}
        }
        Write-Output "PASS native encoder switch, atomic preset, model counts $components, three CLI snapshot hashes"
        return
    }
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
        if ($Workload -eq 'Text') {
            foreach ($name in $names[1..2]) {[IO.File]::WriteAllText((Join-Path $work $name),('revision 84 Windows archive record ' * 120000))}
        } elseif ($Workload -eq 'Binary') {
            [IO.File]::WriteAllBytes((Join-Path $work $names[1]),$noise)
            $noise[0] = $noise[0] -bxor 1
            [Array]::Reverse($noise)
            [IO.File]::WriteAllBytes((Join-Path $work $names[2]),$noise)
        }
    }
    [Wcx]::SetProcessDataProcW([IntPtr](-1),[Wcx]::progress)
    $packed = Join-Path $work 'plugin.zpaq'
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $result = [Wcx]::PackFilesW($packed,$null,$work.FullName,(($names -join [char]0) + [char]0 + [char]0),2)
    $packMs = $clock.Elapsed.TotalMilliseconds
    if ($result) { throw "Pack failed $result" }
    $renamed = Join-Path $work 'snapshot.bin'
    Copy-Item $packed $renamed
    if (![Wcx]::CanYouHandleThisFileW($renamed) -or [Wcx]::CanYouHandleThisFileW((Join-Path $work $names[0]))) {throw 'Content detection mismatch'}
    if ($BatchProgress) {
        $size = ($names | ForEach-Object {(Get-Item $_).Length} | Measure-Object -Sum).Sum
        if ([Wcx]::processedBytes -ne $size) {throw "Packing progress $([Wcx]::processedBytes) expected $size"}
        if ([Wcx]::invalidByteUpdate) {throw "Byte progress announced a file during packing"}
        [Wcx]::namedUpdates=0
        [Wcx]::processedBytes=0
        Extract-Wcx $packed (Join-Path $work 'via-wcx')
        if ([Wcx]::namedUpdates -ne 0) {throw "Batch extraction announced files already enumerated by TC"}
        if ([Wcx]::processedBytes -ne $size) {throw "Batch extraction progress $([Wcx]::processedBytes) expected $size"}
        Write-Output "PASS $Plugin batch WCX packing and extraction reported $size bytes each"
        return
    }
    if ($History) {
        $file = 'report.txt'
        [IO.File]::WriteAllText((Join-Path $work $file),'Monday')
        & $Cli a history.zpaq $file -method 1 -threads 1
        if ($LASTEXITCODE) {throw 'First history snapshot failed'}
        [IO.File]::WriteAllText((Join-Path $work $file),'Tuesday revision')
        [IO.File]::SetLastWriteTimeUtc((Join-Path $work $file),[datetime]::UtcNow.AddSeconds(10))
        & $Cli a history.zpaq $file -method 1 -threads 1
        if ($LASTEXITCODE) {throw 'Second history snapshot failed'}
        $data = New-Object Wcx+OpenData
        $data.archive = Join-Path $work 'history.zpaq'
        $data.mode = 1
        $handle = [Wcx]::OpenArchiveW([ref]$data)
        if ($handle -eq [IntPtr]::Zero) {throw 'Open history failed'}
        $header = [Runtime.InteropServices.Marshal]::AllocHGlobal(8192)
        $versions = @()
        try {
            while (($code = [Wcx]::ReadHeaderExW($handle,$header)) -eq 0) {
                $name = [Runtime.InteropServices.Marshal]::PtrToStringUni([IntPtr]::Add($header,2048))
                if ($name -match '^(\d{4}-\d{2}-\d{2}-\d{2}-\d{2}-\d{2})[\\/]report\.txt$') {
                    $versions += $Matches[1]
                    $code = [Wcx]::ProcessFileW($handle,2,$null,(Join-Path $work ("saved-"+$Matches[1])))
                } else {$code = [Wcx]::ProcessFileW($handle,0,$null,$null)}
                if ($code) {throw "History entry failed $code"}
            }
            if ($code -ne 10) {throw 'Incomplete history listing'}
        } finally {
            [Runtime.InteropServices.Marshal]::FreeHGlobal($header)
            if ([Wcx]::CloseArchive($handle)) {throw 'History extraction failed'}
        }
        $versions = @($versions | Sort-Object -Unique)
        if ($versions.Count -ne 2 -or [IO.File]::ReadAllText((Join-Path $work ("saved-"+$versions[0]))) -ne 'Monday' -or
            [IO.File]::ReadAllText((Join-Path $work ("saved-"+$versions[1]))) -ne 'Tuesday revision') {throw 'Historical data or date labels incorrect'}
        Write-Output "PASS $Plugin (recover both dated revisions through WCX)"
        return
    }
    if ($Recovery) { . "$PSScriptRoot/recovery.ps1"; return }
    if ($TestPlatform) { . "$PSScriptRoot/platform-checks.ps1"; return }
    if ($Extended -or $LargeFile) { . "$PSScriptRoot/extended.ps1"; return }
    if ($CancelAppend) {
        $largeName = 'unfinished.bin'
        $large = [IO.File]::Create((Join-Path $work $largeName))
        try {
            $rng = New-Object Random 411
            $chunk = New-Object byte[] 1048576
            for ($n=0; $n -lt 64; $n++) {
                $rng.NextBytes($chunk)
                $large.Write($chunk,0,$chunk.Length)
            }
        } finally { $large.Dispose() }
        foreach ($threshold in 5,60) {
            $copy = Join-Path $work "cancel-$threshold.zpaq"
            Copy-Item $packed $copy
            [Wcx]::cancelAfterPercent = $threshold
            [Wcx]::canceled = $false
            [Wcx]::SetProcessDataProcW([IntPtr](-1),[Wcx]::cancel)
            $result = [Wcx]::PackFilesW($copy,$null,$work.FullName,($largeName + [char]0 + [char]0),2)
            [Wcx]::cancelLatency.Stop()
            Write-Output "Cancel at $threshold percent returned after $([Wcx]::cancelLatency.ElapsedMilliseconds) ms"
            if ($result -ne 21 -or ![Wcx]::canceled) { throw "Cancel at $threshold percent returned $result" }
            $out = New-Item -ItemType Directory "restored-$threshold"
            & $Cli x $copy -to $out.FullName -threads 1
            if ($LASTEXITCODE) { throw 'CLI could not recover previous snapshot' }
            if ((Get-ChildItem $out -File).Count -ne $names.Count) { throw 'Partial file appeared in latest snapshot' }
            foreach ($name in $names) {
                if ((Get-FileHash (Join-Path $out $name)).Hash -ne (Get-FileHash $name).Hash) { throw "Recovery mismatch $name" }
            }
            [Wcx]::SetProcessDataProcW([IntPtr](-1),[Wcx]::progress)
            $retryName = 'after-cancel.txt'
            [IO.File]::WriteAllText((Join-Path $work $retryName),'retry')
            $result = [Wcx]::PackFilesW($copy,$null,$work.FullName,($retryName + [char]0 + [char]0),2)
            if ($result) { throw "Retry failed $result" }
            & $Cli x $copy -to "retry-$threshold" -threads 1
            if ($LASTEXITCODE -or (Get-FileHash "retry-$threshold/$retryName").Hash -ne (Get-FileHash $retryName).Hash) { throw 'Retry content mismatch' }
        }
        Write-Output "PASS $Plugin (cancel at 5% and 60%, recover and append again)"
        return
    }
    if ($SaveArchive) { Copy-Item -LiteralPath $packed -Destination $SaveArchive }
    & $Cli x $packed -to via-cli -threads 1
    if ($LASTEXITCODE) { throw 'CLI extraction failed' }
    & $Cli a cli.zpaq @names -method $referenceLevel -threads 1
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
        $before = (Get-Item $packed).Length
        $file = Join-Path $work $names[1]
        $stamp = [IO.File]::GetLastWriteTimeUtc($file)
        [IO.File]::AppendAllText($file,'small incremental update')
        [IO.File]::SetLastWriteTimeUtc($file,$stamp.AddSeconds(10))
        $clock.Restart()
        $result = [Wcx]::PackFilesW($packed,$null,$work.FullName,($names[1]+[char]0+[char]0),2)
        $appendMs = $clock.Elapsed.TotalMilliseconds
        if ($result) {throw "Benchmark append failed $result"}
        & $Cli x $packed -to bench-restored -threads 1
        if ($LASTEXITCODE -or (Get-FileHash "bench-restored/$($names[1])").Hash -ne (Get-FileHash $file).Hash) {throw 'Benchmark update mismatch'}
        [pscustomobject]@{workload=$Workload; workers=$Workers; packed=$before; updateBytes=(Get-Item $packed).Length-$before; packMs=$packMs; extractMs=$extractMs; appendMs=$appendMs; peakWorkingSet=(Get-Process -Id $PID).PeakWorkingSet64} | ConvertTo-Json -Compress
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
    & $Cli a $packed $added -method $referenceLevel -threads 1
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
