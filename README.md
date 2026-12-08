# BMW iDrive 6 (NBT Evo) - Native Apple CarPlay HUD & Cluster Turn-by-Turn

Native **Apple CarPlay** turn-by-turn navigation (**Apple Maps**, **Google Maps**, **Yandex Navi**, and **Waze**) on the **Head-Up Display (HUD)** and **digital instrument cluster (KOMBI)** for BMW **NBT Evo ID6** head units.

Arrows, roundabouts, distance, and street names appear automatically on the HUD and cluster whenever a CarPlay route is active, and clear as soon as the route ends.

---

## What's New

- **Waze HUD & Cluster Support (`cphud-waze`)** - Waze does not send route guidance over CarPlay/iAP2 (not even on newer iDrive versions). Our standalone `cphud-waze` sidecar bridges that gap natively on NBT Evo ID6 by reading Waze's on-screen turn banner via QNX `libscreen` and feeding BMW's native KOMBI/HUD arrows:
  - Supports **turns, forks, U-turns, arrival, and roundabouts with exit numbers**, plus distance and street names (with Latin diacritics).
  - Works in **full-screen Waze** and **CarPlay Dashboard split view** (both Day and Night themes).
  - Activates automatically only when Waze is guiding (`~4.7%` CPU, `~3.3 MB` RAM on OMAP5) and stays completely idle (`0%` capture CPU) when Apple Maps or Google Maps is active.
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