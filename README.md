# BMW iDrive 6 (NBT Evo) - Apple CarPlay HUD and Cluster Navigation

**Version:** `v0.9.0-beta`

This software shows Apple CarPlay navigation on the Head-Up Display (HUD) or digital instrument cluster (KOMBI) in BMW NBT Evo ID6 cars.

When you start a CarPlay route, the HUD or cluster shows arrows, roundabouts, lanes, distance, and street names. When the route ends, the HUD or cluster clears automatically.

---

## Features

### Turn-by-Turn and Lane Guidance
- Shows turn arrows, roundabout exits, distance, and street names on the HUD or cluster.
- Shows recommended lane arrows (which lane to take) as you approach a turn.
- Keeps arrows stable when the app recalculates a route.

### High-Guidance View and Progress Bar
- Switches the HUD to the High-Guidance view when a turn is within 220 m.
- Shows a perspective road graphic, large turn arrows, roundabout exit numbers, and a live countdown bar.
- Uses a pure black background so the graphic stays transparent on the windshield.
- Works with Apple Maps, Google Maps, Yandex Navi, and Waze.
- Uses 0% CPU when no route is active.
- Falls back to standard HUD arrows if High-Guidance is off.

![High-Guidance HUD Preview](assets/high-guidance-preview.png)

### Waze Support
- Reads the Waze turn banner on the screen in Day and Night modes.
- Works in full-screen view and in CarPlay Dashboard split view.
- Shows turns, forks, highway exits, U-turns, arrival, roundabouts with exit numbers, distance, and street names.
- Starts automatically when Waze resumes a route after a car restart.
- Uses 0% capture CPU when Apple Maps, Google Maps, or Yandex Navi is active.

**NOTE:** Keep Waze visible on the CarPlay screen (full-screen or split view). iOS Waze does not send navigation data in the background.

### Automatic Yield to BMW Navigation
- Stops CarPlay HUD output when you start a built-in BMW navigation route.
- Does not cancel the built-in BMW route.
- Starts CarPlay HUD output again when the BMW route ends or when you start a new CarPlay route.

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

- I tested this software only on a BMW G30 (`NBTevo_Y21432J`) with a 6WB cluster and HUD.
- I do not support bench setups, retrofits, or other firmware versions.
- If your head unit uses a different `ipod-drvr-iap2.so` file, the hook turns itself off and runs stock software.

---

## Installation

On Windows, download and extract **[BMW-CarPlay-HUD-Installer.zip](https://github.com/ftojke/BMW-iDrive6-CarPlay-HUD/releases/latest/download/BMW-CarPlay-HUD-Installer.zip)** and double-click **`installer.bat`**
for **Install / Update**, **Uninstall**, **Check installed version**, or **Download logs**.

To collect diagnostics after a drive, park the car and select **4. Download logs** before restarting the head unit. This works with existing installations. Review the ZIP for private information before sharing it.

It transfers files over SSH without a USB drive or manually typed PowerShell commands.
Windows PowerShell and PuTTY `plink.exe` are required; ENET and previously enabled SSH
access are still needed.

See **[`install.md`](install.md)** for setup, safety checks, recovery, and the alternative manual USB method.

---

## Release Notes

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

*(KOMBI output is adapted from [NBT-AAD](https://github.com/Sq00ky/Supra-iDrive6-Android-Auto). iAP2 route guidance definitions are based on [mib2q-carplay-rgi](https://github.com/luka-dev/mib2q-carplay-rgi).)*