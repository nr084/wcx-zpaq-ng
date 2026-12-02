# Runs inside the isolated working directory and WCX session from interop.ps1.
if ($LargeFile) {
    $names = @('sparse.bin')
    $stream = [IO.File]::Create((Join-Path $work $names[0]))
    try {
        $stream.Position = [long]4294967296
        $stream.WriteByte(84)
    } finally { $stream.Dispose() }
    [Wcx]::processedBytes=0
    [Wcx]::byteUpdates=0
    $archive = Join-Path $work 'large.zpaq'
    $result = [Wcx]::PackFilesW($archive,$null,$work.FullName,($names[0]+[char]0+[char]0),2)
    if ($result) { throw "Pack >4 GiB failed $result" }
    if ([Wcx]::processedBytes -ne 4294967297 -or [Wcx]::byteUpdates -lt 3) {throw "Large packing progress mismatch: $([Wcx]::processedBytes)"}
    & $Cli x $archive -to restored -threads 1
    if ($LASTEXITCODE -or (Get-Item restored/sparse.bin).Length -ne 4294967297 -or
        (Get-FileHash restored/sparse.bin).Hash -ne (Get-FileHash sparse.bin).Hash) { throw 'Large-file mismatch' }
    & $Cli a large-cli.zpaq sparse.bin -method 1 -threads 1
    if ($LASTEXITCODE) {throw 'CLI large-file pack failed'}
    $data = New-Object Wcx+OpenData
    $data.archive = Join-Path $work 'large-cli.zpaq'
    $handle = [Wcx]::OpenArchiveW([ref]$data)
    if ($handle -eq [IntPtr]::Zero) {throw 'Large-file header open failed'}
    $header = [Runtime.InteropServices.Marshal]::AllocHGlobal(8192)
    try {
        if ([Wcx]::ReadHeaderExW($handle,$header) -or [Runtime.InteropServices.Marshal]::ReadInt32($header,4108) -ne 1 -or
            [Runtime.InteropServices.Marshal]::ReadInt32($header,4112) -ne 1) {throw 'Incorrect high/low WCX size fields'}
    } finally {[Runtime.InteropServices.Marshal]::FreeHGlobal($header);[void][Wcx]::CloseArchive($handle)}
    $dst = New-Item -ItemType Directory large-restored
    [Wcx]::processedBytes=0
    [Wcx]::byteUpdates=0
    Extract-Wcx $data.archive $dst.FullName
    if ([Wcx]::processedBytes -ne 4294967297 -or [Wcx]::byteUpdates -lt 3) {throw "Large extraction progress mismatch: $([Wcx]::processedBytes)"}
    if ((Get-FileHash large-restored/sparse.bin).Hash -ne (Get-FileHash sparse.bin).Hash) {throw 'Reverse large-file hash mismatch'}
    Write-Output "PASS $Plugin >4 GiB in both directions, including high and low WCX size fields"
    return
}

if ([Wcx]::GetBackgroundFlags() -ne 3) { throw 'Expected WCX background packing and unpacking' }
$dst = New-Item -ItemType Directory 'parallel'
$task = [Wcx]::CancelWhileExtracting((Join-Path $work 'parallel.zpaq'),$work.FullName,$names[1])
if (![Wcx]::packing.Wait(15000)) { throw 'Pack callback not called' }
# The first writer is paused inside a progress callback on its own thread.
$otherPack = [Wcx]::PackFilesW((Join-Path $work 'parallel.zpaq'),$null,$work.FullName,($names[1]+[char]0+[char]0),2)
if ($otherPack -ne 15) { throw "Second writer acquired the same archive ($otherPack)" }
$independent = Join-Path $work 'independent.zpaq'
$otherPack = [Wcx]::PackFilesW($independent,$null,$work.FullName,($names[1]+[char]0+[char]0),2)
if ($otherPack) { throw "Independent background pack failed ($otherPack)" }
Extract-Wcx $packed $dst.FullName ([Wcx]::extractProgress)
& $Cli x $independent -to independent-check -threads 1
if ($LASTEXITCODE -or (Get-FileHash "independent-check/$($names[1])").Hash -ne (Get-FileHash $names[1]).Hash) { throw 'Independent writer hash mismatch' }
if ($task.Result -ne 21) { throw "Concurrent cancellation returned $($task.Result)" }
foreach ($name in $names) {
    if ((Get-FileHash (Join-Path $dst $name)).Hash -ne (Get-FileHash $name).Hash) { throw 'Concurrent extraction mismatch' }
}

