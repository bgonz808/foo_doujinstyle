$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'build_profile.ps1')
$lockPath = Join-Path $PSScriptRoot 'windows-toolchain-lock.json'
$lock = Get-Content -LiteralPath $lockPath -Raw | ConvertFrom-Json
function Assert-Throws([scriptblock]$Action) {
    $threw = $false
    try { & $Action | Out-Null } catch { $threw = $true }
    if (!$threw) { throw 'Expected invalid build profile to fail.' }
}
$profile = Resolve-DoujinBuildProfile -LockPath $lockPath
if (!$profile.pinned -or $profile.msvc_version -ne $lock.msvc_version -or $profile.windows_sdk_version -ne $lock.windows_sdk_version) {
    throw 'Canonical defaults do not match repository lock.'
}
$explicit = Resolve-DoujinBuildProfile -LockPath $lockPath -PinnedMsvcOnly -MsvcToolsVersion $lock.msvc_version -WindowsSdkVersion $lock.windows_sdk_version
if (!$explicit.pinned -or $explicit.name -ne $profile.name) { throw 'Explicit/default profile mismatch.' }
Assert-Throws { Resolve-DoujinBuildProfile -LockPath $lockPath -MsvcToolsVersion '0.0.0' }
Assert-Throws { Resolve-DoujinBuildProfile -LockPath $lockPath -WindowsSdkVersion '10.0.0.0' }
Assert-Throws { Resolve-DoujinBuildProfile -LockPath $lockPath -PinnedMsvcOnly -HasLlvm }
Assert-Throws { Resolve-DoujinBuildProfile -LockPath $lockPath -PinnedMsvcOnly -UnqualifiedDevelopment }
Assert-Throws { Resolve-DoujinBuildProfile -LockPath $lockPath -HasExceptions }
$dev = Resolve-DoujinBuildProfile -LockPath $lockPath -UnqualifiedDevelopment -MsvcToolsVersion '0.0.0'
if ($dev.pinned -or $dev.msvc_version -ne '0.0.0') { throw 'Explicit development override not preserved.' }
$llvm = Resolve-DoujinBuildProfile -LockPath $lockPath -HasLlvm -HasExceptions
if ($llvm.pinned) { throw 'LLVM experiment incorrectly marked canonical.' }
Write-Host 'BUILD-PROFILE contracts passed'

# Size report (owner, 2026-12-04: measure every build before trimming): PE section sizes and the
# component package's entries, as SIZE-METRIC lines, without Python.
. (Join-Path $PSScriptRoot 'size_metrics.ps1')
$pe = New-Object byte[] 512
[BitConverter]::GetBytes([int32]0x80).CopyTo($pe, 0x3C)                  # e_lfanew
[Text.Encoding]::ASCII.GetBytes("PE`0`0").CopyTo($pe, 0x80)
[BitConverter]::GetBytes([uint16]2).CopyTo($pe, 0x80 + 6)                # NumberOfSections
[BitConverter]::GetBytes([uint16]16).CopyTo($pe, 0x80 + 20)              # SizeOfOptionalHeader
$table = 0x80 + 24 + 16
foreach ($s in @(@{ i = 0; name = '.text'; virtual = 1000; raw = 1024 }, @{ i = 1; name = '.rdata'; virtual = 300; raw = 512 })) {
    $o = $table + 40 * $s.i
    [Text.Encoding]::ASCII.GetBytes($s.name).CopyTo($pe, $o)
    [BitConverter]::GetBytes([uint32]$s.virtual).CopyTo($pe, $o + 8)
    [BitConverter]::GetBytes([uint32]$s.raw).CopyTo($pe, $o + 16)
}
$sections = @(Get-DoujinPeSections $pe)
if ($sections.Count -ne 2 -or $sections[0].name -ne '.text' -or $sections[0].raw -ne 1024 -or
    $sections[1].name -ne '.rdata' -or $sections[1].virtual -ne 300) { throw 'PE section parsing failed.' }
Assert-Throws { Get-DoujinPeSections ([byte[]](1, 2, 3)) }
$scratch = Join-Path ([IO.Path]::GetTempPath()) ("doujin-size-" + [guid]::NewGuid())
New-Item -ItemType Directory $scratch | Out-Null
try {
    $binary = Join-Path $scratch 'x.dll'
    [IO.File]::WriteAllBytes($binary, $pe)
    Add-Type -AssemblyName System.IO.Compression
    $package = Join-Path $scratch 'p.fb2k-component'
    $stream = [IO.File]::Open($package, 'CreateNew')
    $zip = [IO.Compression.ZipArchive]::new($stream, [IO.Compression.ZipArchiveMode]::Create)
    $writer = [IO.StreamWriter]::new($zip.CreateEntry('x64/x.dll').Open())
    $writer.Write('a' * 4000)
    $writer.Dispose()
    $zip.Dispose()
    $stream.Dispose()
    $lines = @(Get-DoujinSizeMetrics -Binaries @($binary) -Package $package -Architecture 'x64')
    if (!($lines -contains 'SIZE-METRIC arch=x64 file=x.dll bytes=512 .text=1024 .rdata=512')) { throw "Binary size line missing: $lines" }
    $entry = @($lines | Where-Object { $_ -like 'SIZE-METRIC package_entry=x64/x.dll bytes=4000 compressed=*' })
    if ($entry.Count -ne 1) { throw "Package entry line missing: $lines" }
    if (!($lines | Where-Object { $_ -like 'SIZE-METRIC package=p.fb2k-component bytes=*' })) { throw "Package line missing: $lines" }
} finally {
    Remove-Item -LiteralPath $scratch -Recurse -Force
}
Write-Host 'SIZE-METRIC contracts passed'

