# BMW iDrive 6 | CarPlay navigation on the HUD and instrument cluster

**v0.9.2-beta** for BMW NBT Evo (iDrive 5 / iDrive 6). See turns, lane guidance, distances and street names on the head-up display or digital instrument cluster while using Apple Maps, Google Maps, Yandex Navi or Waze.

## What's new in v0.9.2-beta

### Experimental F-series MOST support and automatic cluster detection

- **Automatic cluster detection:** **Test in RAM** and **Install / Update** in the Windows installer automatically detect **Ethernet KOMBI** (G-series) vs **MOST `HUDTerminal`** (F-series with NBT Evo ID5/ID6) and deploy the matching sidecar (`cphud-hg` or `cphud-most`).
- **F-series HUD and 6WB support:** Supports simultaneous **6WB digital cluster + windshield HUD** (`82/00` and `82/02`) as well as **6WA + HUD** on F-series cars.
- **Diacritics and Check Control priority:** Automatically sends road names with non-Latin-15 diacritics (such as Polish, Central/Eastern European and Cyrillic letters) in UTF-16 and yields priority whenever BMW Check Control or safety alerts draw on the cluster or HUD.

### Combined lane guidance and High-Guidance upgrades

- **Native and combined lane arrows:** Single-direction lanes use BMW's native lane arrows in both compact and High-Guidance views. When a lane allows multiple directions, High-Guidance renders the recommended branch in bright white and other permitted branches in grey.
- **Extended lane coverage:** Supports full-screen **Waze lane guidance** and honors Apple Maps lane requests up to 1,200 m before a maneuver.
- **Refined High-Guidance graphics:** Compact, factory-proportioned High-Guidance view with an upward-draining amber countdown bar, straight-down 180-degree roundabout U-turn exits and a checkered **finish flag** on arrival.

### Distance accuracy, CarPlay instructions and diagnostics

- **Exact US and UK distances:** US (`mi` / `ft`) displays the exact distance number and unit sent by Apple Maps and Google Maps to CarPlay. UK (`mi` / `yd`) switches to yards at ~330 yd and counts down in 10 yd steps to `0 yd`.
- **Richer Apple Maps instructions:** Preserves `Start on`, `Merge onto`, motorway identifiers (such as `A64` and `M62`), and maneuver descriptions when turning into unnamed roads or parking lots. Hides next-turn road names beyond ~1 mile and keeps active routes alive across 60-second traffic-light pauses.
- **Waze roundabout recognition:** Detects Waze roundabouts both with and without interior exit numbers and filters horizontal slide-transition text clipping.
- **Built-in route recorders:** Adds **Additional diagnostics** in the Windows installer with one-click **Waze banner** and **Apple Maps / Google Maps** recorders.

## Downloads

