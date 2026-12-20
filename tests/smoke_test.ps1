param(
    [string]$ExePath = ".\x64\Release\Server.exe",
    [string]$AssetsDir = ".\assets",
    [int]$Port = 8087,
    [int]$ExpectedBuild = 0,
    [switch]$VerifyPeOnly
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path $ExePath)) {
    throw "Executable not found: $ExePath"
}

$resolvedExe = (Resolve-Path $ExePath).Path

if ($ExpectedBuild -le 0) {
    $repoBuildHeader = Join-Path (Split-Path -Parent $PSScriptRoot) "Server\build.h"
    if (Test-Path -LiteralPath $repoBuildHeader -PathType Leaf) {
        $buildHeaderText = Get-Content -LiteralPath $repoBuildHeader -Raw -Encoding UTF8
        if ($buildHeaderText -match '(?m)^\s*#define\s+PROGRAM_BUILD\s+(\d+)\b') {
            $ExpectedBuild = [int]$Matches[1]
        }
    }
}

function Assert-GuiX64Pe([string]$Path) {
    $stream = [System.IO.File]::Open($Path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::Read)
    try {
        $reader = New-Object System.IO.BinaryReader($stream)
        if ($stream.Length -lt 64) {
            throw "PE validation failed: file too small ($($stream.Length) bytes): $Path"
        }
        $dosMagic = $reader.ReadUInt16()
        if ($dosMagic -ne 0x5A4D) {
            throw ("PE validation failed: invalid DOS magic 0x{0:X4} in {1}" -f $dosMagic, $Path)
        }
        $stream.Seek(0x3C, [System.IO.SeekOrigin]::Begin) | Out-Null
        $peOffset = $reader.ReadUInt32()
        if ([int64]$peOffset + 94 -gt $stream.Length) {
            throw "PE validation failed: truncated PE header at offset $peOffset in $Path"
        }
        $stream.Seek($peOffset, [System.IO.SeekOrigin]::Begin) | Out-Null
        $peSig = $reader.ReadUInt32()
        if ($peSig -ne 0x00004550) {
            throw ("PE validation failed: invalid PE signature 0x{0:X8} in {1}" -f $peSig, $Path)
        }
        $machine = $reader.ReadUInt16()
        if ($machine -ne 0x8664) {
            throw ("Expected x64 PE machine (0x8664), got 0x{0:X4} in {1}" -f $machine, $Path)
        }
        $stream.Seek($peOffset + 20, [System.IO.SeekOrigin]::Begin) | Out-Null
        $sizeOfOptionalHeader = $reader.ReadUInt16()
        if ($sizeOfOptionalHeader -lt 70 -or ([int64]$peOffset + 24 + $sizeOfOptionalHeader -gt $stream.Length)) {
            throw "PE validation failed: invalid OptionalHeader size ($sizeOfOptionalHeader) in $Path"
        }
        $stream.Seek($peOffset + 24, [System.IO.SeekOrigin]::Begin) | Out-Null
        $optMagic = $reader.ReadUInt16()
        if ($optMagic -ne 0x020B) {
            throw ("Expected PE32+ (0x020B) optional header, got 0x{0:X4} in {1}" -f $optMagic, $Path)
        }
        $stream.Seek($peOffset + 24 + 68, [System.IO.SeekOrigin]::Begin) | Out-Null
        $subsystem = $reader.ReadUInt16()
        if ($subsystem -ne 2) {
            throw ("Expected Windows GUI PE subsystem (2), got $subsystem in $Path")
        }
        Write-Host ("PE verified: machine=0x{0:X4} (x64), magic=0x{1:X4} (PE32+), subsystem={2} (Windows GUI)" -f $machine, $optMagic, $subsystem)
    } finally {
        $stream.Dispose()
    }
}

function Get-EmbeddedManifestXml([string]$Path) {
    if (-not ([System.Management.Automation.PSTypeName]'ResponderPeResourceReader').Type) {
        Add-Type -TypeDefinition @"
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

public static class ResponderPeResourceReader {
    private const uint LOAD_LIBRARY_AS_DATAFILE = 0x00000002;

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr LoadLibraryExW(string lpFileName, IntPtr hFile, uint dwFlags);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool FreeLibrary(IntPtr hModule);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr FindResourceW(IntPtr hModule, IntPtr lpName, IntPtr lpType);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr LoadResource(IntPtr hModule, IntPtr hResInfo);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr LockResource(IntPtr hResData);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern uint SizeofResource(IntPtr hModule, IntPtr hResInfo);

    public static byte[] ReadResourceBytes(string path, int resourceId, int resourceType) {
        IntPtr hMod = LoadLibraryExW(path, IntPtr.Zero, LOAD_LIBRARY_AS_DATAFILE);
        if (hMod == IntPtr.Zero) {
            throw new Win32Exception(Marshal.GetLastWin32Error(), "LoadLibraryExW failed");
        }
        try {
            IntPtr hRes = FindResourceW(hMod, (IntPtr)resourceId, (IntPtr)resourceType);
            if (hRes == IntPtr.Zero) {
                throw new Win32Exception(Marshal.GetLastWin32Error(), "Embedded resource not found");
            }
            uint size = SizeofResource(hMod, hRes);
            if (size == 0) {
                throw new Win32Exception(Marshal.GetLastWin32Error(), "Embedded resource is empty");
            }
            IntPtr hData = LoadResource(hMod, hRes);
            if (hData == IntPtr.Zero) {
                throw new Win32Exception(Marshal.GetLastWin32Error(), "LoadResource failed");
            }
            IntPtr ptr = LockResource(hData);
            if (ptr == IntPtr.Zero) {
                throw new Win32Exception(Marshal.GetLastWin32Error(), "LockResource failed");
            }
            byte[] bytes = new byte[size];
            Marshal.Copy(ptr, bytes, 0, (int)size);
            return bytes;
        } finally {
            FreeLibrary(hMod);
        }
    }
}
"@
    }
    $bytes = [ResponderPeResourceReader]::ReadResourceBytes($Path, 1, 24)
    return [System.Text.Encoding]::UTF8.GetString($bytes).TrimStart([char]0xFEFF)
}

