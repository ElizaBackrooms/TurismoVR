param(
    [string]$OutFile = "C:\Users\flowp\gan turismo\TurismoVR_Quest3_AutoDemo_Raw.mp4",
    [int]$MaxSeconds = 118,
    [int]$Bitrate = 16000000,
    [string]$DeviceSerial = ""
)

$ErrorActionPreference = "Stop"

$adbArgs = @()
if (-not [string]::IsNullOrWhiteSpace($DeviceSerial)) {
    $adbArgs += "-s"
    $adbArgs += $DeviceSerial
}

$devices = & adb devices
if ($LASTEXITCODE -ne 0) {
    throw "adb devices failed"
}
$online = $devices | Select-String "\bdevice$"
if (-not $online) {
    throw "No Quest 3 device connected via ADB."
}

$remoteFlag = "/sdcard/Android/data/com.turismovr.app/files/demo_mode.txt"
$remoteMp4  = "/sdcard/TurismoVR_Demo_Capture.mp4"

Write-Host "Arming Quest 3 Demo Autopilot..." -ForegroundColor Cyan
& adb @adbArgs shell "mkdir -p /sdcard/Android/data/com.turismovr.app/files && echo 1 > $remoteFlag" | Out-Null
& adb @adbArgs shell "rm -f $remoteMp4" | Out-Null
& adb @adbArgs logcat -c
& adb @adbArgs shell "am force-stop com.turismovr.app" | Out-Null
& adb @adbArgs shell "am start -n com.turismovr.app/.MainActivity --ez demo_mode true" | Out-Null

Start-Sleep -Seconds 2

Write-Host "Starting Quest 3 1080p screenrecord (max ${MaxSeconds}s @ $Bitrate bps)..." -ForegroundColor Cyan
$recProc = Start-Process -FilePath "adb" -ArgumentList ($adbArgs + @(
    "shell", "screenrecord", "--size", "1920x1080", "--bit-rate", "$Bitrate", "--time-limit", "$MaxSeconds", $remoteMp4
)) -NoNewWindow -PassThru

$sw = [System.Diagnostics.Stopwatch]::StartNew()
$done = $false
$lastLog = ""
while (-not $done -and $sw.Elapsed.TotalSeconds -lt ($MaxSeconds + 4)) {
    Start-Sleep -Seconds 2
    $logs = (& adb @adbArgs logcat -d -s TurismoDemo) -join "`n"
    if ($logs -ne $lastLog) {
        $logs -split "`n" | Where-Object { $_ -match "Chapter:|ARMED|DEMO_COMPLETE" } | Select-Object -Last 3 | ForEach-Object {
            Write-Host "  $_"
        }
        $lastLog = $logs
    }
    if ($logs -match "DEMO_COMPLETE") {
        $done = $true
        Start-Sleep -Seconds 1
    }
    if ($recProc.HasExited) {
        break
    }
}

Write-Host "Finalizing screenrecord MP4 on device..." -ForegroundColor Cyan
& adb @adbArgs shell "pkill -INT screenrecord || true" | Out-Null
Start-Sleep -Seconds 2
if (-not $recProc.HasExited) {
    $recProc.WaitForExit(4000) | Out-Null
}

$outDir = Split-Path -Parent $OutFile
if (-not [string]::IsNullOrWhiteSpace($outDir)) {
    New-Item -ItemType Directory -Force -Path $outDir | Out-Null
}
Write-Host "Pulling $remoteMp4 -> $OutFile ..." -ForegroundColor Cyan
& adb @adbArgs pull $remoteMp4 $OutFile
if ($LASTEXITCODE -ne 0) {
    throw "adb pull failed"
}

& adb @adbArgs shell "rm -f $remoteFlag $remoteMp4" | Out-Null
& adb @adbArgs shell "am force-stop com.turismovr.app" | Out-Null

& ffprobe -v error -show_entries format=duration,size,bit_rate -show_entries stream=codec_name,width,height,r_frame_rate -of default=nw=1 $OutFile
Write-Host "Demo recording saved: $OutFile" -ForegroundColor Green
