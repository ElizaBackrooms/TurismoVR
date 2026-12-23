# TurismoVR

A native OpenXR VR port of the original **Gran Turismo** (1997, PlayStation) for Meta Quest 3 — built from recovered game data and original C++20 code, running standalone on the headset. No PC streaming, no emulator shell: the game logic, physics, rendering, and cockpit are reimplemented natively and driven by the data on your own disc.

> **You supply the game.** This repository contains no copyrighted game assets. TurismoVR reads cars, courses, textures, and music at runtime from a Gran Turismo `.bin` disc image that you provide from a copy you own.

## What it does

- **Native OpenXR stereo rendering** on Quest 3 (also Quest 2 / Pro / 3S), 90 Hz / 120 Hz via `XR_FB_display_refresh_rate`
- **Disc-data driven**: ISO9660 reader, GTZIP decompression, TIM texture decoding, car/course loaders parse the original disc formats directly
- **Reimplemented simulation**: tire/suspension model, engine and drivetrain, course collision, and AI drivers (`core/physics/`)
- **6DoF cockpit**: modeled JDM GT cockpit (GLB), virtual steering wheel you grab with tracked hands, plus thumbstick steering mode
- **Audio engine** with music-track enumeration and streaming from disc data
- ~42,000 lines of C++ across disc, physics, render, VR, and audio layers, with a host-side test suite (`tests/`)

## Architecture

| Layer | Path | Role |
| --- | --- | --- |
| Disc | `core/disc/` | ISO9660, GTZIP, TIM textures, car/course/system data loaders |
| Physics | `core/physics/` | Tire/suspension, drivetrain, collision, AI drivers |
| Render | `core/render/` | VR renderer, GLB cockpit loader, bitmap-font UI |
| VR | `core/vr/` | OpenXR session, tracked input, Android entry point |
| Audio | `core/audio/` | Engine audio and disc music streaming |
| App | `app/` | Android/Gradle shell (`com.turismovr.app`, arm64-v8a, minSdk 32) |

## Build and install

You need Android Studio / SDK 34 + NDK, a Quest in developer mode, and your own Gran Turismo disc image renamed to `gt1.bin` (raw MODE2/2352 `.bin`, not `.cue`/`.7z`).

```powershell
# Build, install via ADB, push your disc image, and launch:
.\scripts\install_quest3.ps1 -BuildIfMissing -DiscPath "C:\path\to\Gran Turismo (USA).bin" -Launch
```

The disc image goes to `/sdcard/Android/data/com.turismovr.app/files/gt1.bin` on the headset. Full SideQuest and manual-install steps, plus controls, are in [scripts/SIDEQUEST_GUIDE.md](scripts/SIDEQUEST_GUIDE.md).

Host tests build with CMake from `tests/` and cover physics, disc assets, game session, and cockpit/VR/audio behavior.

## Status

Active development. This is a preservation-style port: original code and tooling, your disc, modern standalone VR hardware. Expect rough edges; issues and test reports from real headsets are welcome.

## Related projects

- [Turismo2VR](https://github.com/ElizaBackrooms/Turismo2VR) — the Gran Turismo 2 counterpart
- [silent-hill-decomp](https://github.com/ElizaBackrooms/silent-hill-decomp) — matching decompilation work feeding a Quest VR standalone

## Legal

Fan-made preservation project, not affiliated with Polyphony Digital or Sony Interactive Entertainment. Gran Turismo is a trademark of its respective owner. No game assets are distributed here; you must supply data from a copy you legally own.
