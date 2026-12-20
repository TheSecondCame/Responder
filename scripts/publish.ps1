[CmdletBinding()]
param(
    [string]$ExePath,
    [string]$DistDir,
    [string]$OutputPath,
    [switch]$SkipDistDir
)

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path -LiteralPath (Split-Path -Parent $PSScriptRoot)).Path
if ([string]::IsNullOrWhiteSpace($ExePath)) {
    $ExePath = Join-Path $repoRoot 'x64/Release/Server.exe'
}
if ([string]::IsNullOrWhiteSpace($DistDir)) {
    $DistDir = Join-Path $repoRoot 'dist/Responder-x64'
}
if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    $OutputPath = Join-Path $repoRoot 'dist/Responder-x64.zip'
}

function Assert-Asset([string]$Reference, [string]$Source, [string]$BaseDirectory) {
    $path = [Uri]::UnescapeDataString(($Reference -split '[?#]', 2)[0])
    if (-not $path -or $path -match '^(?:[a-z][a-z0-9+.-]*:|//)') { return }
    $directory = $BaseDirectory
    if ($path.StartsWith('/')) {
        $directory = $repoRoot
        $path = $path.TrimStart('/')
    }
    if (-not (Test-Path -LiteralPath (Join-Path $directory $path) -PathType Leaf)) {
        throw "Missing asset '$Reference' in $Source"
    }
}

$assets = Join-Path $repoRoot 'assets'
if (-not (Test-Path -LiteralPath $assets -PathType Container)) {
    throw "Missing required assets directory: $assets"
}
$aiExample = Join-Path $repoRoot 'data\ai.example.json'
if (-not (Test-Path -LiteralPath $aiExample -PathType Leaf)) {
    throw "Missing required AI example config: $aiExample"
}

$sourceFiles = @(Get-ChildItem (Join-Path $repoRoot 'Server') -Filter '*.cpp')
$sourceFiles += @(Get-ChildItem (Join-Path $assets 'js') -Filter '*.js')
if (Test-Path (Join-Path $assets 'templates')) {
    $sourceFiles += @(Get-ChildItem (Join-Path $assets 'templates') -Filter '*.html')
}
foreach ($file in $sourceFiles) {
    $source = Get-Content -LiteralPath $file.FullName -Raw -Encoding UTF8
    foreach ($match in [regex]::Matches($source, '["''](/assets/[^"''?#\r\n]+)')) {
        Assert-Asset $match.Groups[1].Value $file.Name $repoRoot
    }
}
if (Test-Path (Join-Path $assets 'editor')) {
    foreach ($edHtml in Get-ChildItem (Join-Path $assets 'editor') -Filter '*.html') {
        $edText = Get-Content -LiteralPath $edHtml.FullName -Raw -Encoding UTF8
        foreach ($match in [regex]::Matches($edText, '(?:src|href)=["'']([^"''?#\r\n]+)["'']', 'IgnoreCase')) {
            Assert-Asset $match.Groups[1].Value $edHtml.Name $edHtml.DirectoryName
        }
    }
}
foreach ($file in Get-ChildItem $assets -Recurse -Filter '*.css') {
    $source = Get-Content -LiteralPath $file.FullName -Raw -Encoding UTF8
    foreach ($match in [regex]::Matches($source, 'url\(\s*(?:"([^"]+)"|''([^'']+)''|([^)"'']+))\s*\)', 'IgnoreCase')) {
        $reference = ($match.Groups[1].Value + $match.Groups[2].Value + $match.Groups[3].Value).Trim()
        Assert-Asset $reference $file.Name $file.DirectoryName
    }
}

if (-not (Test-Path -LiteralPath $ExePath -PathType Leaf)) {
    throw "Executable not found: $ExePath. Run scripts/build.ps1 first or pass -ExePath."
}
$exe = Get-Item -LiteralPath $ExePath

$targetZip = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputPath)
if ([IO.Path]::GetExtension($targetZip) -ne '.zip') {
    throw 'OutputPath must end with .zip'
}
$zipParent = [IO.Path]::GetDirectoryName($targetZip)
if ([string]::IsNullOrWhiteSpace($zipParent)) {
    throw "Invalid OutputPath: $OutputPath"
}