function Assert-VersionAndManifest([string]$Path, [int]$BuildNumber) {
    $vi = (Get-Item -LiteralPath $Path).VersionInfo
    $expectedPattern = '^2\.0 Beta 5 Build (\d+)$'
    if ($vi.FileVersion -notmatch $expectedPattern) {
        throw "Expected FileVersion matching '2.0 Beta 5 Build N', got '$($vi.FileVersion)' in $Path"
    }
    $actualBuild = [int]$Matches[1]
    if ($BuildNumber -gt 0 -and $actualBuild -ne $BuildNumber) {
        throw "Expected FileVersion build $BuildNumber, got '$($vi.FileVersion)' in $Path"
    }
    $expectedVersion = "2.0 Beta 5 Build $actualBuild"
    if ($vi.ProductVersion -ne $expectedVersion) {
        throw "Expected ProductVersion '$expectedVersion', got '$($vi.ProductVersion)' in $Path"
    }
    if ($vi.FileMajorPart -ne 2 -or $vi.FileMinorPart -ne 0 -or $vi.FileBuildPart -ne 5 -or $vi.FilePrivatePart -ne $actualBuild) {
        throw "Unexpected numeric FileVersion $($vi.FileMajorPart).$($vi.FileMinorPart).$($vi.FileBuildPart).$($vi.FilePrivatePart) in $Path"
    }
    if ($vi.ProductName -ne "Responder") {
        throw "Expected ProductName 'Responder', got '$($vi.ProductName)' in $Path"
    }

    $verScratch = Join-Path $env:TEMP ("responder_ver_" + [guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Path $verScratch | Out-Null
    try {
        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = $Path
        $psi.Arguments = "--version"
        $psi.WorkingDirectory = $verScratch
        $psi.UseShellExecute = $false
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
        $psi.CreateNoWindow = $true
        $p = [System.Diagnostics.Process]::Start($psi)
        $stdout = $p.StandardOutput.ReadToEnd()
        $stderr = $p.StandardError.ReadToEnd()
        if (-not $p.WaitForExit(10000)) {
            $p.Kill()
            throw "$Path --version timed out"
        }
        if ($p.ExitCode -ne 0) {
            throw "$Path --version exited with code $($p.ExitCode): $stderr"
        }
        $cliVer = $stdout.Trim()
        if ($cliVer -ne $expectedVersion) {
            throw "Expected --version output '$expectedVersion', got '$cliVer'"
        }
        if ((Test-Path (Join-Path $verScratch "data")) -or (Test-Path (Join-Path $verScratch "server.log"))) {
            throw "--version unexpectedly created data/ or server.log in working directory"
        }
    } finally {
        Remove-Item -LiteralPath $verScratch -Recurse -Force -ErrorAction SilentlyContinue
    }

    $manifestText = Get-EmbeddedManifestXml $Path
    if ($manifestText -notmatch 'level\s*=\s*"asInvoker"') {
        throw "Embedded manifest missing requestedExecutionLevel asInvoker:`n$manifestText"
    }
    if ($manifestText -notmatch 'PerMonitorV2' -or $manifestText -notmatch 'true/pm') {
        throw "Embedded manifest missing PerMonitorV2 / true/pm DPI awareness:`n$manifestText"
    }
    if ($manifestText -notmatch '8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a') {
        throw "Embedded manifest missing Windows 10/11 supportedOS GUID:`n$manifestText"
    }
    if ($manifestText -notmatch 'Microsoft\.Windows\.Common-Controls' -or $manifestText -notmatch '6\.0\.0\.0') {
        throw "Embedded manifest missing Microsoft.Windows.Common-Controls v6:`n$manifestText"
    }

    Write-Host "Version & manifest verified: '$expectedVersion', asInvoker, PerMonitorV2, Common-Controls 6.0"
}

Add-Type -AssemblyName System.Net.Http

function Invoke-JsonPost {
    param(
        [string]$Uri,
        [string]$Body = "",
        [hashtable]$Headers = @{},
        [Microsoft.PowerShell.Commands.WebRequestSession]$WebSession = $null
    )
    $handler = New-Object System.Net.Http.HttpClientHandler
    if ($WebSession) {
        $handler.UseCookies = $true
        $handler.CookieContainer = $WebSession.Cookies
    } else {
        $handler.UseCookies = $false
    }
    $client = New-Object System.Net.Http.HttpClient($handler)
    try {
        foreach ($k in $Headers.Keys) {
            $client.DefaultRequestHeaders.TryAddWithoutValidation($k, [string]$Headers[$k]) | Out-Null
        }
        $content = New-Object System.Net.Http.StringContent($Body, [System.Text.Encoding]::UTF8, "application/x-www-form-urlencoded")
        $resp = $client.PostAsync($Uri, $content).GetAwaiter().GetResult()
        $statusCode = [int]$resp.StatusCode
        $rawBody = $resp.Content.ReadAsStringAsync().GetAwaiter().GetResult()
    } finally {
        $client.Dispose()
    }
    if ([string]::IsNullOrWhiteSpace($rawBody)) {
        throw "Empty JSON response from POST $Uri (HTTP $statusCode)"
    }
    $parsed = $null
    try {
        $parsed = $rawBody | ConvertFrom-Json
    } catch {
        throw "Expected JSON response from POST $Uri (HTTP $statusCode), got: $rawBody"
    }
    if ($null -eq $parsed) {
        throw "Parsed null JSON from POST $Uri (HTTP $statusCode), got: $rawBody"
    }
    return [PSCustomObject]@{
        StatusCode = $statusCode
        Json       = $parsed
        Raw        = $rawBody
    }
}

Assert-GuiX64Pe $resolvedExe
Assert-VersionAndManifest $resolvedExe $ExpectedBuild

# Print dumpbin summary as an additional diagnostic when available
$dumpbin = Get-Command dumpbin.exe -ErrorAction SilentlyContinue
if ($dumpbin) {
    $headers = & $dumpbin.Source /headers $resolvedExe | Out-String
    Write-Host "=== PE Headers (summary) ==="
    ($headers -split "`r?`n" | Select-String -Pattern "machine|subsystem|entry point") | ForEach-Object {
        Write-Host $_.Line.Trim()
    }
    if ($headers -notmatch "x64") {
        throw "Expected x64 PE binary (dumpbin)"
    }
    if ($headers -notmatch "Windows GUI") {
        throw "Expected Windows GUI subsystem (dumpbin)"
    }
}

if ($VerifyPeOnly) {
    return
}

if (-not (Test-Path $AssetsDir)) {
    throw "Assets directory not found: $AssetsDir"
}
$resolvedAssets = (Resolve-Path $AssetsDir).Path


# QA: exercise the actual GUI executable (not --console) from a fresh deployment copy.
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class ResponderGuiQa {
    [DllImport("user32.dll", SetLastError=true)] public static extern IntPtr GetDlgItem(IntPtr parent, int id);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr hwnd);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassNameW(IntPtr hwnd, StringBuilder name, int max);
    [DllImport("user32.dll", SetLastError=true)] public static extern IntPtr SendMessageTimeoutW(IntPtr hwnd, uint msg, UIntPtr wp, IntPtr lp, uint flags, uint timeout, out UIntPtr result);
    public static void Command(IntPtr parent, int buttonId) {
        IntPtr control = GetDlgItem(parent, buttonId);
        if (control == IntPtr.Zero || !IsWindowVisible(control) || !IsWindowEnabled(control))
            throw new Exception("GUI control unavailable: " + buttonId);
        UIntPtr result;
        if (SendMessageTimeoutW(parent, 0x111, (UIntPtr)(uint)buttonId, control, 2, 3000, out result) == IntPtr.Zero)
            throw new Exception("GUI did not process command: " + buttonId);
    }
}
"@
$guiScratch = Join-Path $env:TEMP ("Responder GUI 测试 " + [guid]::NewGuid().ToString("N"))
$guiProc = $null
function Wait-ResponderQa([scriptblock]$Check, [string]$FailureMessage) {
    $until = (Get-Date).AddSeconds(20)
    do {
        $guiProc.Refresh()
        if ($guiProc.HasExited) { throw "GUI exited prematurely: $($guiProc.ExitCode)" }
        if (& $Check) { return }
        Start-Sleep -Milliseconds 200
    } while ((Get-Date) -lt $until)
    throw $FailureMessage
}
try {
    New-Item -ItemType Directory -Path $guiScratch | Out-Null
    $guiExe = Join-Path $guiScratch "Server.exe"
    Copy-Item -LiteralPath $resolvedExe -Destination $guiExe
    Copy-Item -LiteralPath $resolvedAssets -Destination (Join-Path $guiScratch "assets") -Recurse
    $baseUrlGui = "http://127.0.0.1:$Port"
    $guiProc = Start-Process -FilePath $guiExe -ArgumentList @("--port", "$Port") -WorkingDirectory $env:TEMP -PassThru
    Wait-ResponderQa {
        $handle = $guiProc.MainWindowHandle
        if ($handle -eq [IntPtr]::Zero) { return $false }
        $class = [Text.StringBuilder]::new(128)
        [void][ResponderGuiQa]::GetClassNameW($handle, $class, $class.Capacity)
        return ($class.ToString() -eq "ResponderManagerWnd" -and [ResponderGuiQa]::IsWindowVisible($handle))
    } "Default GUI main window was not created"
    $guiHandle = $guiProc.MainWindowHandle
    Write-Host "GUI main window visible; clean deployment in a Unicode path opened correctly."
    foreach ($tab in @(@{Id=1101; Child=1114}, @{Id=1102; Child=1107}, @{Id=1103; Child=1112}, @{Id=1100; Child=1010})) {
        [ResponderGuiQa]::Command($guiHandle, $tab.Id)
        $child = [ResponderGuiQa]::GetDlgItem($guiHandle, $tab.Child)
        if ($child -eq [IntPtr]::Zero -or -not [ResponderGuiQa]::IsWindowVisible($child)) {
            throw "GUI tab failed to display its content: $($tab.Id)"
        }
    }
    Write-Host "GUI service, problems, matches, settings tabs passed."
    for ($cycle = 1; $cycle -le 2; $cycle++) {
        [ResponderGuiQa]::Command($guiHandle, 1010)
        Wait-ResponderQa {
            try {
                $page = Invoke-WebRequest -Uri "$baseUrlGui/" -UseBasicParsing -TimeoutSec 2
                return ($page.StatusCode -eq 200 -and $page.Content -match "Responder" -and [ResponderGuiQa]::IsWindowEnabled([ResponderGuiQa]::GetDlgItem($guiHandle, 1011)))
            } catch { return $false }
        } "GUI service failed to become available (cycle $cycle)"
        [ResponderGuiQa]::Command($guiHandle, 1011)
        Wait-ResponderQa {
            if (-not [ResponderGuiQa]::IsWindowEnabled([ResponderGuiQa]::GetDlgItem($guiHandle, 1010))) { return $false }
            $listener = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, $Port)
            try { $listener.Start(); return $true } catch { return $false } finally { $listener.Stop() }
        } "GUI service failed to release port (cycle $cycle)"
        Write-Host "GUI service start/HTTP/stop cycle $cycle passed."
    }
    if (-not $guiProc.CloseMainWindow()) { throw "GUI close request failed" }
    if (-not $guiProc.WaitForExit(10000)) { throw "GUI did not exit cleanly" }
    if ($guiProc.ExitCode -ne 0) { throw "GUI exited with code $($guiProc.ExitCode)" }
    if (-not (Test-Path -LiteralPath (Join-Path $guiScratch "server.log"))) { throw "GUI failed to create its log in the application directory" }
    Write-Host "GUI clean shutdown and exe-relative logs passed."
} catch {
    $guiLog = Join-Path $guiScratch "server.log"
    if (Test-Path -LiteralPath $guiLog) { Get-Content -LiteralPath $guiLog -Encoding UTF8 | Write-Host }
    throw
} finally {
    if ($guiProc -and -not $guiProc.HasExited) {
        Stop-Process -Id $guiProc.Id -Force -ErrorAction SilentlyContinue
        [void]$guiProc.WaitForExit(5000)
    }
    Remove-Item -LiteralPath $guiScratch -Recurse -Force -ErrorAction SilentlyContinue
}

