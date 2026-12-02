if ((Split-Path (Split-Path $Plugin -Parent) -Leaf) -ne 'test-platform') { throw 'Expected instrumented DLL' }
foreach ($fault in 'writer','compressor-next','semaphore','blocks','commit') {
    $archive = Join-Path $work "$fault.zpaq"
    Copy-Item $packed $archive
    $key = if ($fault -in 'writer','compressor-next','semaphore') {'ZPAQ_TEST_THREAD_FAILURE'} else {'ZPAQ_TEST_FLUSH_FAILURE'}
    $file = "added-$fault.txt"
    [IO.File]::WriteAllText((Join-Path $work $file),$fault)
    [Environment]::SetEnvironmentVariable($key,$fault)
    try { $result = [Wcx]::PackFilesW($archive,$null,$work.FullName,($file+[char]0+[char]0),2) }
    finally { [Environment]::SetEnvironmentVariable($key,$null) }
    $expected = if ($key -eq 'ZPAQ_TEST_THREAD_FAILURE') {11} else {19}
    if ($result -ne $expected) { throw "$fault returned $result instead of $expected" }
    & $Cli x $archive -until 1 -to "old-$fault" -threads 1
    if ($LASTEXITCODE) {throw "Old snapshot unreadable after $fault"}
    foreach ($name in $names) {
        if ((Get-FileHash "old-$fault/$name").Hash -ne (Get-FileHash $name).Hash) {throw "Old snapshot mismatch $fault/$name"}
    }
    & $Cli x $archive -to "visible-$fault" -threads 1
    if ($LASTEXITCODE) {throw "Latest snapshot unreadable after $fault"}
    $visible = Test-Path "visible-$fault/$file"
    if ($visible -and (($fault -ne 'commit') -or (Get-FileHash "visible-$fault/$file").Hash -ne (Get-FileHash $file).Hash)) {throw "Invalid partial snapshot $fault"}
    $retry = "retry-$fault.txt"
    [IO.File]::WriteAllText((Join-Path $work $retry),"retry $fault")
    if ([Wcx]::PackFilesW($archive,$null,$work.FullName,($retry+[char]0+[char]0),2)) {throw "Retry failed $fault"}
    & $Cli x $archive -to "after-$fault" -threads 1
    if ($LASTEXITCODE -or (Get-FileHash "after-$fault/$retry").Hash -ne (Get-FileHash $retry).Hash) {throw "Retry content mismatch $fault"}
    Write-Output "PASS $fault, WCX=$result, new file visible=$visible, previous hashes and retry verified"
}
