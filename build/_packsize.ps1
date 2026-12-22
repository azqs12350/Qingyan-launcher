$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.IO.Compression

function Measure-Deflate([string]$root) {
    $files = Get-ChildItem -LiteralPath $root -Recurse -File -ErrorAction SilentlyContinue
    $raw = ($files | Measure-Object Length -Sum).Sum
    $buf = New-Object byte[] 262144
    $ms = New-Object System.IO.MemoryStream
    $totalOut = 0L
    foreach ($f in $files) {
        $ms.SetLength(0); $ms.Position = 0
        $ds = New-Object System.IO.Compression.DeflateStream($ms, [System.IO.Compression.CompressionLevel]::Optimal, $true)
        $fs = [System.IO.File]::OpenRead($f.FullName)
        try { while (($n = $fs.Read($buf, 0, $buf.Length)) -gt 0) { $ds.Write($buf, 0, $n) } }
        finally { $fs.Dispose(); $ds.Dispose() }
        $totalOut += $ms.Length
    }
    $ms.Dispose()
    "{0} -> raw {1:N1} MB, deflate {2:N1} MB ({3}%)" -f $root, ($raw/1MB), ($totalOut/1MB), [math]::Round($totalOut/$raw*100,0)
}

Measure-Deflate $args[0]