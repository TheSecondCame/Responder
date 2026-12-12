[CmdletBinding()]
param([string]$OutputDirectory = (Join-Path $PSScriptRoot '../dist'))
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
if (!(Test-Path -LiteralPath $vswhere)) { throw 'Install Visual Studio Build Tools with Desktop development with C++.' }
$msbuild = & $vswhere -latest -products '*' -requires Microsoft.Component.MSBuild -find 'MSBuild\Current\Bin\amd64\MSBuild.exe' | Select-Object -First 1
if (!$msbuild) { throw 'x64 MSBuild not found.' }
& $msbuild (Join-Path $root 'Responder by STA.slnx') /m /p:Configuration=Release /p:Platform=x64 /p:PreBuildEventUseInBuild=false
if ($LASTEXITCODE -ne 0) { throw "MSBuild failed ($LASTEXITCODE)." }
$out = New-Item -ItemType Directory -Path $OutputDirectory -Force
$zip = Join-Path $out.FullName 'Responder-x64.zip'
& (Join-Path $root 'publish.ps1') -OutputPath $zip
$run = Join-Path $out.FullName ('Responder-x64-' + [guid]::NewGuid().ToString('N').Substring(0,8))
Expand-Archive -LiteralPath $zip -DestinationPath $run
Write-Host "Runnable directory: $run"
Write-Host "SHA256: $((Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash)"
