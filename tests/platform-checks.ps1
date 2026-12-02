# The test DLL uses real storage and Win32 time conversion. Only the selected
# WriteFile call fails, or a specific time-zone rule is supplied to Windows.
if ((Split-Path (Split-Path $Plugin -Parent) -Leaf) -ne 'test-platform') { throw 'Expected instrumented test DLL' }
$file = 'new.bin'
[IO.File]::WriteAllBytes((Join-Path $work $file),$random)
foreach ($mode in 'data','header','read') {
    $archive = Join-Path $work "disk-full-$mode.zpaq"
    Copy-Item $packed $archive
    # Change the payload so deduplication cannot eliminate the data write.
    $random[0] = $random[0] -bxor 1
    [IO.File]::WriteAllBytes((Join-Path $work $file),$random)
    if ($mode -eq 'read') {$env:ZPAQ_TEST_READ_FAILURE = $mode} else {$env:ZPAQ_TEST_WRITE_FAILURE = $mode}
    try { $result = [Wcx]::PackFilesW($archive,$null,$work.FullName,($file+[char]0+[char]0),2) }
    finally { Remove-Item Env:ZPAQ_TEST_WRITE_FAILURE,Env:ZPAQ_TEST_READ_FAILURE -ErrorAction SilentlyContinue }
    $expectedCode = if ($mode -eq 'read') {18} else {19}
    if ($result -ne $expectedCode) { throw "Expected E_EWRITE for $mode, got $result" }
    & $Cli x $archive -to "restored-$mode" -threads 1
    if ($LASTEXITCODE) {throw "Recovery failed $mode"}
    foreach ($name in $names) {
        if ((Get-FileHash "restored-$mode/$name").Hash -ne (Get-FileHash $name).Hash) {throw "Recovery mismatch $name"}
    }
    if (Test-Path "restored-$mode/$file") {throw 'Failed write published new file'}
    $result = [Wcx]::PackFilesW($archive,$null,$work.FullName,($file+[char]0+[char]0),2)
    if ($result) {throw "Retry failed $result"}
    & $Cli x $archive -to "retry-$mode" -threads 1
    if ($LASTEXITCODE -or (Get-FileHash "retry-$mode/$file").Hash -ne (Get-FileHash $file).Hash) {throw 'Retry mismatch'}
}

$utc = [datetime]::SpecifyKind([datetime]'2025-01-01 02:00:00',[DateTimeKind]::Utc)
[IO.File]::SetLastWriteTimeUtc((Join-Path $work $file),$utc)
$archive = Join-Path $work 'zones.zpaq'
$result = [Wcx]::PackFilesW($archive,$null,$work.FullName,($file+[char]0+[char]0),2)
if ($result) {throw 'Timestamp archive failed'}
foreach ($bias in 0,480,-540) {
    $env:ZPAQ_TEST_ZONE_BIAS = "$bias"
    $data = New-Object Wcx+OpenData
    $data.archive = $archive
    $handle = [Wcx]::OpenArchiveW([ref]$data)
    if ($handle -eq [IntPtr]::Zero) {throw 'Timestamp open failed'}
    $header = [Runtime.InteropServices.Marshal]::AllocHGlobal(8192)
    try {
        if ([Wcx]::ReadHeaderExW($handle,$header) -ne 0) {throw 'Timestamp header failed'}
        $local = $utc.AddMinutes(-$bias)
        $expected = (($local.Year-1980) -shl 25) -bor ($local.Month -shl 21) -bor ($local.Day -shl 16) -bor ($local.Hour -shl 11)
        $actual = [Runtime.InteropServices.Marshal]::ReadInt32($header,4124)
        if ($actual -ne $expected) {throw "Incorrect WCX timestamp for zone bias $bias"}
    } finally {
        [Runtime.InteropServices.Marshal]::FreeHGlobal($header)
        [void][Wcx]::CloseArchive($handle)
        Remove-Item Env:ZPAQ_TEST_ZONE_BIAS
    }
}
Write-Output "PASS $Plugin (disk-full during append and commit, recovery, retry and three time zones)"

foreach ($fault in 'read','seek') {
    $data = New-Object Wcx+OpenData
    $data.archive = $packed
    if ($fault -eq 'read') {$env:ZPAQ_TEST_READ_FAILURE='archive'} else {$env:ZPAQ_TEST_SEEK_FAILURE='1'}
    try {$handle=[Wcx]::OpenArchiveW([ref]$data)}
    finally {Remove-Item Env:ZPAQ_TEST_READ_FAILURE,Env:ZPAQ_TEST_SEEK_FAILURE -ErrorAction SilentlyContinue}
    if ($handle -ne [IntPtr]::Zero -or $data.result -ne 18) {throw "Archive $fault error not propagated: $($data.result)"}
}
$dst=New-Item -ItemType Directory output-failure
$env:ZPAQ_TEST_WRITE_FAILURE='data'
try {
    try { Extract-Wcx $packed $dst.FullName; throw 'Missing output failure' }
    catch {if ($_.Exception.Message -ne 'Close failed 19') {throw}}
} finally {Remove-Item Env:ZPAQ_TEST_WRITE_FAILURE}
Extract-Wcx $packed $dst.FullName
foreach ($name in $names) {if ((Get-FileHash (Join-Path $dst $name)).Hash -ne (Get-FileHash $name).Hash) {throw 'Retry after output failure mismatch'}}
Write-Output 'PASS archive read/seek and extraction write errors with retry'