$targetDist = $null
if (-not $SkipDistDir) {
    $targetDist = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($DistDir)
    $trimmedDist = $targetDist.TrimEnd('\', '/')
    $trimmedRoot = $repoRoot.TrimEnd('\', '/')
    $distRoot = [IO.Path]::GetPathRoot($targetDist).TrimEnd('\', '/')
    if ([string]::IsNullOrWhiteSpace($trimmedDist) -or $trimmedDist -ieq $distRoot -or $trimmedDist -ieq $trimmedRoot) {
        throw "Refusing unsafe DistDir path: $targetDist"
    }
}

New-Item -ItemType Directory -Path $zipParent -Force | Out-Null
$stage = Join-Path ([IO.Path]::GetTempPath()) ('responder_publish_' + [guid]::NewGuid().ToString('N'))
$tmpZip = Join-Path $zipParent (([guid]::NewGuid().ToString('N')) + '.zip')
try {
    New-Item -ItemType Directory -Path $stage -Force | Out-Null
    Copy-Item -LiteralPath $exe.FullName -Destination (Join-Path $stage 'Server.exe') -Force
    Copy-Item -LiteralPath $assets -Destination $stage -Recurse -Force
    $stageData = Join-Path $stage 'data'
    New-Item -ItemType Directory -Path $stageData -Force | Out-Null
    Copy-Item -LiteralPath $aiExample -Destination (Join-Path $stageData 'ai.example.json') -Force

    $bytes = (Get-ChildItem $stage -Recurse -File | Measure-Object -Property Length -Sum).Sum
    if ($bytes -gt 12000000) {
        throw "Unpacked deployment exceeds 12 MB: $bytes bytes"
    }

    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    # Always write POSIX forward-slash entry names so ZIPs extract cleanly on macOS/Linux even under PS 5.1.
    $stagePrefixLen = $stage.TrimEnd('\', '/').Length + 1
    $zipStream = [IO.File]::Open($tmpZip, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write)
    try {
        $archive = [IO.Compression.ZipArchive]::new($zipStream, [IO.Compression.ZipArchiveMode]::Create, $false)
        try {
            foreach ($stageFile in Get-ChildItem -LiteralPath $stage -Recurse -File) {
                $relPath = $stageFile.FullName.Substring($stagePrefixLen) -replace '\\', '/'
                [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $stageFile.FullName, $relPath, [IO.Compression.CompressionLevel]::Optimal) | Out-Null
            }
        } finally {
            $archive.Dispose()
        }
    } finally {
        $zipStream.Dispose()
    }
    $zipBytes = (Get-Item -LiteralPath $tmpZip).Length
    if ($zipBytes -gt 12000000) {
        throw "Deployment ZIP exceeds 12 MB: $zipBytes bytes"
    }

    if (-not $SkipDistDir) {
        New-Item -ItemType Directory -Path $targetDist -Force | Out-Null
        Copy-Item -LiteralPath (Join-Path $stage 'Server.exe') -Destination (Join-Path $targetDist 'Server.exe') -Force

        $distAssets = Join-Path $targetDist 'assets'
        if (Test-Path -LiteralPath $distAssets) {
            Remove-Item -LiteralPath $distAssets -Recurse -Force
        }
        Copy-Item -LiteralPath (Join-Path $stage 'assets') -Destination $distAssets -Recurse -Force

        $distData = Join-Path $targetDist 'data'
        New-Item -ItemType Directory -Path $distData -Force | Out-Null
        Copy-Item -LiteralPath (Join-Path $stageData 'ai.example.json') -Destination (Join-Path $distData 'ai.example.json') -Force
    }

    Move-Item -LiteralPath $tmpZip -Destination $targetZip -Force
    $zipSha256 = (Get-FileHash -LiteralPath $targetZip -Algorithm SHA256).Hash

    Write-Output "Published $targetZip ($zipBytes bytes ZIP, $bytes bytes unpacked)"
    if (-not $SkipDistDir) {
        Write-Output "Runnable Dir: $targetDist"
    }
    if ($exe.VersionInfo -and -not [string]::IsNullOrWhiteSpace($exe.VersionInfo.FileVersion)) {
        Write-Output "Version     : $($exe.VersionInfo.FileVersion)"
    }
    Write-Output "SHA256      : $zipSha256"
} finally {
    Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $tmpZip -Force -ErrorAction SilentlyContinue
}
