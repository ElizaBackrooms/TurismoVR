<#
.SYNOPSIS
    Pushes custom car decals (.png/.jpg) and custom music (.mp3/.wav or YouTube URL)
    onto a connected Meta Quest 3 for TurismoVR.

.DESCRIPTION
    Creates /sdcard/Android/data/com.turismovr.app/files/custom_decals and
    /sdcard/Android/data/com.turismovr.app/files/custom_music on Quest 3 via ADB,
    pushes local decal images and audio files, and optionally downloads audio from
    a YouTube URL as MP3 using locally installed yt-dlp + ffmpeg.

.EXAMPLE
    .\scripts\push_custom_media.ps1 -DecalsDir "C:\MyDecals" -MusicDir "C:\MyMusic"

.EXAMPLE
    .\scripts\push_custom_media.ps1 -YouTubeUrl "https://www.youtube.com/watch?v=..." -TrackName "Eurobeat_Mix"

.EXAMPLE
    .\scripts\push_custom_media.ps1 -ListRemote
#>
[CmdletBinding()]
param(
    [string]$DecalsDir = "",
    [string[]]$DecalFiles = @(),
    [string]$MusicDir = "",
    [string[]]$MusicFiles = @(),
    [string]$YouTubeUrl = "",
    [string]$TrackName = "",
    [switch]$ListRemote
)

$ErrorActionPreference = "Stop"

$RemoteBase = "/sdcard/Android/data/com.turismovr.app/files"
$RemoteDecals = "$RemoteBase/custom_decals"
$RemoteMusic = "$RemoteBase/custom_music"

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
Write-Host "[TurismoVR] Using ADB: $adb" -ForegroundColor Cyan

$devicesOut = & $adb devices
$authorized = $devicesOut | Where-Object { $_ -match "\tdevice$" }
$unauthorized = $devicesOut | Where-Object { $_ -match "\tunauthorized$" }
if ($unauthorized) {
    throw "Quest 3 is unauthorized. Put on the headset and accept 'Allow USB debugging'."
}
if (-not $authorized) {
    throw "No connected Quest 3 detected via ADB. Connect USB-C with Developer Mode enabled."
}

& $adb shell mkdir -p $RemoteDecals $RemoteMusic
if ($LASTEXITCODE -ne 0) {
    throw "Failed to create custom media directories on Quest 3."
}

function Push-FilesToRemote([string[]]$Files, [string[]]$AllowedExts, [string]$RemoteDir, [string]$Label) {
    $pushed = 0
    foreach ($file in $Files) {
        if ([string]::IsNullOrWhiteSpace($file) -or -not (Test-Path $file)) {
            Write-Warning "Skipping missing file: $file"
            continue
        }
        $item = Get-Item $file
        if ($AllowedExts -notcontains $item.Extension.ToLowerInvariant()) {
            Write-Warning "Skipping unsupported $Label extension: $($item.Name)"
            continue
        }
        $target = "$RemoteDir/$($item.Name)"
        Write-Host "[TurismoVR] Pushing $Label`: $($item.Name) -> $target" -ForegroundColor Cyan
        & $adb push $item.FullName $target
        if ($LASTEXITCODE -ne 0) {
            throw "adb push failed for $($item.FullName)"
        }
        $pushed++
    }
    return $pushed
}

$totalDecals = 0
$totalMusic = 0

if (-not [string]::IsNullOrWhiteSpace($DecalsDir)) {
    if (-not (Test-Path $DecalsDir)) { throw "DecalsDir not found: $DecalsDir" }
    $dirFiles = Get-ChildItem -File $DecalsDir | ForEach-Object { $_.FullName }
    $totalDecals += Push-FilesToRemote $dirFiles @(".png", ".jpg", ".jpeg") $RemoteDecals "decal"
}
if ($DecalFiles.Count -gt 0) {
    $totalDecals += Push-FilesToRemote $DecalFiles @(".png", ".jpg", ".jpeg") $RemoteDecals "decal"
}

if (-not [string]::IsNullOrWhiteSpace($MusicDir)) {
    if (-not (Test-Path $MusicDir)) { throw "MusicDir not found: $MusicDir" }
    $dirFiles = Get-ChildItem -File $MusicDir | ForEach-Object { $_.FullName }
    $totalMusic += Push-FilesToRemote $dirFiles @(".mp3", ".wav") $RemoteMusic "music"
}
if ($MusicFiles.Count -gt 0) {
    $totalMusic += Push-FilesToRemote $MusicFiles @(".mp3", ".wav") $RemoteMusic "music"
}

if (-not [string]::IsNullOrWhiteSpace($YouTubeUrl)) {
    $ytdlp = Get-Command yt-dlp -ErrorAction SilentlyContinue
    $ffmpeg = Get-Command ffmpeg -ErrorAction SilentlyContinue
    if (-not $ytdlp -or -not $ffmpeg) {
        throw "YouTube download requires both 'yt-dlp' and 'ffmpeg' in PATH. Install with: winget install yt-dlp.yt-dlp Gyan.FFmpeg"
    }

    $tmpDir = Join-Path $env:TEMP ("turismovr_yt_" + [Guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Force $tmpDir | Out-Null
    try {
        $outTemplate = if ([string]::IsNullOrWhiteSpace($TrackName)) {
            Join-Path $tmpDir "%(title).80s.%(ext)s"
        } else {
            $safeName = ($TrackName -replace '[\\/:*?"<>|]', '_')
            Join-Path $tmpDir "$safeName.%(ext)s"
        }

        Write-Host "[TurismoVR] Downloading MP3 via yt-dlp..." -ForegroundColor Cyan
        & $ytdlp.Source --no-playlist -x --audio-format mp3 --audio-quality 0 -o $outTemplate $YouTubeUrl
        if ($LASTEXITCODE -ne 0) {
            throw "yt-dlp failed with exit code $LASTEXITCODE"
        }
        $downloaded = Get-ChildItem -File $tmpDir | ForEach-Object { $_.FullName }
        $totalMusic += Push-FilesToRemote $downloaded @(".mp3", ".wav") $RemoteMusic "YouTube MP3"
    } finally {
        Remove-Item -Recurse -Force $tmpDir -ErrorAction SilentlyContinue
    }
}

Write-Host "[TurismoVR] Summary: pushed $totalDecals decal(s), $totalMusic music file(s)." -ForegroundColor Green

if ($ListRemote -or ($totalDecals -eq 0 -and $totalMusic -eq 0)) {
    Write-Host "[TurismoVR] Quest 3 custom_decals ($RemoteDecals):" -ForegroundColor Yellow
    & $adb shell ls -lh $RemoteDecals
    Write-Host "[TurismoVR] Quest 3 custom_music ($RemoteMusic):" -ForegroundColor Yellow
    & $adb shell ls -lh $RemoteMusic
}
