# Install only the x64 MSVC host tools used by Ruzino's CUDA build.
# Uses the local VS Installer catalog and Microsoft payload hashes.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$base = Join-Path $root 'build-tools/msvc-14.51'
$cache = Join-Path $base 'packages'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = (& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json |
       ConvertFrom-Json) | Select-Object -First 1
if (!$vs) { throw 'Install Visual Studio with x64 C++ tools first.' }
$manifest = Join-Path $env:ProgramData "Microsoft/VisualStudio/Packages/_Instances/$($vs.instanceId)/catalog.json"
$catalog = Get-Content -Raw -LiteralPath $manifest | ConvertFrom-Json -AsHashtable -Depth 120
New-Item -ItemType Directory -Path $cache -Force | Out-Null
foreach ($component in 'CRT.Headers','CRT.x64.Desktop','CRT.x64.Store','PGO.X64','Tools.HostX64.TargetX64','Tools.HostX64.TargetX64.Res') {
    $id = "Microsoft.VC.14.51.$component.base"
    $package = $catalog.packages | Where-Object {
        $_.id -eq $id -and (!$_.language -or $_.language -eq 'en-US')
    } | Select-Object -First 1
    if (!$package) { throw "$id unavailable in $manifest" }
    $payload = $package.payloads[0]
    $uri = [uri]$payload.url
    if ($uri.Host -ne 'download.visualstudio.microsoft.com' -or $uri.Scheme -ne 'https' -or
        $payload.sha256 -notmatch '^[0-9a-f]{64}$') { throw "Invalid payload for $id" }
    $file = Join-Path $cache "$id.vsix"
    if (!(Test-Path -LiteralPath $file) -or (Get-FileHash -LiteralPath $file).Hash -ne $payload.sha256) {
        curl.exe -fsSL --proto '=https' --retry 2 $payload.url -o $file
        if ($LASTEXITCODE) { throw "Could not download $id" }
    }
    if ((Get-FileHash -LiteralPath $file).Hash -ne $payload.sha256) { throw "SHA256 mismatch for $id" }
    # VSIX is a ZIP. A running vctip.exe can keep the compiler DLLs
    # locked after a build. Leave identical files (and timestamps) alone.
    $zip = [IO.Compression.ZipFile]::OpenRead($file)
    try {
        foreach ($entry in $zip.Entries) {
            if (!$entry.FullName.StartsWith('Contents/VC/') -or !$entry.Name) { continue }
            $target = [IO.Path]::GetFullPath((Join-Path $base $entry.FullName.Substring(9)))
            if (!$target.StartsWith("$base\VC\", [StringComparison]::OrdinalIgnoreCase)) {
                throw "Unexpected package path: $target"
            }
            if (Test-Path -LiteralPath $target -PathType Leaf) {
                $stream = $entry.Open()
                try { $expected = (Get-FileHash -InputStream $stream).Hash }
                finally { $stream.Dispose() }
                if ((Get-FileHash -LiteralPath $target).Hash -eq $expected) { continue }
            }
            [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target)) | Out-Null
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $target, $true)
        }
    } finally { $zip.Dispose() }
}
# nvcc validates this layout even in an initialized Developer Shell.
$aux = 'VC/Auxiliary/Build'
New-Item -ItemType Directory -Path "$base/$aux" -Force | Out-Null
foreach ($name in 'vcvars64.bat','vcvarsall.bat') {
    Copy-Item -LiteralPath "$($vs.installationPath)/$aux/$name" -Destination "$base/$aux"
}
$tools = "$base/VC/Tools/MSVC/14.51.36231"
foreach ($file in 'bin/Hostx64/x64/cl.exe','bin/Hostx64/x64/link.exe','include/vector','lib/x64/msvcprt.lib') {
    if (!(Test-Path -LiteralPath "$tools/$file")) { throw "Missing $tools/$file" }
}
Write-Host "Verified MSVC x64 toolset at $tools"
