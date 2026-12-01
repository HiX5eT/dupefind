# End-to-end tests for dupefind.exe.
# Creates throwaway fixture trees, runs the real binary, and checks the results.

$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

$Exe = (Resolve-Path (Join-Path $PSScriptRoot '..\dupefind.exe')).Path
$Work = Join-Path $env:TEMP ('dupefind-it-' + [guid]::NewGuid().ToString('N'))
$script:Passed = 0

function Assert([bool]$Condition, [string]$Message) {
    if (-not $Condition) {
        throw "ASSERT FAILED: $Message"
    }
    $script:Passed++
    Write-Host "  ok  $Message"
}

function New-Fixture([string]$Root) {
    New-Item -ItemType Directory -Force -Path $Root, (Join-Path $Root 'sub'), (Join-Path $Root 'sub\deeper') | Out-Null
    Set-Content -NoNewline -Path (Join-Path $Root 'alpha.txt') -Value 'hello world'
    Set-Content -NoNewline -Path (Join-Path $Root 'sub\alpha-copy.txt') -Value 'hello world'
    Set-Content -NoNewline -Path (Join-Path $Root 'sub\deeper\alpha-copy-2.txt') -Value 'hello world'
    Set-Content -NoNewline -Path (Join-Path $Root 'unique.txt') -Value 'something else entirely'
    Set-Content -NoNewline -Path (Join-Path $Root 'tiny1.tmp') -Value 'abc'
    Set-Content -NoNewline -Path (Join-Path $Root 'tiny2.tmp') -Value 'abc'
    Set-Content -NoNewline -Path (Join-Path $Root 'empty1.dat') -Value ''
    Set-Content -NoNewline -Path (Join-Path $Root 'empty2.dat') -Value ''

    # 200 KB files: exercises the partial-hash pre-filter.
    $bytesA = New-Object byte[] (200 * 1024)
    for ($i = 0; $i -lt $bytesA.Length; $i++) { $bytesA[$i] = 65 }
    $bytesB = New-Object byte[] (200 * 1024)
    for ($i = 0; $i -lt $bytesB.Length; $i++) { $bytesB[$i] = 66 }
    [IO.File]::WriteAllBytes((Join-Path $Root 'pair1.bin'), $bytesA)
    [IO.File]::WriteAllBytes((Join-Path $Root 'pair2.bin'), $bytesA)
    [IO.File]::WriteAllBytes((Join-Path $Root 'same-size-different.bin'), $bytesB)
}

function Invoke-Json([string[]]$Arguments) {
    $text = & $Exe @Arguments 2>$null | Out-String
    if ($LASTEXITCODE -ne 0) {
        throw "dupefind $($Arguments -join ' ') exited with $LASTEXITCODE`n$text"
    }
    return $text | ConvertFrom-Json
}

function Invoke-ExpectFailure([string[]]$Arguments) {
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        & $Exe @Arguments 2>&1 | Out-Null
        return $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previous
    }
}

