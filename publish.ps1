[CmdletBinding()]
param(
    [string]$ExePath = (Join-Path $PSScriptRoot 'x64/Release/Server.exe'),
    [string]$OutputPath = (Join-Path $PSScriptRoot 'Responder-x64.zip'),
    [string]$DistDir = (Join-Path $PSScriptRoot 'dist/Responder-x64'),
    [switch]$SkipDistDir
)

$ErrorActionPreference = 'Stop'

& (Join-Path $PSScriptRoot 'scripts/publish.ps1') `
    -ExePath $ExePath `
    -DistDir $DistDir `
    -OutputPath $OutputPath `
    -SkipDistDir:$SkipDistDir
