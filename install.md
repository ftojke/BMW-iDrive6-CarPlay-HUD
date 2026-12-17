# Installation Guide | v0.9.1-beta

## Download logs from an existing installation

You can collect logs from an earlier version without updating it. After the test drive, park the vehicle. Keep the head unit on. Collect the logs before a restart.

1. Connect ENET and run `BMW-CarPlay-HUD-Installer-v0.9.1-beta.exe`.
2. Enter the head unit address, port and SSH password.
3. Select **Download logs** and verify the SSH fingerprint.
4. Select **Open folder** to find `CarPlay-HUD-Logs-*.zip`. Check the file count on the screen.
5. Review the files for private information, including street names, before you share them. The installer does not send the ZIP to anyone.

The ZIP includes available non-empty logs (`cphud.log`, `cphud_hg.log`, `cphud_waze.log`) and a report in `mount.txt`. The report includes only the mount entry for `/fs/sda0`. If QNX omits the flags, the mount line cannot confirm read-only mode. A mount report alone does not show navigation events.

## Install or update

The Windows installer includes its SSH client. After updating, use **Check version** to confirm `v0.9.1-beta`.

The HUD automatically restarts each diagnostic log before the next entry would exceed its limit. The three default logs in RAM share a total budget of 640 KiB. After installation, routine log maintenance requires no manual reboot.

### What to check

- Start a route in Apple Maps. Check whether the HUD keeps the starting street until CarPlay changes to the first turn.
- Compare the HUD and CarPlay near 900 ft, 500 ft and below 100 ft. Please report the app, both distances and whether the difference persists for more than one step.
- At arrival, check whether the HUD shows the destination supplied by CarPlay.
- If you also use Waze, check the banner with the snow overlay visible.

Have a passenger record observations or review them when parked. This build has been tested in an emulator. Vehicle validation is pending.


> **Use at your own risk.** Tested only on a BMW G30 with `NBTevo_Y21432J`.

## Prerequisites