| Install v0.9.2-beta | Download | What you need |
| --- | --- | --- |
| **1. Windows installer** | [Standalone EXE](https://github.com/ftojke/BMW-iDrive6-CarPlay-HUD/releases/download/v0.9.2-beta/BMW-CarPlay-HUD-Installer-v0.9.2-beta.exe) / [ZIP with guide](https://github.com/ftojke/BMW-iDrive6-CarPlay-HUD/releases/download/v0.9.2-beta/BMW-CarPlay-HUD-Installer-v0.9.2-beta.zip) | Windows 10/11 x64 and ENET. SSH is built in (default password is `ts&SK412`). No PuTTY or USB drive needed. |
| **2. Manual installation** | [USB files ZIP](https://github.com/ftojke/BMW-iDrive6-CarPlay-HUD/releases/download/v0.9.2-beta/BMW-CarPlay-HUD-USB-v0.9.2-beta.zip) | Copy the extracted files to a USB drive, then run the [SSH instructions](install.md#manual-installation). |

**Previous version** | [Download v0.9.1-beta Windows installer](https://github.com/ftojke/BMW-iDrive6-CarPlay-HUD/releases/download/v0.9.1-beta/BMW-CarPlay-HUD-Installer-v0.9.1-beta.exe) | [Old release and source code](https://github.com/ftojke/BMW-iDrive6-CarPlay-HUD/releases/tag/v0.9.1-beta)

Both methods require an ENET connection and SSH access already enabled on the head unit. **Park the car, keep power stable and disconnect CarPlay before making changes.** Read the [installation and recovery guide](install.md) first. The Windows EXE is unsigned. A macOS installer (macOS 13 or later, ad-hoc signed) is also available: see the [macOS section](install.md#macos-installer).

## Features

### Turn-by-Turn Guidance (G-Series Ethernet and F-Series MOST)
- Shows turn arrows, roundabout exits, lane recommendations, distance and street names on the HUD or digital cluster.
- Automatically detects G-series Ethernet clusters (`cphud-hg`) and F-series MOST clusters/HUDs (`cphud-most`) during installation.
- Keeps arrows stable when the app recalculates a route or pauses updates while stationary.
- Shows short Apple Maps instructions when they include the road name, `Start on`, `Merge onto`, or an unnamed destination maneuver (such as turning into a parking lot).

![Turn left onto Park Avenue in 350 m or exit right onto Airport Road in 600 m](assets/turn-arrows-a49f42ff.png)

### High-Guidance View and Progress Bar (G-Series Ethernet)
- Switches the HUD or 6WB cluster to the High-Guidance view when a turn is within 220 m.
- Shows a perspective road graphic, turn arrows, roundabout exit numbers, a checkered arrival flag and a live upward-draining countdown bar.
- Uses BMW's native lane arrows in both views for single-direction lanes. When a lane has multiple directions and the whole row is supported, High-Guidance draws the recommended branch in white and the other branches in grey.
- Apple Maps can request lanes up to 1,200 m before a maneuver (800 m default range otherwise).
- Uses a pure black background so the graphic stays transparent on the windshield.
- Works with Apple Maps, Google Maps, Yandex Navi and Waze, with 0% CPU when no route is active.

![High-Guidance HUD Preview](assets/high-guidance-preview.png)

### Waze Support
- Reads the Waze turn banner on the screen in Day and Night modes.
- Works in full-screen view and in CarPlay Dashboard split view.
- Supports lane guidance in full-screen Waze when the banner displays a clear row of lane arrows.
- Shows turns, forks, highway exits, U-turns, arrival, roundabouts (with or without interior exit numbers), distance and street names, while filtering snow and transition artifacts.
- Starts automatically when Waze resumes a route after a car restart and uses 0% capture CPU when another navigation app is active.

**NOTE:** Keep Waze visible on the CarPlay screen (full-screen or split view). iOS Waze does not send navigation data in the background.

### Automatic Yield to BMW Navigation and Vehicle Alerts
- Stops CarPlay HUD output when you start a built-in BMW navigation route without canceling the BMW route, and resumes when the BMW route ends.
- Yields priority on MOST clusters and HUDs whenever vehicle Check Control or safety alerts are displayed.

---

## Supported Apps

| App | Status | Notes |
|---|---|---|
| **Apple Maps** | Working | Native CarPlay navigation on HUD or cluster. |
| **Google Maps** | Working | Native CarPlay navigation on HUD or cluster. |
| **Yandex Navi** | Working | Native CarPlay navigation on HUD or cluster. |
| **Waze** (iOS) | Working | Uses `cphud-waze`. Keep Waze visible on screen (full-screen or split view). |

---

## Safety and Limits

**CAUTION:** YOU USE THIS SOFTWARE AT YOUR OWN RISK. DO NOT RUN COMMANDS OR CHANGE FILES UNLESS YOU ACCEPT THIS RISK. IF YOU DAMAGE THE HEAD UNIT, ONLY BMW CAN REFLASH IT. THIS SOFTWARE HAS NO WARRANTY.

- Tested on BMW G-series Ethernet clusters (including G30, G01 and G11) and F-series MOST clusters/HUDs with NBT Evo ID5/ID6 (including F36 6WB + HUD, F30 and F83 6WA + HUD). Always run **Test in RAM** while parked with the cluster awake before installing.
- I do not support bench setups, retrofits, or incompatible firmware versions.
- If your head unit uses a different `ipod-drvr-iap2.so` file, the hook turns itself off and runs stock software.

---

## Previous releases

### `v0.9.1-beta`

- **Standalone Windows installer:** Single `.exe` with built-in SSH (enter your SSH password, default `ts&SK412`, once per session; never saved to disk), CarPlay-disconnected safety checks, local backup, staged self-tests and read-only verification.
- **Navigation and diagnostics:** Initial automatic US/UK imperial distance detection, `Start On` hold, destination address on arrival, Waze snow-overlay filtering and 640 KiB bounded RAM logs.

### `v0.9.0-beta`

**Added**
- Added native CarPlay lane guidance (recommended lane arrows before a turn) on the HUD or 6WB cluster.
- Added route recalculation smoothing so arrows do not flicker or drop during reroutes.
- Added exact roundabout exit angles when an app does not send an exit angle.
- Added automatic yield to built-in BMW navigation routes.

**Fixed**
- Fixed a bug where the turn arrow briefly disappeared next to the street name when the HUD switched between standard view and High-Guidance view.
- Fixed a bug where Waze did not show on the HUD after a car restart until you started a new route.
- Fixed false 0 m distance drops and street name flicker in Waze.

### Earlier Releases

- **High-Guidance Progress Bar and Waze Daytime Fixes:** Added the High-Guidance countdown bar within 220 m and improved Waze daytime banner reading.
- **Waze Support ([#5](https://github.com/ftojke/BMW-iDrive6-CarPlay-HUD/pull/5)):** Added `cphud-waze` for full-screen and CarPlay Dashboard split view.
- **Roundabout Exit Arrows and Yandex Navi ([#3](https://github.com/ftojke/BMW-iDrive6-CarPlay-HUD/pull/3)):** Added roundabout exit arrows with exit numbers and documented Yandex Navi support.
- **Initial Release:** Added native CarPlay HUD or cluster navigation for Apple Maps and Google Maps on BMW NBT Evo ID6.

---

## License

This project uses the **PolyForm Noncommercial License 1.0.0** ([`LICENSE`](LICENSE)).

This software is free for personal, non-commercial use. Do not sell this software, charge for installation, or bundle it with paid products or services. If you paid for this software, you were scammed.

*(KOMBI output is adapted from [NBT-AAD](https://github.com/Sq00ky/Supra-iDrive6-Android-Auto). iAP2 route guidance definitions are based on [mib2q-carplay-rgi](https://github.com/luka-dev/mib2q-carplay-rgi). MOST support is adapted from [nbtevo-carplay-advanced](https://github.com/st1ng/nbtevo-carplay-advanced/tree/19a21c8dced60e4b59941b929ad7ccd2d3f02a71) - Required Notice: Copyright 2026 nbtevo-carplay-advanced contributors, PolyForm Noncommercial 1.0.0, including Mapbox maneuver drawings under ISC; see [`src/most/NOTICE`](src/most/NOTICE).)*