# Ship guard (owner direction 2026-12-04: "Anything Python should be caught in CI/CD"): a package
# holds only the component DLLs, the catalog worker beside each (USER DECISION 2026-12-07, #179) and
# license texts, and no shipped binary carries a Python runtime or interpreter hooks. build.ps1 runs
# it on every package it makes.
. (Join-Path $PSScriptRoot 'ship_guard.ps1')
Test-DoujinShipEntries @('foo_doujinstyle.dll', 'x64/foo_doujinstyle.dll', 'arm64ec/foo_doujinstyle.dll', 'LICENSE.unrar',
                         'foo_doujinstyle_worker.exe', 'x64/foo_doujinstyle_worker.exe', 'arm64ec/foo_doujinstyle_worker.exe')
Assert-Throws { Test-DoujinShipEntries @('x64/foo_doujinstyle.dll', 'x64/helper.exe') }
Assert-Throws { Test-DoujinShipEntries @('x64/foo_doujinstyle.dll', 'tools/foo_doujinstyle_worker.exe') }
Assert-Throws { Test-DoujinShipEntries @('x64/foo_doujinstyle.dll', 'x64/publish_references.exe') }
Assert-Throws { Test-DoujinShipEntries @('x64/foo_doujinstyle.dll', 'x64/helper.py') }
Assert-Throws { Test-DoujinShipEntries @('x64/foo_doujinstyle.dll', 'python314.dll') }
Assert-Throws { Test-DoujinShipEntries @('x64/foo_doujinstyle.dll', 'tools/run.exe') }
Test-DoujinNoPython ([Text.Encoding]::ASCII.GetBytes('MZ native bytes only'))
Assert-Throws { Test-DoujinNoPython ([Text.Encoding]::ASCII.GetBytes('MZ imports PYTHON314.dll')) }
Assert-Throws { Test-DoujinNoPython ([Text.Encoding]::Unicode.GetBytes('runs python.exe')) }
Assert-Throws { Test-DoujinNoPython ([Text.Encoding]::ASCII.GetBytes('calls Py_Initialize')) }
$guardScratch = Join-Path ([IO.Path]::GetTempPath()) ([Guid]::NewGuid().ToString('n'))
New-Item -ItemType Directory -Path $guardScratch | Out-Null
try {
    Add-Type -AssemblyName System.IO.Compression
    $writePackage = {
        param([string]$Path, [hashtable]$Entries)
        $stream = [IO.File]::Open($Path, [IO.FileMode]::CreateNew)
        try {
            $zip = [IO.Compression.ZipArchive]::new($stream, [IO.Compression.ZipArchiveMode]::Create)
            try {
                foreach ($name in $Entries.Keys) {
                    $writer = $zip.CreateEntry($name).Open()
                    try { $bytes = [Text.Encoding]::ASCII.GetBytes($Entries[$name]); $writer.Write($bytes, 0, $bytes.Length) }
                    finally { $writer.Dispose() }
                }
            } finally { $zip.Dispose() }
        } finally { $stream.Dispose() }
    }
    $clean = Join-Path $guardScratch 'clean.fb2k-component'
    & $writePackage $clean @{ 'x64/foo_doujinstyle.dll' = 'MZ native'; 'LICENSE.unrar' = 'license' }
    Assert-DoujinShippedPackage -Package $clean
    $tainted = Join-Path $guardScratch 'tainted.fb2k-component'
    & $writePackage $tainted @{ 'x64/foo_doujinstyle.dll' = 'MZ loads python3.dll'; 'LICENSE.unrar' = 'license' }
    Assert-Throws { Assert-DoujinShippedPackage -Package $tainted }
    $worker = Join-Path $guardScratch 'worker.fb2k-component'
    & $writePackage $worker @{ 'x64/foo_doujinstyle.dll' = 'MZ native'; 'x64/foo_doujinstyle_worker.exe' = 'MZ native' }
    Assert-DoujinShippedPackage -Package $worker
    $taintedWorker = Join-Path $guardScratch 'tainted-worker.fb2k-component'
    & $writePackage $taintedWorker @{ 'x64/foo_doujinstyle.dll' = 'MZ native'; 'x64/foo_doujinstyle_worker.exe' = 'MZ runs python.exe' }
    Assert-Throws { Assert-DoujinShippedPackage -Package $taintedWorker }
} finally {
    Remove-Item -LiteralPath $guardScratch -Recurse -Force
}
Write-Host 'SHIP-GUARD contracts passed'