1. **OBD2-to-ENET cable** connected to your laptop.
2. **SSH access** already enabled on your NBT Evo head unit (`hu-omap`).
   - If your head unit does not already have SSH open, tools like [Bavarian SSH Client](https://ssh.bavarian-aa.uk/) and [TurboCode Proxy](https://turbocode.shop/bmw-remote-enet-tool/) are commonly used to open temporary SSH access. **We have not tested those third-party tools and do not guarantee or support them - use them at your own risk.**
3. **Disconnect/disable CarPlay** on your iPhone before installing, updating, or uninstalling.

## Choose an Installation Method

| Method | Best For | Extra Requirements |
|---|---|---|
| **[Windows installer](#windows-installer)** | Most Windows users (no USB, no manual commands) | Windows 10/11 x64 |
| **[Manual installation](#manual-installation)** | macOS / Linux / advanced users | FAT32/exFAT USB drive + SSH client |

---

## Windows installer

1. Extract `BMW-CarPlay-HUD-Installer-v0.9.1-beta.zip` and run the EXE. Park the car and keep power stable.
2. Connect ENET, enter the address, port and SSH password, and select **Check version**. Verify the SSH fingerprint before continuing. The masked password stays in the window until cleared, the endpoint changes or the app closes.
3. Select **Test in RAM** to verify temporary transfers, loader tests and read-only status without installation.
4. Disconnect CarPlay before selecting **Install / Update** or **Uninstall**. Keep it disconnected throughout the operation. The EXE refuses to enable writes if the CarPlay Wi-Fi process is active or the check fails. Review the confirmation and wait for the final read-only and file checks before restarting the head unit.
5. Use **Open folder** for activity logs and backups. Keep backups private. See [the installer guide](installer/README.md) for details.

## Manual installation

### Step 1: Prepare the USB Drive

Extract **`BMW-CarPlay-HUD-USB-v0.9.1-beta.zip`** and copy all six files below to the root of a FAT32 or exFAT USB drive. Keep the files from the same release together. If using the source repository, copy the two scripts from `hook/`, the three binaries from `build/` and `VERSION` from the repository root.

- `libnbt_carplay_hud_real.so`
- `cphud-waze`
- `cphud-hg`
- `mm-ipod-wrapper.sh`
- `iap2_ident.cfgfrag`
- `VERSION`

The manual method has no automatic CarPlay check or rollback. Disconnect CarPlay first. If a command fails, stop and verify the filesystem is back in read-only mode before any further changes.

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

(
set -e
for f in libnbt_carplay_hud_real.so cphud-waze cphud-hg mm-ipod-wrapper.sh iap2_ident.cfgfrag VERSION; do
    test -s "$USB/$f" || exit 1
done
test "$(cat "$USB/VERSION")" = v0.9.1-beta || exit 1
trap 'mount -ur /fs/sda0 || echo "READ-ONLY NOT VERIFIED"' 0
trap 'exit 1' 1 2 15
mount -uw /fs/sda0
mkdir -p /fs/sda0/opt/aa-cp
cp "$USB/libnbt_carplay_hud_real.so" /fs/sda0/opt/aa-cp/libnbt_carplay_hud.so
cp "$USB/cphud-waze"                 /fs/sda0/opt/aa-cp/cphud-waze
cp "$USB/cphud-hg"                   /fs/sda0/opt/aa-cp/cphud-hg
cp "$USB/mm-ipod-wrapper.sh"         /fs/sda0/opt/aa-cp/mm-ipod-wrapper.sh
chmod 755 /fs/sda0/opt/aa-cp/libnbt_carplay_hud.so /fs/sda0/opt/aa-cp/cphud-waze /fs/sda0/opt/aa-cp/cphud-hg /fs/sda0/opt/aa-cp/mm-ipod-wrapper.sh

# Self-tests (must print "QNX" + "rc=0", "cphud-waze ok" + "rc=0", and "cphud-hg ok" + "rc=0"):
LD_PRELOAD=/opt/aa-cp/libnbt_carplay_hud.so NBT_CARPLAY_SELFTEST=1 /bin/uname
echo "rc=$?"
/opt/aa-cp/cphud-waze --selftest
echo "rc=$?"
/opt/aa-cp/cphud-hg --selftest
echo "rc=$?"

# Back up stock mm-ipod and install wrapper:
BIN=/fs/sda0/opt/conn/bin/carplay/mm-ipod
test -f "$BIN.real" || cp -p "$BIN" "$BIN.real"
cp /fs/sda0/opt/aa-cp/mm-ipod-wrapper.sh "$BIN.new"
chmod 755 "$BIN.new"
mv -f "$BIN.new" "$BIN"

# Back up iap2_Wifi.cfg and enable Route Guidance message IDs:
CFG=/var/opt/conn/carplay/iap2_Wifi.cfg
test -f "$CFG.orig" || cp -p "$CFG" "$CFG.orig"
if grep -q '^\[ident\]' "$CFG"; then
    echo "Keeping existing [ident] section"
else
    test "$?" = 1 || exit 1
    cat "$USB/iap2_ident.cfgfrag" >> "$CFG"
fi
cp "$USB/VERSION" /fs/sda0/opt/aa-cp/VERSION

mount -ur /fs/sda0
trap - 0
)
```

**Reboot the head unit** (hold the volume knob down for ~30 seconds), connect your iPhone, and start a route in **Apple Maps**, **Google Maps**, or **Waze**.

> **Waze note:** Waze must be visible on the CarPlay screen (**full-screen** or **CarPlay Dashboard split view**, Day or Night) for HUD/cluster turns to appear, since iOS Waze does not send route guidance in the background.

---

### Manual Uninstall / Restore Stock

Disconnect CarPlay. Restore the original executable and the saved configuration if present.

```sh
(
set -e
test -f /fs/sda0/opt/conn/bin/carplay/mm-ipod.real || exit 1
trap 'mount -ur /fs/sda0 || echo "READ-ONLY NOT VERIFIED"' 0
trap 'exit 1' 1 2 15
slay -s TERM -Q cphud-hg 2>/dev/null || true
sleep 1
slay -Q cphud-waze 2>/dev/null || true
slay -Q cphud-hg 2>/dev/null || true
rm -f /dev/shmem/cphud_hg.pid /dev/shmem/cphud_hg.ready /dev/shmem/cphud_waze.pid
mount -uw /fs/sda0
test -f /fs/sda0/opt/conn/bin/carplay/mm-ipod.real && mv -f /fs/sda0/opt/conn/bin/carplay/mm-ipod.real /fs/sda0/opt/conn/bin/carplay/mm-ipod
for f in libnbt_carplay_hud.so cphud-waze cphud-hg mm-ipod-wrapper.sh VERSION; do
    rm -f "/fs/sda0/opt/aa-cp/$f"
done
rm -f /var/opt/aa-cp/hg.off
CFG=/var/opt/conn/carplay/iap2_Wifi.cfg
if test -f "$CFG.orig"; then
    cp -p "$CFG.orig" "$CFG"
    rm "$CFG.orig"
fi
mount -ur /fs/sda0
trap - 0
)
```

Then reboot the head unit (hold the volume knob for ~30 seconds).
