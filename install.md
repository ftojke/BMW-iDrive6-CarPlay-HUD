# Installation Guide

> **Use at your own risk.** Tested only on a BMW G30 with `NBTevo_Y21432J`.

## Prerequisites (Both Methods)

1. **OBD2-to-ENET cable** connected to your laptop.
2. **SSH access** already enabled on your NBT Evo head unit (`hu-omap`).
   - If your head unit does not already have SSH open, tools like [Bavarian SSH Client](https://ssh.bavarian-aa.uk/) and [TurboCode Proxy](https://turbocode.shop/bmw-remote-enet-tool/) are commonly used to open temporary SSH access. **We have not tested those third-party tools and do not guarantee or support them - use them at your own risk.**
3. **Disconnect/disable CarPlay** on your iPhone before installing, updating, or uninstalling.

## Choose an Installation Method

| Method | Best For | Extra Requirements |
|---|---|---|
| **[Option 1: Windows Installer (`installer.bat`)](#option-1-windows-installer-installerbat---no-usb)** | Most Windows users (no USB, no manual commands) | Windows 10/11 + [PuTTY](https://www.putty.org/) (`plink.exe`) |
| **[Option 2: Manual Installation (USB + SSH)](#option-2-manual-installation-usb--ssh)** | macOS / Linux / advanced users | FAT32/exFAT USB drive + SSH client |

---

## Option 1: Windows Installer (`installer.bat` - No USB)

> The Windows installer automates file transfer, backups, self-tests, and installation over SSH. It does **not** enable SSH or configure your Ethernet adapter. Compatibility is checked by verifying `ipod-drvr-iap2.so` (not by NBT firmware version string). Automated host tests cover its transaction and error paths; it has not yet been validated end-to-end on a real head unit.

1. Download **[BMW-CarPlay-HUD-Installer.zip](https://github.com/ftojke/BMW-iDrive6-CarPlay-HUD/releases/latest/download/BMW-CarPlay-HUD-Installer.zip)** (from [Releases](https://github.com/ftojke/BMW-iDrive6-CarPlay-HUD/releases/latest)) and extract all files to a folder.
2. Install current [PuTTY](https://www.putty.org/) (`plink.exe` with `-pwfile` support). The installer searches standard PuTTY install paths and `PATH`, or you can place `plink.exe` in `tools\`.
3. Connect ENET, keep the car awake on a stable power supply, and disconnect/disable CarPlay on your iPhone.
4. Double-click **`installer.bat`**. On startup it automatically checks:
   - PuTTY `plink.exe` and all local package files,
   - ENET / SSH reachability (`169.254.199.119:22`),
   - SSH login (`Enter SSH password, default is ts&SK412`), `hu-omap / QNX`, CarPlay files, `ipod-drvr-iap2.so` compatibility, and whether the unit is stock or already has a version installed.

   It then prints either **`Ready to install.`** (or **`Ready to install (update) or uninstall.`**) or **`Issues found:`** listing every blocker before showing the menu:

   ```text
   1. Install / Update
   2. Uninstall
   3. Check installed version
   4. Download logs (read-only)
   0. Exit
   ```

5. Choose an option:
   - **`1. Install / Update`** - backs up originals to `p0\installer_backup_*` (current-user-only ACL), uploads and SHA-256 verifies every file, runs self-tests, activates the wrapper and `[ident]` config, and remounts `/fs/sda0` read-only.
   - **`2. Uninstall`** - restores stock `mm-ipod` and `iap2_Wifi.cfg` and removes HUD files (`/opt/aa-cp`, `/var/opt/aa-cp`).
   - **`3. Check installed version`** - read-only check; prints stock or the version recorded in `/opt/aa-cp/VERSION` (older manual installs show `Installed, version unknown`).
   - **`4. Download logs`** - collects available logs from an existing installation without changing files on the head unit. Park the car and use this option before you restart the head unit. No update is required.
6. **After an installation, update or uninstall, reboot the head unit** (hold the volume knob down for ~30 seconds), connect your iPhone, and start a route in **Apple Maps**, **Google Maps**, **Yandex Navi**, or **Waze**.

### Diagnostic ZIP

Option 4 saves `CarPlay-HUD-Logs-*.zip` next to `installer.bat`. It includes the available non-empty logs (`cphud.log`, `cphud_hg.log`, `cphud_waze.log`) and a collection report in `mount.txt`. If QNX omits the mount flags for `/fs/sda0`, the report shows `unknown`. Check the file count and remove private information such as street names before sharing. The installer does not upload the archive.

**Notes:**
- **SSH host key:** On each run, the installer automatically reads the connected head unit's current SSH host key for that session (so connecting to different cars or temporary SSH sessions works seamlessly without stale cached keys).
- **Local SSH tunnel:** If using a local port forward (e.g. `127.0.0.1:6969`), select an option from the menu and enter the address, port, and SSH password.
- **Staging & backups:** Files are staged and SHA-256 verified in RAM (`/dev/shmem`) and self-tested before `/fs/sda0` is remounted writable. Local backups are saved in `p0\installer_backup_*` (keep them private as CarPlay config may contain credentials).
- **CLI flags (advanced):** `tools\windows_installer.ps1` also accepts `-Action Install|Uninstall|Check`, `-ComputerName`, `-Port`, `-PlinkPath`, and `-PasswordFile`.

---

## Option 2: Manual Installation (USB + SSH)

### Step 1: Prepare the USB Drive

Copy these files from this repository to the **root** of your FAT32/exFAT USB flash drive:

- `build/libnbt_carplay_hud_real.so`
- `build/cphud-waze` *(optional - required for Waze HUD/cluster support)*
- `build/cphud-hg` *(optional - G30 High-Guidance perspective arrow & countdown progress bar within 220 m)*
- `hook/mm-ipod-wrapper.sh`
- `hook/iap2_ident.cfgfrag`

Plug the USB drive into the car's USB port and **disconnect your iPhone from CarPlay** (or turn CarPlay off on the phone).

---

### Step 2: Install via SSH

Open Terminal / PowerShell and connect to the head unit via SSH:

```bash
ssh root@169.254.199.119 -o HostKeyAlgorithms=+ssh-dss -m hmac-sha1
# Or if using a local port forward (e.g. port 6969):
# ssh root@127.0.0.1 -o HostKeyAlgorithms=+ssh-dss -m hmac-sha1 -p 6969
# (If you land on hu-jacinto, switch to hu-omap first: on -f /net/hu-omap/ /bin/sh)
```

Find your USB drive name in `/mnt/` and run the install commands:

```sh
ls -l /mnt/
# Replace umassXXXXX below with your actual USB folder name from ls -l /mnt/
USB=/mnt/umassXXXXX

mount -uw /fs/sda0
mkdir -p /fs/sda0/opt/aa-cp
cp "$USB/libnbt_carplay_hud_real.so" /fs/sda0/opt/aa-cp/libnbt_carplay_hud.so
cp "$USB/cphud-waze"                 /fs/sda0/opt/aa-cp/cphud-waze
cp "$USB/cphud-hg"                   /fs/sda0/opt/aa-cp/cphud-hg
cp "$USB/mm-ipod-wrapper.sh"         /fs/sda0/opt/aa-cp/mm-ipod-wrapper.sh
chmod 755 /fs/sda0/opt/aa-cp/libnbt_carplay_hud.so /fs/sda0/opt/aa-cp/cphud-waze /fs/sda0/opt/aa-cp/cphud-hg /fs/sda0/opt/aa-cp/mm-ipod-wrapper.sh

# Self-tests (must print "QNX" + "rc=0", "cphud-waze ok" + "rc=0", and "cphud-hg ok" + "rc=0"):
LD_PRELOAD=/opt/aa-cp/libnbt_carplay_hud.so NBT_CARPLAY_SELFTEST=1 /bin/uname && echo "rc=$?"
/opt/aa-cp/cphud-waze --selftest && echo "rc=$?"
/opt/aa-cp/cphud-hg --selftest && echo "rc=$?"

# Back up stock mm-ipod and install wrapper:
test -f /fs/sda0/opt/conn/bin/carplay/mm-ipod.real || mv /fs/sda0/opt/conn/bin/carplay/mm-ipod /fs/sda0/opt/conn/bin/carplay/mm-ipod.real
cp /fs/sda0/opt/aa-cp/mm-ipod-wrapper.sh /fs/sda0/opt/conn/bin/carplay/mm-ipod
chmod 755 /fs/sda0/opt/conn/bin/carplay/mm-ipod

# Back up iap2_Wifi.cfg and enable Route Guidance message IDs:
CFG=/var/opt/conn/carplay/iap2_Wifi.cfg
test -f "$CFG.orig" || cp "$CFG" "$CFG.orig"
grep -q '^\[ident\]' "$CFG" || cat "$USB/iap2_ident.cfgfrag" >> "$CFG"

mount -ur /fs/sda0
```

**Reboot the head unit** (hold the volume knob down for ~30 seconds), connect your iPhone, and start a route in **Apple Maps**, **Google Maps**, or **Waze**.

> **Waze note:** Waze must be visible on the CarPlay screen (**full-screen** or **CarPlay Dashboard split view**, Day or Night) for HUD/cluster turns to appear, since iOS Waze does not send route guidance in the background.

---

### Manual Uninstall / Restore Stock

To revert everything back to 100% factory stock over SSH:

```sh
slay -s TERM -Q cphud-hg 2>/dev/null || true
sleep 1
slay -Q cphud-waze 2>/dev/null || true
slay -Q cphud-hg 2>/dev/null || true
rm -f /dev/shmem/cphud_hg.* /dev/shmem/cphud_waze.*
mount -uw /fs/sda0
test -f /fs/sda0/opt/conn/bin/carplay/mm-ipod.real && mv -f /fs/sda0/opt/conn/bin/carplay/mm-ipod.real /fs/sda0/opt/conn/bin/carplay/mm-ipod
rm -rf /fs/sda0/opt/aa-cp /var/opt/aa-cp
test -f /var/opt/conn/carplay/iap2_Wifi.cfg.orig && cp /var/opt/conn/carplay/iap2_Wifi.cfg.orig /var/opt/conn/carplay/iap2_Wifi.cfg && rm /var/opt/conn/carplay/iap2_Wifi.cfg.orig
mount -ur /fs/sda0
```

Then reboot the head unit (hold the volume knob for ~30 seconds).
