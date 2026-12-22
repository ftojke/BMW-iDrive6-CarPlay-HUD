# BMW iDrive 6 | CarPlay navigation on the HUD and instrument cluster

**v0.9.1-beta** for BMW NBT Evo ID6. See turns, distances and street names on the head-up display or digital instrument cluster while using Apple Maps, Google Maps, Yandex Navi or Waze.

## What's new in v0.9.1-beta

### Standalone Windows installer

- Run one EXE to check compatibility, test the package in RAM, install, update, uninstall or download diagnostic logs.
- Enter your SSH password once per session. Changing the IP address or port clears the masked password. The installer never saves it to disk.
- Installation, updates and removal stop if CarPlay is active or the installer cannot verify its state. The check runs again just before enabling writes.
- The installer saves a local backup, verifies staged files and attempts to roll back incomplete changes. It checks that the filesystem is read-only again before reporting success.

### Navigation and diagnostics

- **US and UK distances** follow CarPlay's miles, feet or yards. US distances show the same number and unit the navigation app sends to CarPlay. If the app sends no usable text, distances below 1,000 ft round to the nearest 50 ft, or 10 ft below 100 ft.
- **Start On** stays visible until CarPlay advances to the next maneuver. Arrival shows the destination name or address when supplied.
- **Waze** filters snow overlay artifacts when reading the turn banner.
- **RAM logs** are capped at 640 KiB combined. The main and Waze logs each get 256 KiB and High-Guidance gets 128 KiB. Repeated messages are suppressed for five seconds.

## Downloads

| Install v0.9.1-beta | Download | What you need |
| --- | --- | --- |
| **1. Windows installer** | [Standalone EXE](https://github.com/ftojke/BMW-iDrive6-CarPlay-HUD/releases/download/v0.9.1-beta/BMW-CarPlay-HUD-Installer-v0.9.1-beta.exe) / [ZIP with guide](https://github.com/ftojke/BMW-iDrive6-CarPlay-HUD/releases/download/v0.9.1-beta/BMW-CarPlay-HUD-Installer-v0.9.1-beta.zip) | Windows 10/11 x64 and ENET. SSH is built in. No PuTTY or USB drive needed. |
| **2. Manual installation** | [USB files ZIP](https://github.com/ftojke/BMW-iDrive6-CarPlay-HUD/releases/download/v0.9.1-beta/BMW-CarPlay-HUD-USB-v0.9.1-beta.zip) | Copy the extracted files to a USB drive, then run the [SSH instructions](install.md#manual-installation). |

**Previous version** | [Download v0.9.0-beta Windows installer](https://github.com/ftojke/BMW-iDrive6-CarPlay-HUD/releases/download/v0.9.0-beta/BMW-CarPlay-HUD-Installer.zip) | [Old release and source code](https://github.com/ftojke/BMW-iDrive6-CarPlay-HUD/releases/tag/v0.9.0-beta)

Both methods require an ENET connection and SSH access already enabled on the head unit. **Park the car, keep power stable and disconnect CarPlay before making changes.** Read the [installation and recovery guide](install.md) first. The Windows EXE is unsigned.

## Features

### Turn-by-Turn Guidance
- Shows turn arrows, roundabout exits, distance, and street names on the HUD or cluster.
- Keeps arrows stable when the app recalculates a route.
- RC3 shows short Apple Maps instructions when they include the complete road name. For generic instructions, the street name stays visible.

![Turn left onto Park Avenue in 350 m or exit right onto Airport Road in 600 m](assets/turn-arrows-a49f42ff.png)

### High-Guidance View and Progress Bar
- Switches the HUD to the High-Guidance view when a turn is within 220 m.
- Shows a perspective road graphic, turn arrows, roundabout exit numbers and a live countdown bar.
- RC5 uses BMW's native lane arrows in both views for ordinary lanes. When a lane has multiple directions and the whole row is supported, High Guidance draws the recommended branch in white and the other branches in grey. Unsupported rows keep BMW's single arrow per lane.
- Apple Maps can request lanes up to 1,200 m before a maneuver. The default range without that request remains 800 m. Short Apple Maps instructions such as “Merge onto M621” and “Start on Main Street” keep the road named in the instruction.
- Uses a pure black background so the graphic stays transparent on the windshield.
- Works with Apple Maps, Google Maps, Yandex Navi, and Waze.
- Uses 0% CPU when no route is active.
- Falls back to standard HUD arrows if High-Guidance is off.

![High-Guidance HUD Preview](assets/high-guidance-preview.png)

### Waze Support
- Reads the Waze turn banner on the screen in Day and Night modes.
- Works in full-screen view and in CarPlay Dashboard split view.
- In full-screen Waze, the HUD or cluster can show lane recommendations when the banner displays a clear row of arrows. The reader needs two matching frames. For lanes with several directions it uses the highlighted arrow. Dashboard split view shows the maneuver without lane recommendations.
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

- Earlier builds were tested on a BMW G30 (`NBTevo_Y21432J`) with a 6WB cluster and HUD. The new installer still needs a full in-car test.
- I do not support bench setups, retrofits, or other firmware versions.
- If your head unit uses a different `ipod-drvr-iap2.so` file, the hook turns itself off and runs stock software.

---

## Previous releases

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
