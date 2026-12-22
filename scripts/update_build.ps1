[CmdletBinding()]
param(
    [string]$Path
)

$ErrorActionPreference = 'Stop'

if ([string]::IsNullOrWhiteSpace($Path)) {
    $Path = Join-Path (Split-Path -Parent $PSScriptRoot) 'Server/build.h'
}

if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
    throw "[update_build] Missing build header: $Path"
}

$resolvedPath = (Resolve-Path -LiteralPath $Path).Path
$utf8Strict = [System.Text.UTF8Encoding]::new($false, $true)
$reader = [System.IO.StreamReader]::new($resolvedPath, $utf8Strict, $true)
try {
    $raw = $reader.ReadToEnd()
} finally {
    $reader.Dispose()
}

$match = [regex]::Match($raw, '(?m)^\s*#define\s+PROGRAM_BUILD\s+(\d+)\b')
if (-not $match.Success) {
    throw "[update_build] Failed to parse PROGRAM_BUILD in $resolvedPath; leaving file unchanged."
}

$build = 0
if (-not [int]::TryParse($match.Groups[1].Value, [ref]$build) -or $build -le 0) {
    throw "[update_build] Invalid PROGRAM_BUILD value '$($match.Groups[1].Value)' in $resolvedPath; leaving file unchanged."
}

$nextBuild = $build + 1
$newContent = @(
    "// Build $nextBuild",
    '// build.h : 定义程序Build信息',
    '',
    '// 版权声明：',
    '// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.',
    '',
    '#ifndef _RES_BUILD_',
    '#define _RES_BUILD_',
    '',
    "#define PROGRAM_BUILD $nextBuild",
    "#define PROGRAM_BUILD_S `"$nextBuild`"",
    '',
    '#endif',
    ''
) -join "`r`n"

$parentDir = [System.IO.Path]::GetDirectoryName($resolvedPath)
$tmpPath = Join-Path $parentDir ('.build.h.' + [guid]::NewGuid().ToString('N') + '.tmp')
try {
    [System.IO.File]::WriteAllText($tmpPath, $newContent, [System.Text.UTF8Encoding]::new($false))
    try {
        [System.IO.File]::Replace($tmpPath, $resolvedPath, $null, $true)
    } catch {
        Move-Item -LiteralPath $tmpPath -Destination $resolvedPath -Force
    }
} finally {
    if (Test-Path -LiteralPath $tmpPath) {
        Remove-Item -LiteralPath $tmpPath -Force -ErrorAction SilentlyContinue
    }
}

Write-Output "[update_build] Updated $resolvedPath to Build $nextBuild"