$names = @('one.txt','two.txt')
foreach($name in $names){[IO.File]::WriteAllText((Join-Path $work $name),$name)}
& $Cli a 'part??.zpaq' one.txt -method 1 -threads 1
if ($LASTEXITCODE) {throw 'Part one failed'}
& $Cli a 'part??.zpaq' two.txt -method 1 -threads 1
if ($LASTEXITCODE -or !(Test-Path part02.zpaq)) {throw 'Part two failed'}
Rename-Item -LiteralPath part02.zpaq -NewName offline-volume
$dst = New-Item -ItemType Directory first-part
Extract-Wcx (Join-Path $work 'part01.zpaq') $dst.FullName
if ((Get-FileHash first-part/one.txt).Hash -ne (Get-FileHash one.txt).Hash -or (Test-Path first-part/two.txt)) {throw 'Incomplete volume set should expose the first snapshot'}
Rename-Item -LiteralPath offline-volume -NewName part02.zpaq
$dst = New-Item -ItemType Directory parts
Extract-Wcx (Join-Path $work 'part01.zpaq') $dst.FullName
foreach ($name in $names) {
    if ((Get-FileHash (Join-Path $dst $name)).Hash -ne (Get-FileHash $name).Hash) {throw 'Multipart mismatch'}
}

$names = @('one.txt')
$secret = 'public-test-password'
$encrypted = Join-Path $work 'encrypted.zpaq'
$dialog = [Wcx]::EnterTestPassword($secret)
$result = [Wcx]::PackFilesW($encrypted,$null,$work.FullName,('one.txt'+[char]0+[char]0),6)
$dialog.Wait()
if ($result) { throw "Encrypted pack failed $result" }
foreach ($operation in 'open','append','create') {
    $dialog = [Wcx]::EnterTestPassword([System.Management.Automation.Language.NullString]::Value)
    if ($operation -eq 'open') {
        $data = New-Object Wcx+OpenData
        $data.archive = $encrypted
        $handle = [Wcx]::OpenArchiveW([ref]$data)
        $result = $data.result
        if ($handle -ne [IntPtr]::Zero) {throw 'Canceled encrypted archive was opened'}
    } else {
        $target = if ($operation -eq 'append') {$encrypted} else {Join-Path $work 'canceled.zpaq'}
        $result = [Wcx]::PackFilesW($target,$null,$work.FullName,('one.txt'+[char]0+[char]0),6)
    }
    $dialog.Wait()
    if ($result -ne 21) {throw "Password cancellation for $operation returned $result"}
}
& $Cli x $encrypted -key wrong-password -to wrong-password-output -threads 1
if (!$LASTEXITCODE -or (Test-Path wrong-password-output/one.txt)) { throw 'Wrong password accepted' }
& $Cli x $encrypted -key $secret -to decrypted -threads 1
if ($LASTEXITCODE -or (Get-FileHash decrypted/one.txt).Hash -ne (Get-FileHash one.txt).Hash) {throw 'Encrypted extract mismatch'}
& $Cli a encrypted-cli.zpaq one.txt -key $secret -threads 1
if ($LASTEXITCODE) {throw 'Encrypted CLI pack failed'}
$dst = New-Item -ItemType Directory decrypted-wcx
$dialog = [Wcx]::EnterTestPassword($secret)
Extract-Wcx (Join-Path $work 'encrypted-cli.zpaq') $dst.FullName
$dialog.Wait()
if ((Get-FileHash decrypted-wcx/one.txt).Hash -ne (Get-FileHash one.txt).Hash) {throw 'Encrypted WCX extract mismatch'}

Set-Content -LiteralPath one.txt -Stream metadata -Value 'alternate stream' -NoNewline
$ads = Join-Path $work 'streams.zpaq'
$result = [Wcx]::PackFilesW($ads,$null,$work.FullName,('one.txt'+[char]0+[char]0),2)
if ($result) { throw "ADS pack failed $result" }
& $Cli x $ads -to streams-cli -threads 1
if ($LASTEXITCODE -or (Get-Content streams-cli/one.txt -Stream metadata -Raw) -ne 'alternate stream') {throw 'CLI ADS mismatch'}
$dst = New-Item -ItemType Directory streams-wcx
Extract-Wcx $ads $dst.FullName
if ((Get-Content streams-wcx/one.txt -Stream metadata -Raw) -ne 'alternate stream') {throw 'WCX ADS mismatch'}
[Wcx]::CheckLongPath($work.FullName)
Write-Output "PASS $Plugin (long Unicode path, concurrent cancel, multipart, encrypted CLI/WCX and ADS)"
