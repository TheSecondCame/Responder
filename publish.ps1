[CmdletBinding()]
param(
    [string]$ExePath,
    [string]$OutputPath,
    [string]$DistDir,
    [switch]$SkipDistDir
)

$ErrorActionPreference = 'Stop'

if ([string]::IsNullOrWhiteSpace($ExePath)) {
    $ExePath = Join-Path $PSScriptRoot 'x64/Release/Server.exe'
}
if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    $OutputPath = Join-Path $PSScriptRoot 'Responder-x64.zip'
}
if ([string]::IsNullOrWhiteSpace($DistDir)) {
    $DistDir = Join-Path $PSScriptRoot 'dist/Responder-x64'
}

& (Join-Path $PSScriptRoot 'scripts/publish.ps1') `
    -ExePath $ExePath `
    -DistDir $DistDir `
    -OutputPath $OutputPath `
    -SkipDistDir:$SkipDistDir
