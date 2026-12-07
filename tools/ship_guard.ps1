# What a package may ship (owner direction 2026-12-04: "Anything Python should be caught in
# CI/CD"): the component DLL for each architecture, the catalog worker beside it (#179) and license
# texts, and no shipped binary may carry a Python runtime or interpreter hooks. native/build.ps1
# asserts this on every package.

function Test-DoujinShipEntries([string[]]$Names) {
    foreach ($name in $Names) {
        if ($name -cnotmatch '^((x64|arm64ec)/)?(foo_doujinstyle\.dll|foo_doujinstyle_worker\.exe)$' -and
            $name -cnotmatch '^LICENSE\.[A-Za-z0-9.-]+$') {
            throw "Package entry not allowed to ship: $name"
        }
    }
}

function Test-DoujinNoPython([byte[]]$Bytes) {
    # Both encodings a binary would name a Python DLL, executable or entry point in.
    foreach ($encoding in @([Text.Encoding]::ASCII, [Text.Encoding]::Unicode)) {
        $text = $encoding.GetString($Bytes)
        if ($text.IndexOf('python', [StringComparison]::OrdinalIgnoreCase) -ge 0 -or
            $text.IndexOf('Py_Initialize', [StringComparison]::Ordinal) -ge 0) {
            throw 'Shipped binary references Python.'
        }
    }
}

function Assert-DoujinShippedPackage([string]$Package) {
    Add-Type -AssemblyName System.IO.Compression
    $stream = [IO.File]::OpenRead($Package)
    try {
        $zip = [IO.Compression.ZipArchive]::new($stream, [IO.Compression.ZipArchiveMode]::Read)
        try {
            Test-DoujinShipEntries @($zip.Entries | ForEach-Object { $_.FullName })
            foreach ($entry in $zip.Entries) {
                if ($entry.FullName -notlike '*.dll' -and $entry.FullName -notlike '*.exe') { continue }
                $reader = $entry.Open()
                try {
                    $buffer = [IO.MemoryStream]::new()
                    $reader.CopyTo($buffer)
                    Test-DoujinNoPython $buffer.ToArray()
                } finally { $reader.Dispose() }
            }
        } finally { $zip.Dispose() }
    } finally { $stream.Dispose() }
}