try {
    Write-Host "dupefind integration tests"
    Write-Host "  exe: $Exe"

    $Root = Join-Path $Work 'scan'
    New-Fixture $Root

    # --- scan -------------------------------------------------------------
    Write-Host "`n[scan]"
    $scan = Invoke-Json @('scan', $Root, '--json', '--min-size', '0', '--exclude', '*.tmp', '--top', '3')
    Assert ($scan.scanned.files -eq 9) "scan counted 9 files (got $($scan.scanned.files))"
    Assert ($scan.scanned.dirs -eq 3) "scan counted 3 folders (got $($scan.scanned.dirs))"
    Assert ($scan.duplicates.groups -eq 3) "found 3 duplicate groups (got $($scan.duplicates.groups))"
    Assert ($scan.duplicates.extra_copies -eq 4) "found 4 extra copies (got $($scan.duplicates.extra_copies))"
    Assert ($scan.duplicates.reclaimable_bytes -eq 204822) "reclaimable = 204822 bytes (got $($scan.duplicates.reclaimable_bytes))"
    Assert ($scan.largest_files.Count -eq 3) "--top 3 limits largest_files (got $($scan.largest_files.Count))"
    Assert ($scan.largest_files[0].bytes -eq 204800) "largest file is 200 KB"
    Assert ($scan.largest_dirs[0].bytes -eq 22) "largest subfolder aggregates nested files"
    Assert ($scan.largest_dirs[0].path -match '\\sub$') "subfolder is the largest directory entry"
    Assert (($scan.extensions | Where-Object { $_.ext -eq '.bin' }).bytes -eq 614400) ".bin totals 600 KB"
    Assert (($scan.duplicates.detail | Where-Object { $_.size -eq 0 }).copies -eq 2) "empty files form a group"

    # Text output should render too.
    $text = & $Exe scan $Root --no-color --exclude '*.tmp' 2>$null | Out-String
    Assert ($LASTEXITCODE -eq 0) "text scan exits 0"
    Assert ($text -match 'Largest files') "text scan has a largest-files section"
    Assert ($text -match 'Reclaimable') "text scan has a duplicates summary"

    # A folder path alone (drag & drop onto the exe) implies "scan".
    $implicit = Invoke-Json @($Root, '--json', '--min-size', '0', '--exclude', '*.tmp')
    Assert ($implicit.duplicates.groups -eq 3) "a folder path alone implies scan"

    # Hashes are computed in parallel; the result must not depend on the
    # worker count.
    $single = Invoke-Json @('scan', $Root, '--json', '--min-size', '0', '--exclude', '*.tmp', '--threads', '1')
    $many = Invoke-Json @('scan', $Root, '--json', '--min-size', '0', '--exclude', '*.tmp', '--threads', '8')
    Assert ($single.duplicates.groups -eq 3) "--threads 1 finds the same groups"
    Assert ($single.duplicates.reclaimable_bytes -eq 204822) "--threads 1 reports the same reclaimable bytes"
    Assert ($many.duplicates.reclaimable_bytes -eq 204822) "--threads 8 reports the same reclaimable bytes"

    # --- dupes ------------------------------------------------------------
    Write-Host "`n[dupes]"
    $dupes = Invoke-Json @('dupes', $Root, '--json', '--min-size', '0', '--exclude', '*.tmp')
    Assert ($dupes.group_count -eq 3) "dupes reports 3 groups"
    Assert ($dupes.reclaimable_bytes -eq 204822) "dupes reclaimable matches scan"
    $big = $dupes.groups | Where-Object { $_.size -eq 204800 }
    Assert ($big.copies -eq 2) "big group has 2 copies"
    Assert ($big.files[0] -match 'pair1\.bin$') "keeper candidate sorts first"

    $filtered = Invoke-Json @('dupes', $Root, '--json', '--min-size', '1m', '--exclude', '*.tmp')
    Assert ($filtered.group_count -eq 0) "--min-size 1m hides small duplicates"

    # --- clean (dry run) --------------------------------------------------
    Write-Host "`n[clean dry run]"
    $before = (Get-ChildItem -Recurse -File $Root).Count
    $plan = Invoke-Json @('clean', $Root, '--json', '--min-size', '0', '--exclude', '*.tmp')
    Assert ($plan.dry_run -eq $true) "clean defaults to a dry run"
    Assert ($plan.files -eq 4) "plan lists 4 files to remove (got $($plan.files))"
    Assert ($plan.bytes -eq 204822) "plan frees 204822 bytes"
    Assert ((Get-ChildItem -Recurse -File $Root).Count -eq $before) "dry run leaves every file in place"

    # --- clean (apply) ----------------------------------------------------
    Write-Host "`n[clean apply]"
    $result = Invoke-Json @('clean', $Root, '--json', '--min-size', '0', '--exclude', '*.tmp', '--apply', '--yes')
    Assert ($result.dry_run -eq $false) "apply reports dry_run=false"
    Assert ($result.removed -eq 4) "removed 4 files (got $($result.removed))"
    Assert ($result.failed -eq 0) "no failures"
    Assert ($result.bytes -eq 204822) "freed 204822 bytes"
    Assert ((Get-ChildItem -Recurse -File $Root).Count -eq ($before - 4)) "4 files are gone"
    Assert (Test-Path (Join-Path $Root 'alpha.txt')) "kept the first copy alphabetically"
    Assert (-not (Test-Path (Join-Path $Root 'sub\deeper\alpha-copy-2.txt'))) "removed the third copy"
    Assert (Test-Path (Join-Path $Root 'pair1.bin')) "kept pair1.bin"
    Assert (-not (Test-Path (Join-Path $Root 'pair2.bin'))) "removed pair2.bin"
    Assert (Test-Path (Join-Path $Root 'tiny1.tmp')) "excluded *.tmp was untouched"
    Assert (Test-Path (Join-Path $Root 'empty1.dat')) "kept one empty file"

    # Second run must find nothing.
    $again = Invoke-Json @('clean', $Root, '--json', '--min-size', '0', '--exclude', '*.tmp')
    Assert ($again.files -eq 0) "second clean finds nothing to do"

    # --- quarantine -------------------------------------------------------
    Write-Host "`n[quarantine]"
    $QRoot = Join-Path $Work 'quarantine-src'
    $QDir = Join-Path $Work 'moved'
    New-Item -ItemType Directory -Force -Path (Join-Path $QRoot 'a'), (Join-Path $QRoot 'b'), (Join-Path $QRoot 'c') | Out-Null
    $payload = 'duplicate payload'
    foreach ($sub in 'a', 'b', 'c') {
        Set-Content -NoNewline -Path (Join-Path $QRoot "$sub\data.txt") -Value $payload
    }
    $q = Invoke-Json @('clean', $QRoot, '--json', '--min-size', '1', '--quarantine', $QDir, '--apply', '--yes')
    Assert ($q.removed -eq 2) "moved 2 duplicates"
    Assert ($q.quarantine -eq $QDir) "json reports the quarantine folder"
    Assert (Test-Path (Join-Path $QRoot 'a\data.txt')) "kept a\data.txt"
    Assert (-not (Test-Path (Join-Path $QRoot 'b\data.txt'))) "b\data.txt was moved"
    Assert (Test-Path (Join-Path $QDir 'b\data.txt')) "relative structure preserved in quarantine"
    Assert (Test-Path (Join-Path $QDir 'c\data.txt')) "second duplicate quarantined"

    # --- keep rules -------------------------------------------------------
    Write-Host "`n[keep rules]"
    $KRoot = Join-Path $Work 'keep'
    New-Item -ItemType Directory -Force -Path $KRoot | Out-Null
    Set-Content -NoNewline -Path (Join-Path $KRoot 'old.txt') -Value 'same content'
    Start-Sleep -Milliseconds 30
    Set-Content -NoNewline -Path (Join-Path $KRoot 'new.txt') -Value 'same content'
    $keepOld = Invoke-Json @('clean', $KRoot, '--json', '--min-size', '1', '--keep', 'oldest', '--apply', '--yes')
    Assert ($keepOld.removed -eq 1) "oldest rule removes one copy"
    Assert (Test-Path (Join-Path $KRoot 'old.txt')) "oldest copy survived"
    Assert (-not (Test-Path (Join-Path $KRoot 'new.txt'))) "newer copy was removed"

    # --- error handling ---------------------------------------------------
    Write-Host "`n[error handling]"
    Assert ((Invoke-ExpectFailure @('clean', ($env:SystemDrive + '\'), '--yes')) -eq 1) "refuses to clean a drive root"
    Assert ((Invoke-ExpectFailure @('scan', $Root, '--bogus')) -eq 2) "unknown option exits 2"
    Assert ((Invoke-ExpectFailure @('scan', $Root, '--threads', '0')) -eq 2) "--threads 0 exits 2"
    Assert ((Invoke-ExpectFailure @('scan', $Root, '--threads', 'abc')) -eq 2) "--threads abc exits 2"
    Assert ((Invoke-ExpectFailure @('scan', (Join-Path $Work 'does-not-exist'))) -eq 1) "missing folder exits 1"
    Assert ((Invoke-ExpectFailure @('dupes', $Root, '--apply')) -eq 2) "clean-only option rejected by dupes"

    $NRoot = Join-Path $Work 'noninteractive'
    New-Item -ItemType Directory -Force -Path $NRoot | Out-Null
    Set-Content -NoNewline -Path (Join-Path $NRoot 'x.txt') -Value 'same'
    Set-Content -NoNewline -Path (Join-Path $NRoot 'y.txt') -Value 'same'
    cmd /c "`"$Exe`" clean `"$NRoot`" --min-size 1 --apply < nul > nul 2>&1"
    Assert ($LASTEXITCODE -eq 1) "refuses --apply without a terminal or --yes"
    Assert ((Get-ChildItem -File $NRoot).Count -eq 2) "refused run left files intact"

    Assert ((Invoke-ExpectFailure @('selftest')) -eq 0) "selftest exits 0"

    Write-Host "`nAll $script:Passed assertions passed."
    exit 0
} catch {
    Write-Host "`nFAILED: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
} finally {
    if (Test-Path $Work) {
        Remove-Item -Recurse -Force $Work -ErrorAction SilentlyContinue
    }
}
