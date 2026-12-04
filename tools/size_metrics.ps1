# Size report printed by every build: per-binary PE section sizes and the component package's
# entries (size and compressed size), as SIZE-METRIC lines. No Python; .NET only.

function Get-DoujinPeSections([byte[]]$Bytes) {
    # The PE signature at e_lfanew is the check (the MZ stub is not needed to read sections).
    if ($Bytes.Length -lt 0x40) { throw 'Not a PE image.' }
    $pe = [BitConverter]::ToInt32($Bytes, 0x3C)
    if ($pe -lt 0 -or $pe + 24 -gt $Bytes.Length -or
        [Text.Encoding]::ASCII.GetString($Bytes, $pe, 4) -ne "PE`0`0") { throw 'Not a PE image.' }
    $count = [BitConverter]::ToUInt16($Bytes, $pe + 6)
    $optional = [BitConverter]::ToUInt16($Bytes, $pe + 20)
    $table = $pe + 24 + $optional
    if ($table + 40 * $count -gt $Bytes.Length) { throw 'Truncated PE section table.' }
    for ($i = 0; $i -lt $count; $i++) {
        $o = $table + 40 * $i
        [pscustomobject]@{
            name    = [Text.Encoding]::ASCII.GetString($Bytes, $o, 8).TrimEnd([char]0)
            virtual = [BitConverter]::ToUInt32($Bytes, $o + 8)
            raw     = [BitConverter]::ToUInt32($Bytes, $o + 16)
        }
    }
}

function Get-DoujinSizeMetrics([string[]]$Binaries, [string]$Package, [string]$Architecture) {
    foreach ($binary in $Binaries) {
        $bytes = [IO.File]::ReadAllBytes($binary)
        $sections = @(Get-DoujinPeSections $bytes | ForEach-Object { "$($_.name)=$($_.raw)" })
        "SIZE-METRIC arch=$Architecture file=$([IO.Path]::GetFileName($binary)) bytes=$($bytes.Length) $($sections -join ' ')"
    }
    if ($Package) {
        Add-Type -AssemblyName System.IO.Compression
        $stream = [IO.File]::OpenRead($Package)
        try {
            $zip = [IO.Compression.ZipArchive]::new($stream, [IO.Compression.ZipArchiveMode]::Read)
            try {
                foreach ($entry in $zip.Entries) {
                    "SIZE-METRIC package_entry=$($entry.FullName) bytes=$($entry.Length) compressed=$($entry.CompressedLength)"
                }
            } finally { $zip.Dispose() }
        } finally { $stream.Dispose() }
        "SIZE-METRIC package=$([IO.Path]::GetFileName($Package)) bytes=$((Get-Item -LiteralPath $Package).Length)"
    }
}