# Fail fast if the target TCP port is already bound before starting Server.exe
try {
    $probeListener = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, $Port)
    $probeListener.Start()
    $probeListener.Stop()
} catch {
    throw "Port $Port is already in use before starting smoke test: $($_.Exception.Message)"
}

$staging = Join-Path $env:TEMP ("responder_smoke_" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $staging | Out-Null

$proc = $null
try {
    $stagedExe = Join-Path $staging "Server.exe"
    Copy-Item $resolvedExe $stagedExe -Force
    Copy-Item $resolvedAssets (Join-Path $staging "assets") -Recurse -Force
    $bundledAiExample = Join-Path (Split-Path $resolvedAssets -Parent) "data\ai.example.json"
    if (Test-Path -LiteralPath $bundledAiExample -PathType Leaf) {
        New-Item -ItemType Directory -Path (Join-Path $staging "data") -Force | Out-Null
        Copy-Item -LiteralPath $bundledAiExample (Join-Path $staging "data\ai.example.json") -Force
    }

    $logPath = Join-Path $staging "server.log"
    $stdoutPath = Join-Path $staging "stdout.log"
    $stderrPath = Join-Path $staging "stderr.log"

    $proc = Start-Process -FilePath $stagedExe `
        -ArgumentList @("--console", "--port", "$Port") `
        -WorkingDirectory $staging `
        -RedirectStandardOutput $stdoutPath `
        -RedirectStandardError $stderrPath `
        -PassThru

    $pin = $null
    $listening = $false
    $deadline = (Get-Date).AddSeconds(20)
    while ((Get-Date) -lt $deadline) {
        if ($proc.HasExited) {
            $logDump = if (Test-Path $logPath) { Get-Content $logPath -Raw -Encoding UTF8 } else { "<no server.log>" }
            throw "Server.exe exited prematurely with code $($proc.ExitCode). Log:`n$logDump"
        }

        if (Test-Path $stdoutPath) {
            $stdoutText = Get-Content $stdoutPath -Raw -Encoding UTF8
            if (-not $pin -and $stdoutText -match "PIN code for login:\s*(\d{6})") {
                $pin = $Matches[1]
            }
        }
        if (Test-Path $logPath) {
            $logText = Get-Content $logPath -Raw -Encoding UTF8
            if ($logText -match "PIN code for login:\s*\d{6}") {
                throw "server.log leaked initial plaintext PIN!"
            }
            if ($logText -match "Starting server on port\s+$Port") {
                try {
                    $client = New-Object System.Net.Sockets.TcpClient
                    $ar = $client.BeginConnect("127.0.0.1", $Port, $null, $null)
                    if ($ar.AsyncWaitHandle.WaitOne(200)) {
                        $client.EndConnect($ar)
                        $client.Close()
                        $listening = $true
                        break
                    }
                    $client.Close()
                } catch {
                }
            }
        }
        Start-Sleep -Milliseconds 200
    }

    if (-not $listening -or -not $pin) {
        $logDump = if (Test-Path $logPath) { Get-Content $logPath -Raw -Encoding UTF8 } else { "<no server.log>" }
        throw "Timed out waiting for server on port $Port (listening=$listening, pin=$pin). Log:`n$logDump"
    }

    # Verify a second --console Server.exe fails fast with non-zero exit code on port conflict
    $conflictStaging = Join-Path $staging "conflict_check"
    New-Item -ItemType Directory -Path $conflictStaging | Out-Null
    Copy-Item $resolvedAssets (Join-Path $conflictStaging "assets") -Recurse -Force
    $conflictProc = Start-Process -FilePath $stagedExe `
        -ArgumentList @("--console", "--port", "$Port") `
        -WorkingDirectory $conflictStaging `
        -RedirectStandardOutput (Join-Path $conflictStaging "out.log") `
        -RedirectStandardError (Join-Path $conflictStaging "err.log") `
        -PassThru
    if (-not $conflictProc.WaitForExit(10000)) {
        Stop-Process -Id $conflictProc.Id -Force -ErrorAction SilentlyContinue
        throw "Second --console instance hung instead of failing on occupied port"
    }
    if ($conflictProc.ExitCode -eq 0) {
        throw "Second --console instance unexpectedly exited with code 0 despite port conflict!"
    }

    $baseUrl = "http://127.0.0.1:$Port"

    $rWelcome = Invoke-WebRequest -Uri "$baseUrl/" -UseBasicParsing
    if ($rWelcome.StatusCode -ne 200 -or $rWelcome.Content -notmatch "Responder") {
        throw "GET / failed validation"
    }

    $rStart = Invoke-WebRequest -Uri "$baseUrl/start" -UseBasicParsing
    if ($rStart.StatusCode -ne 200) {
        throw "GET /start returned $($rStart.StatusCode)"
    }

    $rAsset = Invoke-WebRequest -Uri "$baseUrl/assets/css/style.css" -UseBasicParsing
    if ($rAsset.StatusCode -ne 200) {
        throw "GET /assets/css/style.css returned $($rAsset.StatusCode)"
    }
    if ([string]$rAsset.Headers["Cache-Control"] -notmatch "no-cache") {
        throw "Expected Cache-Control: no-cache for /assets/css/style.css, got '$($rAsset.Headers['Cache-Control'])'"
    }

    $rUnauth = Invoke-WebRequest -Uri "$baseUrl/main" -UseBasicParsing
    if ($rUnauth.Content -notmatch 'window\.location\.href\s*=\s*"/"') {
        throw "Expected unauthenticated /main to redirect to /"
    }

    $loginHandler = New-Object System.Net.Http.HttpClientHandler
    $loginHandler.AllowAutoRedirect = $false
    $loginHandler.UseCookies = $false
    $loginClient = New-Object System.Net.Http.HttpClient($loginHandler)
    $token = $null
    try {
        $loginBody = New-Object System.Net.Http.StringContent("pin=$pin", [System.Text.Encoding]::UTF8, "application/x-www-form-urlencoded")
        $loginResp = $loginClient.PostAsync("$baseUrl/start", $loginBody).GetAwaiter().GetResult()
        if ([int]$loginResp.StatusCode -ne 302) {
            throw "Expected HTTP 302 from POST /start login, got $([int]$loginResp.StatusCode)"
        }
        if ($loginResp.Headers.Contains("Set-Cookie")) {
            $cookieStr = ($loginResp.Headers.GetValues("Set-Cookie")) -join "; "
            if ($cookieStr -notmatch "HttpOnly" -or $cookieStr -notmatch "SameSite=Lax") {
                throw "Login Set-Cookie missing HttpOnly or SameSite=Lax: $cookieStr"
            }
            if ($cookieStr -match "token=([A-Za-z0-9]+)") {
                $token = $Matches[1]
            }
        }
    } finally {
        $loginClient.Dispose()
    }
    if (-not $token) {
        throw "Failed to extract HttpOnly session token from POST /start Set-Cookie header"
    }

    $webSession = New-Object Microsoft.PowerShell.Commands.WebRequestSession
    $webSession.Cookies.Add((New-Object System.Net.Cookie("token", $token, "/", "127.0.0.1")))

    $rMain = Invoke-WebRequest -Uri "$baseUrl/main" -WebSession $webSession -UseBasicParsing
    if ($rMain.StatusCode -ne 200 -or $rMain.Content -notmatch "Responder") {
        throw "Authenticated GET /main failed"
    }

    $rProblems = Invoke-WebRequest -Uri "$baseUrl/main/problems" -WebSession $webSession -UseBasicParsing
    if ($rProblems.StatusCode -ne 200 -or $rProblems.Content -notmatch 'id="problemForm"' -or $rProblems.Content -match 'window\.location\.href\s*=\s*"/"') {
        throw "Authenticated GET /main/problems failed content validation"
    }
    if ($rProblems.Content -match 'id="aiReviewSection"') {
        throw "AI review section should not render when data/ai.json is absent"
    }
    $rAiOff = Invoke-JsonPost -Uri "$baseUrl/main/problems/review" -Body "confirmed=1" -WebSession $webSession
    if ($rAiOff.StatusCode -ne 403 -or $rAiOff.Json.error -ne "ai_review_disabled") {
        throw "Expected 403 ai_review_disabled when data/ai.json is absent, got $($rAiOff.StatusCode): $($rAiOff.Raw)"
    }

    # Verify bundled ai.example.json exists and enabled-AI UI/security routes behave correctly
    $stagedAiExample = Join-Path $staging "data\ai.example.json"
    if (Test-Path -LiteralPath $bundledAiExample -PathType Leaf) {
        if (-not (Test-Path -LiteralPath $stagedAiExample -PathType Leaf)) {
            throw "Expected data/ai.example.json in published bundle staging"
        }
        $exampleObj = (Get-Content -LiteralPath $stagedAiExample -Raw -Encoding UTF8) | ConvertFrom-Json
        if ($exampleObj.enabled -ne $false) {
            throw "ai.example.json must default enabled=false"
        }
    }
    $stagedAiJson = Join-Path $staging "data\ai.json"
    try {
        $enabledCfg = @{
            enabled = $true
            provider = "local-only"
            endpoint = "https://api.example.invalid/v1/chat/completions"
            model = "smoke-local"
            send_content = $false
        } | ConvertTo-Json
        [System.IO.File]::WriteAllText($stagedAiJson, $enabledCfg, (New-Object System.Text.UTF8Encoding($false)))
        $rProblemsAi = Invoke-WebRequest -Uri "$baseUrl/main/problems" -WebSession $webSession -UseBasicParsing
        if ($rProblemsAi.StatusCode -ne 200 -or $rProblemsAi.Content -notmatch 'id="aiReviewSection"' -or $rProblemsAi.Content -notmatch 'id="btnCancelAiReview"') {
            throw "Expected aiReviewSection and cancel button when AI review is enabled"
        }
        $rUnauthAi = Invoke-JsonPost -Uri "$baseUrl/main/problems/review" -Body "confirmed=1"
        if ($rUnauthAi.StatusCode -ne 401) {
            throw "Expected 401 for unauthenticated POST /main/problems/review, got $($rUnauthAi.StatusCode)"
        }
        $rCsrfAi = Invoke-JsonPost -Uri "$baseUrl/main/problems/review" -Body "confirmed=1" -Headers @{ Origin = "https://evil.example" } -WebSession $webSession
        if ($rCsrfAi.StatusCode -ne 403 -or $rCsrfAi.Json.error -ne "csrf_forbidden") {
            throw "Expected 403 csrf_forbidden for cross-origin POST /main/problems/review, got $($rCsrfAi.StatusCode)"
        }
    } finally {
        Remove-Item -LiteralPath $stagedAiJson -Force -ErrorAction SilentlyContinue
    }

    $rBackup = Invoke-WebRequest -Uri "$baseUrl/main/problems" -Method Post -WebSession $webSession -Body "action=backup" -ContentType "application/x-www-form-urlencoded" -UseBasicParsing
    if ($rBackup.StatusCode -ne 200 -or -not (Test-Path (Join-Path $staging "data\problems_backup"))) {
        throw "POST /main/problems action=backup failed"
    }

    # Upload a minimal UTF-8 problem bank and test display session persistence & recovery
    $bankText = @(
        "1 0",
        "CI Choice Question 1",
        "Option A",
        "Option B",
        "Option C",
        "Option D",
        "A",
        "",
        "2 0",
        "CI Choice Question 2",
        "Opt 1",
        "Opt 2",
        "Opt 3",
        "Opt 4",
        "B",
        "",
        "1 0",
        "CI Choice Question 3",
        "Alt A",
        "Alt B",
        "Alt C",
        "Alt D",
        "C",
        "",
        "1 1",
        "CI Completion Question 1",
        "42",
        "",
        "1 2",
        "CI Info Question 1",
        "Clue 1",
        "Clue 2",
        "Clue 3",
        "Clue 4",
        "Answer"
    ) -join "`n"
    $bankBytes = [System.Text.Encoding]::UTF8.GetBytes($bankText)

    Add-Type -AssemblyName System.Net.Http
    $httpHandler = New-Object System.Net.Http.HttpClientHandler
    $httpHandler.UseCookies = $false
    $httpClient = New-Object System.Net.Http.HttpClient($httpHandler)
    try {
        $httpClient.DefaultRequestHeaders.Add("Cookie", "token=$token")
        $multipart = New-Object System.Net.Http.MultipartFormDataContent
        $actionContent = New-Object System.Net.Http.StringContent("convert")
        $multipart.Add($actionContent, "action")
        $fileContent = New-Object System.Net.Http.ByteArrayContent(,$bankBytes)
        $fileContent.Headers.ContentType = [System.Net.Http.Headers.MediaTypeHeaderValue]::Parse("text/plain")
        $multipart.Add($fileContent, "file", "bank.txt")
        $uploadResp = $httpClient.PostAsync("$baseUrl/main/problems", $multipart).GetAwaiter().GetResult()
        if (-not $uploadResp.IsSuccessStatusCode) {
            throw "POST /main/problems convert failed with status $($uploadResp.StatusCode)"
        }
    } finally {
        $httpClient.Dispose()
    }

    $problemListPath = Join-Path $staging "data\problems\problem_list.json"
    if (-not (Test-Path $problemListPath)) {
        throw "problem_list.json was not created after convert"
    }
    $plBefore = Get-Content $problemListPath -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($plBefore.choice_problems.Count -ne 3) {
        throw "Expected 3 choice problems after convert, got $($plBefore.choice_problems.Count)"
    }

    $newCompBody = "name=CISessionMatch&description=Smoke&choiceCount=3&completionCount=1&infoCount=1&teamName1=Alpha&teamName2=Beta"
    $rNewComp = Invoke-WebRequest -Uri "$baseUrl/main/competition/new" -Method Post -WebSession $webSession -Body $newCompBody -ContentType "application/x-www-form-urlencoded" -UseBasicParsing
    if ($rNewComp.Content -notmatch 'guid=([A-Fa-f0-9\-]+)') {
        throw "Failed to extract competition GUID from POST /main/competition/new"
    }
    $compGuid = $Matches[1]

    $rStartComp = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/start?guid=$compGuid" -WebSession $webSession
    if ($rStartComp.StatusCode -ne 200 -or -not $rStartComp.Json.ok) {
        throw "POST /main/competition/display/start failed: $($rStartComp.Raw)"
    }

    $rDisplayInit = Invoke-WebRequest -Uri "$baseUrl/main/competition/display?guid=$compGuid" -WebSession $webSession -UseBasicParsing
    if ($rDisplayInit.StatusCode -ne 200 -or $rDisplayInit.Content -notmatch 'var has_initial_session = false;') {
        throw "Initial GET /main/competition/display did not report has_initial_session = false"
    }

    $checked = @{}
    foreach ($page in @($rMain, $rProblems, $rDisplayInit)) {
        $links = [regex]::Matches($page.Content, '(?i)(?:src|href)\s*=\s*["''](/assets/[^"'']+)')
        if ($links.Count -eq 0) { throw 'Page contains no local stylesheet or script links' }
        foreach ($link in $links) {
            $url = [Net.WebUtility]::HtmlDecode($link.Groups[1].Value)
            if (!$checked.ContainsKey($url)) {
                $response = Invoke-WebRequest -Uri ($baseUrl + $url) -UseBasicParsing
                if ($response.StatusCode -ne 200 -or $response.RawContentLength -eq 0) {
                    throw "Invalid asset response: $url"
                }
                $checked[$url] = $true
            }
        }
    }
    Write-Host "Verified $($checked.Count) distinct page assets over HTTP"

    $sessionState = '{"mode":"round","round_team":2,"round_team_cnt":2,"round_count":15,"auto_scoring":true,"problem_number":1,"team_order":[1,0]}'
    $encodedState = [System.Uri]::EscapeDataString($sessionState)
    $rDraw = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/problem?guid=$compGuid&type=0" -WebSession $webSession -Body "state=$encodedState"
    if ($rDraw.StatusCode -ne 200 -or -not $rDraw.Json.ok -or $rDraw.Json.data.html -notmatch 'id="problemMeta" data-type="0" data-id="(\d+)"') {
        throw "POST /main/competition/display/problem did not return expected problemMeta JSON: $($rDraw.Raw)"
    }
    $drawnId = [int]$Matches[1]

    $rTimerStart = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/session" -WebSession $webSession -Body "guid=$compGuid&timer_action=start&timer_duration=15&timer_mode=0"
    if ($rTimerStart.StatusCode -ne 200 -or -not $rTimerStart.Json.ok) {
        throw "POST /main/competition/display/session failed: $($rTimerStart.Raw)"
    }

    function Get-UsedChoiceCount($path) {
        $plJson = Get-Content $path -Raw -Encoding UTF8 | ConvertFrom-Json
        $used = 0
        foreach ($entry in $plJson.choice_problems) {
            if ($entry[1] -eq 1) {
                $used++
            }
        }
        return $used
    }

    $usedAfterDraw = Get-UsedChoiceCount $problemListPath
    if ($usedAfterDraw -ne 1) {
        throw "Expected 1 used choice problem after draw, got $usedAfterDraw"
    }

    # Simulate browser F5 refresh: session & question must be restored without consuming a new problem
    $rDisplayRefresh = Invoke-WebRequest -Uri "$baseUrl/main/competition/display?guid=$compGuid" -WebSession $webSession -UseBasicParsing
    if ($rDisplayRefresh.Content -notmatch 'var has_initial_session = true;') {
        throw "Refreshed GET /main/competition/display did not report has_initial_session = true"
    }
    if ($rDisplayRefresh.Content -notmatch 'var initial_session = (\{[^\r\n]+\});') {
        throw "Refreshed GET /main/competition/display missing initial_session JSON"
    }
    $restoredSession = $Matches[1] | ConvertFrom-Json
    if ($restoredSession.current_type -ne 0 -or $restoredSession.current_id -ne $drawnId -or $restoredSession.round_team -ne 2 -or $restoredSession.round_count -ne 15 -or $restoredSession.mode -ne "round" -or $restoredSession.timer_started_at -le 0 -or -not $restoredSession.auto_scoring) {
        throw "Restored session fields mismatch: $($Matches[1])"
    }
    if ($rDisplayRefresh.Content -notmatch "CI Choice Question") {
        throw "Refreshed display page missing drawn problem content"
    }

    $usedAfterRefresh = Get-UsedChoiceCount $problemListPath
    if ($usedAfterRefresh -ne 1) {
        throw "Refresh consumed additional problem! used=$usedAfterRefresh"
    }

    # Reshow previous problem without consuming a new problem
    $rReshow = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/problem?guid=$compGuid&reshow=1" -WebSession $webSession
    if ($rReshow.StatusCode -ne 200 -or -not $rReshow.Json.ok -or $rReshow.Json.data.html -notmatch "data-id=`"$drawnId`"") {
        throw "Reshow failed to return drawn problem $drawnId"
    }
    $usedAfterReshow = Get-UsedChoiceCount $problemListPath
    if ($usedAfterReshow -ne 1) {
        throw "Reshow consumed additional problem! used=$usedAfterReshow"
    }

    $sessionFilePath = Join-Path $staging "data\competitions\$compGuid\session.json"
    if (-not (Test-Path $sessionFilePath)) {
        throw "Expected session.json to exist before pause"
    }

    # Simulate session.json write failure during Team 2's draw of Q2:
    # must surface failure visibly, keep previous session intact, and allow empty-body reshow retry without consuming a new problem
    $q2DrawState = '{"mode":"round","round_team":2,"round_team_cnt":2,"round_count":15,"team_problems_count":1,"round_answering":true,"auto_scoring":true,"winner_takes_all":true,"problem_number":2,"team_order":[1,0]}'
    $encodedQ2DrawState = [System.Uri]::EscapeDataString($q2DrawState)
    $sessionItem = Get-Item $sessionFilePath
    $sessionItem.IsReadOnly = $true
    try {
        $rDrawFail = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/problem?guid=$compGuid&type=0" -WebSession $webSession -Body "state=$encodedQ2DrawState"
        if ($rDrawFail.StatusCode -ne 500 -or $rDrawFail.Json.ok -or $rDrawFail.Json.error -ne "session_save_failed" -or [int]$rDrawFail.Json.data.id -le 0) {
            throw "Expected HTTP 500 session_save_failed JSON on read-only session.json, got HTTP $($rDrawFail.StatusCode): $($rDrawFail.Raw)"
        }
        $failedQ2Id = [int]$rDrawFail.Json.data.id
        if ($failedQ2Id -eq $drawnId) {
            throw "Expected Q2 draw to pick a different problem from Q1 ($drawnId)"
        }
        $sessionAfterFail = Get-Content $sessionFilePath -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($sessionAfterFail.current_id -ne $drawnId -or $sessionAfterFail.round_team -ne 2) {
            throw "session.json should still hold Q1 ($drawnId) and round_team=2 after failed Q2 write, got current_id=$($sessionAfterFail.current_id) round_team=$($sessionAfterFail.round_team)"
        }
        # Browser reshowLastProblem() sends empty body
        $rReshowWhileFail = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/problem?guid=$compGuid&reshow=1&type=0&id=$failedQ2Id" -WebSession $webSession
        if ($rReshowWhileFail.StatusCode -ne 500 -or $rReshowWhileFail.Json.ok -or $rReshowWhileFail.Json.error -ne "session_save_failed" -or [int]$rReshowWhileFail.Json.data.id -ne $failedQ2Id) {
            throw "Expected reshow while read-only to return HTTP 500 session_save_failed for id=$failedQ2Id, got HTTP $($rReshowWhileFail.StatusCode): $($rReshowWhileFail.Raw)"
        }
    } finally {
        $sessionItem.IsReadOnly = $false
    }

    # Retry same question via empty-body reshow=1 after write access is restored (matches browser button)
    $rReshowRetryQ2 = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/problem?guid=$compGuid&reshow=1&type=0&id=$failedQ2Id" -WebSession $webSession
    if ($rReshowRetryQ2.StatusCode -ne 200 -or -not $rReshowRetryQ2.Json.ok -or $rReshowRetryQ2.Json.data.html -notmatch "data-id=`"$failedQ2Id`"") {
        throw "Empty-body retry reshow failed to return Q2 ($failedQ2Id)"
    }
    $sessionAfterRetry = Get-Content $sessionFilePath -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($sessionAfterRetry.current_id -ne $failedQ2Id) {
        throw "Expected session.json current_id=$failedQ2Id after empty-body retry, got $($sessionAfterRetry.current_id)"
    }
    $usedAfterQ2Retry = Get-UsedChoiceCount $problemListPath
    if ($usedAfterQ2Retry -ne 2) {
        throw "Expected 2 used choice problems after Q2 retry, got $usedAfterQ2Retry"
    }

    # Simulate JS post-recovery session sync (Team 2 answering Q2 with timer) + grading + next team draw (Q3)
    $q2RecoverState = '{"mode":"round","round_team":2,"round_team_cnt":2,"round_count":15,"team_problems_count":1,"round_answering":true,"round_flow_running":true,"selected_team":2,"auto_scoring":true,"winner_takes_all":true,"problem_number":2,"team_order":[1,0]}'
    $encodedQ2RecoverState = [System.Uri]::EscapeDataString($q2RecoverState)
    $rQ2TimerSync = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/session" -WebSession $webSession -Body "guid=$compGuid&timer_action=start&timer_duration=15&timer_mode=0&state=$encodedQ2RecoverState"
    if ($rQ2TimerSync.StatusCode -ne 200 -or -not $rQ2TimerSync.Json.ok) {
        throw "Post-recovery Q2 session sync failed: $($rQ2TimerSync.Raw)"
    }
    $sessionQ2Answering = Get-Content $sessionFilePath -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($sessionQ2Answering.current_id -ne $failedQ2Id -or $sessionQ2Answering.round_team -ne 2 -or $sessionQ2Answering.problem_number -ne 2 -or -not $sessionQ2Answering.round_answering -or $sessionQ2Answering.timer_started_at -le 0) {
        throw "Recovered Q2 answering session mismatch: $(Get-Content $sessionFilePath -Raw -Encoding UTF8)"
    }

    $rQ2Score = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/scores?guid=$compGuid&team=1&score=1" -WebSession $webSession
    if ($rQ2Score.StatusCode -ne 200 -or -not $rQ2Score.Json.ok) {
        throw "Score update after Q2 answer failed: $($rQ2Score.Raw)"
    }

    $q3DrawState = '{"mode":"round","round_team":1,"round_team_cnt":1,"round_count":16,"team_problems_count":1,"round_answering":true,"round_flow_running":true,"selected_team":1,"auto_scoring":true,"winner_takes_all":true,"problem_number":3,"team_order":[1,0]}'
    $encodedQ3DrawState = [System.Uri]::EscapeDataString($q3DrawState)
    $rDrawQ3 = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/problem?guid=$compGuid&type=0" -WebSession $webSession -Body "state=$encodedQ3DrawState"
    if ($rDrawQ3.StatusCode -ne 200 -or -not $rDrawQ3.Json.ok -or $rDrawQ3.Json.data.html -notmatch 'id="problemMeta" data-type="0" data-id="(\d+)"') {
        throw "Next team Q3 draw failed: $($rDrawQ3.Raw)"
    }
    $q3Id = [int]$Matches[1]
    if ($q3Id -eq $drawnId -or $q3Id -eq $failedQ2Id) {
        throw "Expected Q3 to differ from Q1 ($drawnId) and Q2 ($failedQ2Id), got $q3Id"
    }
    $sessionAfterQ3 = Get-Content $sessionFilePath -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($sessionAfterQ3.current_id -ne $q3Id -or $sessionAfterQ3.round_team -ne 1 -or $sessionAfterQ3.round_count -ne 16 -or $sessionAfterQ3.problem_number -ne 3) {
        throw "Unexpected session after Q3 draw: $(Get-Content $sessionFilePath -Raw -Encoding UTF8)"
    }
    $usedAfterQ3 = Get-UsedChoiceCount $problemListPath
    if ($usedAfterQ3 -ne 3) {
        throw "Expected 3 used choice problems after Q3 draw, got $usedAfterQ3"
    }

    # Score API rejects arbitrary negative scores (-2) while accepting -1 elimination sentinel
    $rBadNegScore = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/scores?guid=$compGuid&team=0&score=-2" -WebSession $webSession
    if ($rBadNegScore.StatusCode -ne 400 -or $rBadNegScore.Json.ok) {
        throw "Expected negative score -2 to be rejected with HTTP 400, got HTTP $($rBadNegScore.StatusCode): $($rBadNegScore.Raw)"
    }
    $rUnownedReshow = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/problem?guid=$compGuid&reshow=1&type=0&id=9999" -WebSession $webSession
    if ($rUnownedReshow.StatusCode -ne 403 -or $rUnownedReshow.Json.ok -or $rUnownedReshow.Json.error -ne "problem not in competition") {
        throw "Expected unowned reshow id=9999 to return HTTP 403 problem not in competition, got HTTP $($rUnownedReshow.StatusCode): $($rUnownedReshow.Raw)"
    }

    # True pause preserves session.json (pausing active timer if any) and last_problem_id ($q3Id)
    $rPause = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/enddisplay?guid=$compGuid&action=0" -WebSession $webSession
    if ($rPause.StatusCode -ne 200 -or -not $rPause.Json.ok -or -not (Test-Path $sessionFilePath)) {
        throw "Pause did not succeed or unexpectedly deleted session.json"
    }
    $sessionBeforeDelayedSync = Get-Content $sessionFilePath -Raw -Encoding UTF8

    # Delayed session sync arriving after pause must be rejected and must NOT overwrite session.json
    $rDelayedSyncPause = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/session" -WebSession $webSession -Body "guid=$compGuid&timer_action=start&timer_duration=15&timer_mode=0"
    if ($rDelayedSyncPause.StatusCode -ne 409 -or $rDelayedSyncPause.Json.ok -or $rDelayedSyncPause.Json.error -ne "competition isn't ongoing" -or -not (Test-Path $sessionFilePath)) {
        throw "Delayed sync after pause was not rejected or removed session.json: $($rDelayedSyncPause.Raw)"
    }
    $sessionAfterDelayedSync = Get-Content $sessionFilePath -Raw -Encoding UTF8
    if ($sessionAfterDelayedSync -ne $sessionBeforeDelayedSync) {
        throw "Delayed sync after pause mutated session.json!"
    }

    # Refreshing GET /display while PAUSED must NOT resurrect status to ONGOING
    try {
        $null = Invoke-WebRequest -Uri "$baseUrl/main/competition/display?guid=$compGuid" -WebSession $webSession -UseBasicParsing
        throw "Expected GET /display while PAUSED to return 409"
    } catch {
        if ([int]$_.Exception.Response.StatusCode -ne 409) {
            throw "Expected HTTP 409 on GET /display while PAUSED, got: $($_.Exception.Message)"
        }
    }
    $compJsonPath = Join-Path $staging "data\competitions\$compGuid\competition.json"
    $compWhilePaused = Get-Content $compJsonPath -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($compWhilePaused.competition_status -ne 2) {
        throw "GET /display modified PAUSED status to $($compWhilePaused.competition_status)"
    }

    $rResume = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/resume?guid=$compGuid" -WebSession $webSession
    if ($rResume.StatusCode -ne 200 -or -not $rResume.Json.ok) {
        throw "POST /main/competition/display/resume failed: $($rResume.Raw)"
    }

    $rDisplayResume = Invoke-WebRequest -Uri "$baseUrl/main/competition/display?guid=$compGuid" -WebSession $webSession -UseBasicParsing
    if ($rDisplayResume.Content -notmatch 'var has_initial_session = true;' -or $rDisplayResume.Content -notmatch "var last_problem_id = $q3Id;") {
        throw "Resumed display page state unexpected after true pause"
    }
    $rReshowAfterPause = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/problem?guid=$compGuid&reshow=1" -WebSession $webSession
    if ($rReshowAfterPause.StatusCode -ne 200 -or -not $rReshowAfterPause.Json.ok -or $rReshowAfterPause.Json.data.html -notmatch "data-id=`"$q3Id`"") {
        throw "Reshow after pause failed: $($rReshowAfterPause.Raw)"
    }

    # Concurrent session sync burst racing with finish (action=1) must leave session.json absent
    $raceHandler = New-Object System.Net.Http.HttpClientHandler
    $raceHandler.UseCookies = $false
    $raceClient = New-Object System.Net.Http.HttpClient($raceHandler)
    try {
        $raceClient.DefaultRequestHeaders.Add("Cookie", "token=$token")
        $raceTasks = New-Object System.Collections.Generic.List[System.Threading.Tasks.Task[System.Net.Http.HttpResponseMessage]]
        for ($k = 0; $k -lt 10; $k++) {
            $syncContent = New-Object System.Net.Http.StringContent("guid=$compGuid&timer_action=start&timer_duration=15&timer_mode=0", [System.Text.Encoding]::UTF8, "application/x-www-form-urlencoded")
            $raceTasks.Add($raceClient.PostAsync("$baseUrl/main/competition/display/session", $syncContent))
            if ($k -eq 3) {
                $finContent = New-Object System.Net.Http.StringContent("", [System.Text.Encoding]::UTF8, "application/x-www-form-urlencoded")
                $finishTask = $raceClient.PostAsync("$baseUrl/main/competition/display/enddisplay?guid=$compGuid&action=1", $finContent)
                $raceTasks.Add($finishTask)
            }
        }
        [System.Threading.Tasks.Task]::WaitAll($raceTasks.ToArray())
        $finishBody = $finishTask.Result.Content.ReadAsStringAsync().GetAwaiter().GetResult().Trim()
        $finishJson = $finishBody | ConvertFrom-Json
        if (-not $finishTask.Result.IsSuccessStatusCode -or -not $finishJson.ok) {
            throw "Concurrent finish did not succeed: $finishBody"
        }
    } finally {
        $raceClient.Dispose()
    }

    $compAfterFinish = Get-Content $compJsonPath -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($compAfterFinish.competition_status -ne 3 -or (Test-Path $sessionFilePath)) {
        throw "Finish did not persist FINISHED status or left session.json behind"
    }
    $rDelayedSyncFinish = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/session" -WebSession $webSession -Body "guid=$compGuid&timer_action=start&timer_duration=15&timer_mode=0"
    if ($rDelayedSyncFinish.StatusCode -ne 409 -or $rDelayedSyncFinish.Json.ok -or $rDelayedSyncFinish.Json.error -ne "competition isn't ongoing" -or (Test-Path $sessionFilePath)) {
        throw "Delayed sync after finish was not rejected or recreated session.json: $($rDelayedSyncFinish.Raw)"
    }

    # 100 concurrent requests across two competitions on the same routes must not cross-contaminate
    $comp2Body = "name=CIConcurrentMatch2&description=Smoke2&choiceCount=3&completionCount=1&infoCount=1&teamName1=Red&teamName2=Blue"
    $rNewComp2 = Invoke-WebRequest -Uri "$baseUrl/main/competition/new" -Method Post -WebSession $webSession -Body $comp2Body -ContentType "application/x-www-form-urlencoded" -UseBasicParsing
    if ($rNewComp2.Content -notmatch 'guid=([A-Fa-f0-9\-]+)') {
        throw "Failed to extract second competition GUID from POST /main/competition/new"
    }
    $compGuid2 = $Matches[1]

    # Put compGuid back to ONGOING (via resume) and compGuid2 to ONGOING (via start)
    $rResume1 = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/resume?guid=$compGuid" -WebSession $webSession
    $rStart2 = Invoke-JsonPost -Uri "$baseUrl/main/competition/display/start?guid=$compGuid2" -WebSession $webSession
    if ($rResume1.StatusCode -ne 200 -or -not $rResume1.Json.ok -or $rStart2.StatusCode -ne 200 -or -not $rStart2.Json.ok) {
        throw "Failed to resume/start competitions for concurrent test"
    }

    $stressHandler = New-Object System.Net.Http.HttpClientHandler
    $stressHandler.UseCookies = $false
    $stressHandler.MaxConnectionsPerServer = 5
    $stressClient = New-Object System.Net.Http.HttpClient($stressHandler)
    try {
        $stressClient.DefaultRequestHeaders.Add("Cookie", "token=$token")

        # 100 concurrent GET /main/competition/detail requests alternating between compGuid and compGuid2
        $getTasks = New-Object System.Collections.Generic.List[System.Threading.Tasks.Task[System.Net.Http.HttpResponseMessage]]
        $getExpect = New-Object System.Collections.Generic.List[string]
        for ($i = 0; $i -lt 100; $i++) {
            $isFirst = ($i % 2 -eq 0)
            $g = if ($isFirst) { $compGuid } else { $compGuid2 }
            $getExpect.Add($(if ($isFirst) { "CISessionMatch" } else { "CIConcurrentMatch2" }))
            $getTasks.Add($stressClient.GetAsync("$baseUrl/main/competition/detail?guid=$g"))
        }
        [System.Threading.Tasks.Task]::WaitAll($getTasks.ToArray())
        for ($i = 0; $i -lt 100; $i++) {
            $resp = $getTasks[$i].Result
            if (-not $resp.IsSuccessStatusCode) {
                throw "Concurrent GET detail #$i failed with $($resp.StatusCode)"
            }
            $html = $resp.Content.ReadAsStringAsync().GetAwaiter().GetResult()
            $expectedName = $getExpect[$i]
            $otherName = if ($expectedName -eq "CISessionMatch") { "CIConcurrentMatch2" } else { "CISessionMatch" }
            if ($html -notmatch [regex]::Escape($expectedName) -or $html -match [regex]::Escape($otherName)) {
                $preview = $html.Substring(0, [Math]::Min(400, $html.Length))
                throw "Concurrent GET detail #$i (guid=$g) returned wrong competition content (expected $expectedName, len=$($html.Length)): $preview"
            }
        }

        # 100 concurrent POST /main/competition/display/scores requests with distinct per-slot monotonic bands
        $scoreTasks = New-Object System.Collections.Generic.List[System.Threading.Tasks.Task[System.Net.Http.HttpResponseMessage]]
        $expectedSentScores = New-Object System.Collections.Generic.List[int]
        for ($i = 0; $i -lt 100; $i++) {
            $slot = $i % 4
            switch ($slot) {
                0 { $g = $compGuid;  $t = 0; $sc = 1000 + $i }
                1 { $g = $compGuid;  $t = 1; $sc = 2000 + $i }
                2 { $g = $compGuid2; $t = 0; $sc = 3000 + $i }
                3 { $g = $compGuid2; $t = 1; $sc = 4000 + $i }
            }
            $expectedSentScores.Add($sc)
            $body = New-Object System.Net.Http.StringContent("guid=$g&team=$t&score=$sc", [System.Text.Encoding]::UTF8, "application/x-www-form-urlencoded")
            $scoreTasks.Add($stressClient.PostAsync("$baseUrl/main/competition/display/scores", $body))
        }
        [System.Threading.Tasks.Task]::WaitAll($scoreTasks.ToArray())
        for ($i = 0; $i -lt 100; $i++) {
            $resp = $scoreTasks[$i].Result
            $txt = $resp.Content.ReadAsStringAsync().GetAwaiter().GetResult().Trim()
            $scoreJson = $txt | ConvertFrom-Json
            if (-not $resp.IsSuccessStatusCode -or -not $scoreJson.ok -or [int]$scoreJson.data.score -ne $expectedSentScores[$i]) {
                throw "Concurrent POST scores #$i failed or echoed wrong score: $($resp.StatusCode) $txt"
            }
        }

        # Deterministic final barrier per team slot under concurrent POSTs to verify exact final persisted scores
        $finalTasks = @(
            $stressClient.PostAsync("$baseUrl/main/competition/display/scores", (New-Object System.Net.Http.StringContent("guid=$compGuid&team=0&score=1999", [System.Text.Encoding]::UTF8, "application/x-www-form-urlencoded"))),
            $stressClient.PostAsync("$baseUrl/main/competition/display/scores", (New-Object System.Net.Http.StringContent("guid=$compGuid&team=1&score=2999", [System.Text.Encoding]::UTF8, "application/x-www-form-urlencoded"))),
            $stressClient.PostAsync("$baseUrl/main/competition/display/scores", (New-Object System.Net.Http.StringContent("guid=$compGuid2&team=0&score=3999", [System.Text.Encoding]::UTF8, "application/x-www-form-urlencoded"))),
            $stressClient.PostAsync("$baseUrl/main/competition/display/scores", (New-Object System.Net.Http.StringContent("guid=$compGuid2&team=1&score=4999", [System.Text.Encoding]::UTF8, "application/x-www-form-urlencoded")))
        )
        [System.Threading.Tasks.Task]::WaitAll($finalTasks)
        foreach ($ft in $finalTasks) {
            if (-not $ft.Result.IsSuccessStatusCode) {
                throw "Final concurrent score barrier failed with $($ft.Result.StatusCode)"
            }
        }
    } finally {
        $stressClient.Dispose()
    }

    $scores1Arr = (Get-Content (Join-Path $staging "data\competitions\$compGuid\scores.json") -Encoding UTF8) | ForEach-Object { [int]$_.Trim() }
    $scores2Arr = (Get-Content (Join-Path $staging "data\competitions\$compGuid2\scores.json") -Encoding UTF8) | ForEach-Object { [int]$_.Trim() }
    if ($scores1Arr.Count -ne 2 -or $scores1Arr[0] -ne 1999 -or $scores1Arr[1] -ne 2999) {
        throw "compGuid scores exact final assertion failed under concurrent load: expected (1999,2999), got ($($scores1Arr -join ','))"
    }
    if ($scores2Arr.Count -ne 2 -or $scores2Arr[0] -ne 3999 -or $scores2Arr[1] -ne 4999) {
        throw "compGuid2 scores exact final assertion failed under concurrent load: expected (3999,4999), got ($($scores2Arr -join ','))"
    }

    $finalLog = Get-Content $logPath -Raw -Encoding UTF8
    if ($finalLog -match "PIN code for login:|New PIN code:" -or $finalLog.Contains($pin)) {
        throw "server.log leaked plaintext PIN!"
    }
    if ($finalLog -notmatch "Successful login from") {
        throw "Expected audit login entry in server.log"
    }
    if ($finalLog -notmatch "Web problem operation: action=convert, status=ok") {
        throw "Expected web problem operation audit log in server.log"
    }

    # Verify POST /logout revokes the session token immediately
    $logoutHandler = New-Object System.Net.Http.HttpClientHandler
    $logoutHandler.AllowAutoRedirect = $false
    $logoutHandler.UseCookies = $false
    $logoutClient = New-Object System.Net.Http.HttpClient($logoutHandler)
    try {
        $logoutClient.DefaultRequestHeaders.Add("Cookie", "token=$token")
        $logoutContent = New-Object System.Net.Http.StringContent("", [System.Text.Encoding]::UTF8, "application/x-www-form-urlencoded")
        $logoutResp = $logoutClient.PostAsync("$baseUrl/logout", $logoutContent).GetAwaiter().GetResult()
        if ([int]$logoutResp.StatusCode -ne 302) {
            throw "Expected HTTP 302 from POST /logout, got $([int]$logoutResp.StatusCode)"
        }
        $afterLogoutContent = New-Object System.Net.Http.StringContent("", [System.Text.Encoding]::UTF8, "application/x-www-form-urlencoded")
        $afterLogoutResp = $logoutClient.PostAsync("$baseUrl/main/competition/display/start?guid=$compGuid", $afterLogoutContent).GetAwaiter().GetResult()
        if ([int]$afterLogoutResp.StatusCode -ne 401) {
            throw "Expected HTTP 401 after session revocation via POST /logout, got $([int]$afterLogoutResp.StatusCode)"
        }
    } finally {
        $logoutClient.Dispose()
    }

    Write-Host "HTTP smoke test passed on $baseUrl"
}
finally {
    if ($proc -and -not $proc.HasExited) {
        Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
        $proc.WaitForExit(5000) | Out-Null
    }
    Remove-Item -Path $staging -Recurse -Force -ErrorAction SilentlyContinue
}
