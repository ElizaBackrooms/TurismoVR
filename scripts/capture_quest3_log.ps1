<#
.SYNOPSIS
    Captures live Quest 3 logcat diagnostics for TurismoVR to logs\latest_session.log
    and a timestamped archive log.

.EXAMPLE
    .\scripts\capture_quest3_log.ps1 -Clear
#>
[CmdletBinding()]
param(
    [string]$LogDir = "",
    [string]$Serial = "",
    [switch]$Clear
)

$ErrorActionPreference = "Stop"

$RepoRoot = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($LogDir)) {
    $LogDir = Join-Path $RepoRoot "logs"
}
New-Item -ItemType Directory -Force -Path $LogDir | Out-Null

function Resolve-Adb {
    $cmd = Get-Command adb -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }

    $candidates = @(
        (Join-Path $env:LOCALAPPDATA "Android\Sdk\platform-tools\adb.exe"),
        (Join-Path $env:ANDROID_HOME "platform-tools\adb.exe"),
        "C:\Users\flowp\AppData\Local\Android\Sdk\platform-tools\adb.exe"
    )
    foreach ($c in $candidates) {
        if ($c -and (Test-Path $c)) { return $c }
    }
    throw "adb.exe not found in PATH or Android SDK platform-tools."
}

$adb = Resolve-Adb
$adbPrefix = @()
if (-not [string]::IsNullOrWhiteSpace($Serial)) {
    $adbPrefix = @("-s", $Serial)
}

& $adb @adbPrefix logcat -G 16M | Out-Null
if ($Clear) {
    & $adb @adbPrefix logcat -c
}

$stamp = Get-Date -Format "yyyyMMdd_HHmmss"
$latestLog = Join-Path $LogDir "latest_session.log"
$archiveLog = Join-Path $LogDir ("session_" + $stamp + ".log")

$tags = @(
    "TurismoVR:V",
    "TurismoPerf:V",
    "TurismoNav:V",
    "TurismoUI:V",
    "TurismoDrive:V",
    "TurismoEvent:V",
    "TurismoGL:V",
    "TurismoRender:V",
    "TurismoAudio:V",
    "TurismoInput:V",
    "TurismoPhysics:V",
    "TurismoGame:V",
    "TurismoDisc:V",
    "OpenXR:V",
    "Adreno:W",
    "AdrenoGLES:W",
    "EGL:W",
    "libEGL:W",
    "AndroidRuntime:E",
    "libc:F",
    "DEBUG:V",
    "ActivityManager:W"
)

Write-Host "[TurismoVR] Streaming Quest 3 diagnostics -> $latestLog (and $archiveLog)" -ForegroundColor Cyan

$header = "=== TurismoVR Quest 3 Session Log started $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ==="
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
$latestWriter = New-Object System.IO.StreamWriter($latestLog, $false, $utf8NoBom)
$archiveWriter = New-Object System.IO.StreamWriter($archiveLog, $false, $utf8NoBom)
$latestWriter.AutoFlush = $true
$archiveWriter.AutoFlush = $true
$latestWriter.WriteLine($header)
$archiveWriter.WriteLine($header)

try {
    & $adb @adbPrefix logcat -v threadtime -s @tags 2>&1 | ForEach-Object {
        $line = $_.ToString()
        $latestWriter.WriteLine($line)
        $archiveWriter.WriteLine($line)
    }
} finally {
    $latestWriter.Dispose()
    $archiveWriter.Dispose()
}
