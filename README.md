# BMW iDrive 6 (NBT Evo) - Native Apple CarPlay HUD & Cluster Turn-by-Turn

Native **Apple CarPlay** turn-by-turn navigation (**Apple Maps**, **Google Maps**, **Yandex Navi**, and **Waze**) on the **Head-Up Display (HUD)** and **digital instrument cluster (KOMBI)** for BMW **NBT Evo ID6** head units.

Arrows, roundabouts, distance, and street names appear automatically on the HUD and cluster whenever a CarPlay route is active, and clear as soon as the route ends.

---

## What's New

- **Turn Countdown Progress Bar & High-Guidance View (`cphud-hg`)** - Within `<= 220 m` of an upcoming maneuver, the HUD automatically switches from the compact arrow to BMW's native High-Guidance view (`GS 3`), showing a cleaner perspective lane graphic, crisp anti-aliased arrows (turns, highway exits, forks, U-turns, and roundabouts with exit numbers), and a live BMW-amber countdown progress bar draining smoothly to `0 m`.
  - Works across **all** supported apps (**Apple Maps**, **Google Maps**, **Yandex Navi**, and **Waze**).
  - Pure black background renders 100% transparent on the windshield.
  - Stays completely idle (`0%` CPU) when no route is active, and falls back automatically to standard HUD arrows if disabled or unsupported.

![High-Guidance HUD Preview](assets/high-guidance-preview.png)

- **Waze HUD & Cluster Support (`cphud-waze`)** - Improved daytime banner recognition (dynamic distance/icon tracking during banner animations, better highway exit vs. fork distinction, and 2-line street name support) alongside full-screen and CarPlay Dashboard split-view support (Day & Night).
  - Supports **turns, forks, exits, U-turns, arrival, and roundabouts with exit numbers**, plus distance and street names (with Latin diacritics).
  - Activates automatically only when Waze is guiding (`~4.5%` CPU, `~3.4 MB` RAM on OMAP5) and stays completely idle (`0%` capture CPU) when Apple Maps, Google Maps, or Yandex Navi is active.
  - **Note:** Because Waze does not transmit guidance data in the background, **Waze must remain visible on screen - either full-screen or in CarPlay Dashboard split view** - for HUD/cluster updates to display.

---

## Disclaimer - Use at Your Own Risk

**I am not responsible for anything you do to your car or head unit. Execute commands and modify files at your own risk - if you break something, only BMW can reflash your head unit. This software is provided as-is, with no warranty.**

- **Tested ONLY on a BMW G30 (`NBTevo_Y21432J`) with a 6WB digital cluster and HUD.**
- No support is provided for bench setups, retrofits, or other firmware versions.
- If your head unit has a different `ipod-drvr-iap2.so` binary, the hook automatically disables itself and runs 100% stock.

---

## License

Licensed under the **PolyForm Noncommercial License 1.0.0** ([`LICENSE`](LICENSE)).

**This project is free for personal, non-commercial use. Selling it, charging for installation, or bundling it with paid products/services is strictly prohibited.** If you paid for this, you were scammed.

*(KOMBI SOME/IP output is adapted from [NBT-AAD](https://github.com/Sq00ky/Supra-iDrive6-Android-Auto); iAP2 Route Guidance TLV definitions are based on [mib2q-carplay-rgi](https://github.com/luka-dev/mib2q-carplay-rgi).)*

---

## Supported Apps

| App | Status | Notes |
|---|---|---|
| **Apple Maps** | **Working** | Native iAP2 Route Guidance on HUD & cluster |
| **Google Maps** | **Working** | Native iAP2 Route Guidance on HUD & cluster |
| **Yandex Navi** | **Working** | Native iAP2 Route Guidance on HUD & cluster |
| **Waze** (iOS) | **Working (via `cphud-waze`)** | Reads Waze's turn banner via QNX `libscreen` (turns, forks, roundabouts with exit numbers, distance & street name) in both **full-screen** and **CarPlay Dashboard split view** (Day & Night). **Waze must be visible on screen (full-screen or split view)** because iOS Waze does not send route guidance over iAP2. Automatically idles at 0% capture CPU whenever Apple Maps, Google Maps, or Yandex Navi is active. |

---

## Installation

See **[`install.md`](install.md)** for the step-by-step USB + SSH installation and rollback guide.