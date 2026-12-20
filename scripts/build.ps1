[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')]
    [string]$Configuration = 'Release',
    [ValidateSet('x64', 'Win32', 'ARM64')]
    [string]$Platform = 'x64',
    [string]$OutputDirectory,
    [switch]$IncrementBuild,
    [switch]$BuildOnly,
    [string]$MSBuildPath
)

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path -LiteralPath (Split-Path -Parent $PSScriptRoot)).Path
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $repoRoot 'dist'
}

function Resolve-MSBuild([string]$ExplicitPath) {
    if (-not [string]::IsNullOrWhiteSpace($ExplicitPath)) {
        if (-not (Test-Path -LiteralPath $ExplicitPath -PathType Leaf)) {
            throw "Specified MSBuildPath not found: $ExplicitPath"
        }
        return (Resolve-Path -LiteralPath $ExplicitPath).Path
    }

    $vswhereCandidates = @()
    if (${env:ProgramFiles(x86)}) {
        $vswhereCandidates += Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    }
    $pf86 = [Environment]::GetFolderPath('ProgramFilesX86')
    if ($pf86) {
        $vswhereCandidates += Join-Path $pf86 'Microsoft Visual Studio\Installer\vswhere.exe'
    }
    $vswhereCmd = Get-Command vswhere.exe -ErrorAction SilentlyContinue
    if ($vswhereCmd) {
        $vswhereCandidates += $vswhereCmd.Source
    }

    $vswhere = $vswhereCandidates | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Leaf) } | Select-Object -First 1
    if ($vswhere) {
        $queries = @(
            @('-latest', '-products', '*', '-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-property', 'installationPath'),
            @('-latest', '-products', '*', '-requires', 'Microsoft.Component.MSBuild', '-property', 'installationPath'),
            @('-latest', '-products', '*', '-prerelease', '-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-property', 'installationPath'),
            @('-latest', '-products', '*', '-prerelease', '-requires', 'Microsoft.Component.MSBuild', '-property', 'installationPath')
        )
        foreach ($q in $queries) {
            $vsLines = @(& $vswhere @q)
            $vsExit = $LASTEXITCODE
            $vsPath = $vsLines | Where-Object { -not [string]::IsNullOrWhiteSpace($_) } | Select-Object -First 1
            if ($vsExit -eq 0 -and -not [string]::IsNullOrWhiteSpace($vsPath)) {
                $vsPath = $vsPath.Trim()
                foreach ($rel in @('MSBuild\Current\Bin\amd64\MSBuild.exe', 'MSBuild\Current\Bin\MSBuild.exe')) {
                    $candidate = Join-Path $vsPath $rel
                    if (Test-Path -LiteralPath $candidate -PathType Leaf) {
                        return $candidate
                    }
                }
            }
        }
    }

    if ($env:MSBUILD_EXE -and (Test-Path -LiteralPath $env:MSBUILD_EXE -PathType Leaf)) {
        return $env:MSBUILD_EXE
    }
    $msbuildCmd = Get-Command MSBuild.exe -ErrorAction SilentlyContinue
    if ($msbuildCmd) {
        return $msbuildCmd.Source
    }

    throw 'MSBuild.exe not found. Install Visual Studio 2022/2026 or Build Tools with Desktop development with C++.'
}

$msbuild = Resolve-MSBuild $MSBuildPath
$sln = Join-Path $repoRoot 'Responder by STA.slnx'
if (-not (Test-Path -LiteralPath $sln -PathType Leaf)) {
    throw "Solution file not found: $sln"
}

$preBuildUse = if ($IncrementBuild) { 'true' } else { 'false' }
Write-Output "Using MSBuild : $msbuild"
Write-Output "Configuration : $Configuration|$Platform (PreBuildEventUseInBuild=$preBuildUse)"

& $msbuild $sln /m "/p:Configuration=$Configuration" "/p:Platform=$Platform" "/p:PreBuildEventUseInBuild=$preBuildUse"
if ($LASTEXITCODE -ne 0) {
    throw "MSBuild failed with exit code $LASTEXITCODE."
}

$relOutDir = if ($Platform -eq 'Win32') { $Configuration } else { Join-Path $Platform $Configuration }
$exePath = Join-Path (Join-Path $repoRoot $relOutDir) 'Server.exe'
if (-not (Test-Path -LiteralPath $exePath -PathType Leaf)) {
    throw "Expected build output missing: $exePath"
}

if ($BuildOnly) {
    Write-Output "Built: $exePath"
    return
}

$resolvedOutDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
$artifactBase = if ($Configuration -eq 'Release') { "Responder-$Platform" } else { "Responder-$Platform-$Configuration" }
$distDir = Join-Path $resolvedOutDir $artifactBase
$zipPath = Join-Path $resolvedOutDir "$artifactBase.zip"

& (Join-Path $PSScriptRoot 'publish.ps1') -ExePath $exePath -DistDir $distDir -OutputPath $zipPath
