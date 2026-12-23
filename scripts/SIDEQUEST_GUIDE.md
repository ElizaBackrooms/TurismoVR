# TurismoVR — Meta Quest 3 & SideQuest Installation Guide

TurismoVR is a native OpenXR C++20 VR port for Meta Quest 3 (and Quest 2 / Quest Pro / Quest 3S).
It does **not** ship copyrighted disc assets; you supply your own Gran Turismo (1997, PS1) `.bin` disc image (`gt1.bin`).

---

## 1. Prerequisites on Quest 3

1. **Enable Developer Mode** on your Meta account and in the **Meta Horizon** mobile app:
   - Open the Meta Horizon app -> *Menu -> Devices -> [Your Quest 3] -> Headset Settings -> Developer Mode -> ON*.
2. **Connect Quest 3 to PC** with a USB-C cable.
3. Put on the headset and select **Allow USB debugging** (check *"Always allow from this computer"*).

---

## 2. Option A — Install with PowerShell (`install_quest3.ps1`)

From `TurismoVR\` in PowerShell:

```powershell
# Build APK (if needed), install via ADB, push gt1.bin to Quest 3, and launch:
.\scripts\install_quest3.ps1 -BuildIfMissing -DiscPath "C:\path\to\Gran Turismo (USA) (Rev 1).bin" -Launch
```

What this does automatically:
- Installs `app\build\outputs\apk\debug\app-debug.apk` (`arm64-v8a`).
- Copies your `.bin` image to the **zero-permission Quest 3 path**:
  `/sdcard/Android/data/com.turismovr.app/files/gt1.bin`
- Optionally use `-UseFallbackDir` to push to `/sdcard/TurismoVR/gt1.bin` instead.

---

## 3. Option B — Install with SideQuest (Desktop App)

1. Open **SideQuest** (Advanced Installer) on your PC and verify the top-left dot is **green** (Quest 3 connected).
2. **Install the APK**:
   - Click the **Install APK file from folder on computer** icon in the top toolbar.
   - Select `TurismoVR\app\build\outputs\apk\debug\app-debug.apk`.
3. **Copy your `gt1.bin` disc image**:
   - Open SideQuest's **Manage files on the headset** (folder icon in top toolbar).
   - Navigate to:
     `Android/data/com.turismovr.app/files/`
     *(If the `files` folder does not exist yet, launch TurismoVR once or create the folder manually.)*
   - Upload/drag your Gran Turismo `.bin` file into that folder and rename it to **`gt1.bin`**.
   - *(Fallback location: `/sdcard/TurismoVR/gt1.bin`, which will prompt for Storage permission on first run.)*

> **Note:** Use the raw `.bin` file (MODE2/2352, ~693 MB for USA Rev 1 `SCUS-94194`), **not** a `.cue` or `.7z` archive.

---

## 4. Launching & Quest 3 VR Controls

1. On Quest 3, open **App Library** -> filter top-right dropdown to **Unknown Sources** -> select **TurismoVR**.
2. TurismoVR runs at **90 Hz / 120 Hz** via OpenXR (`XR_FB_display_refresh_rate`).

### Dual Steering & Cockpit Controls

| Control | Thumbstick Mode | 6DoF Virtual Wheel Mode |
| --- | --- | --- |
| **Steering** | Left Thumbstick X | Hold **Left/Right Grip** near the 3D cockpit wheel & turn (1-hand or 2-hand) |
| **Throttle** | Right Trigger (`R2`) | Right Trigger (`R2`) |
| **Brake / Reverse** | Left Trigger (`L2`) | Left Trigger (`L2`) |
| **Shift Up / Down** | **A** (Up) / **B** (Down) | **A** (Up) / **B** (Down) |
| **Recenter Seated View** | **X** or Long-Press Meta/Menu | **X** or Long-Press Meta/Menu |
| **Seat Height / Fore-Aft** | **Right Thumbstick** (Up/Down = Height, Left/Right = Fore-Aft) | **Right Thumbstick** |
| **Pause / VR Menu** | **Y** or Left Menu Button | **Y** or Left Menu Button |

Haptic feedback pulses on gear shifts, rev-limiter, kerb rumble, and collisions.
