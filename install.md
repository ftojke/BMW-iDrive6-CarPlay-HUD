# Installation Guide | v0.9.2-beta

## Install or update

The Windows installer includes its SSH client and automatically detects whether your vehicle uses a G-series **Ethernet KOMBI** or an F-series **MOST `HUDTerminal`**. After updating, use **Check version** to confirm `v0.9.2-beta`.

The HUD automatically restarts each diagnostic log before the next entry would exceed its limit. The three default logs in RAM share a total budget of 640 KiB. After installation, routine log maintenance requires no manual reboot.

> **Use at your own risk.** Always run **Test in RAM** while parked with the cluster awake before installing.

## Download logs and route recordings

You can collect logs from an existing installation without updating it. After the test drive, park the vehicle. Keep the head unit on. Collect the logs before a restart.

1. Connect ENET and run `BMW-CarPlay-HUD-Installer-v0.9.2-beta.exe`.
2. Enter the head unit address, port and SSH password.
3. Select **Download logs** (or **Additional diagnostics** for Waze banner and Apple Maps / Google Maps route recordings) and verify the SSH fingerprint.
4. Select **Open folder** to find `CarPlay-HUD-Logs-*.zip`, `Waze-Debug-*.zip`, or `Navigation-Debug-*.zip`. Check the file count on the screen.
5. Review the files for private information, including street names and destinations, before you share them. The installer does not send the ZIP to anyone.

The ZIP includes available non-empty logs (`cphud.log`, `cphud_hg.log`, `cphud_waze.log`) and a report in `mount.txt`. The report includes only the mount entry for `/fs/sda0`. If QNX omits the flags, the mount line cannot confirm read-only mode. A mount report alone does not show navigation events.

## Prerequisites

1. **OBD2-to-ENET cable** connected to your laptop.
2. **SSH access** already enabled on your NBT Evo head unit (`hu-omap`).
   - If your head unit does not already have SSH open, tools like [Bavarian SSH Client](https://ssh.bavarian-aa.uk/) and [TurboCode Proxy](https://turbocode.shop/bmw-remote-enet-tool/) are commonly used to open temporary SSH access. **We have not tested those third-party tools and do not guarantee or support them - use them at your own risk.** Close other SSH tools before running the installer so the head unit does not reject parallel sessions.
3. **Disconnect/disable CarPlay** on your iPhone before installing, updating, or uninstalling.

## Choose an Installation Method

| Method | Best For | Extra Requirements |
|---|---|---|
| **[Windows installer](#windows-installer)** | Most Windows users (no USB, automatic Ethernet/MOST detection) | Windows 10/11 x64 |
| **[macOS installer](#macos-installer)** | Most Mac users (no USB, automatic Ethernet/MOST detection) | macOS 13 (Ventura) or later, USB Ethernet adapter |
| **[Manual installation](#manual-installation)** | Linux / advanced users | FAT32/exFAT USB drive + SSH client |

---

## Windows installer

1. Extract `BMW-CarPlay-HUD-Installer-v0.9.2-beta.zip` and run the EXE (or download `BMW-CarPlay-HUD-Installer-v0.9.2-beta.exe` directly and run it). Park the car, keep power stable and keep the instrument cluster awake.
2. Connect ENET, enter the address, port and SSH password (default password for BMW iDrive NBT Evo is `ts&SK412`), and select **Check version**. Verify the SSH fingerprint before continuing. The masked password stays in the window until cleared, the endpoint changes or the app closes.
3. Select **Test in RAM** to verify cluster detection (`Ethernet KOMBI` or `MOST HUDTerminal`), temporary transfers, loader tests and read-only status without installation.
4. Disconnect CarPlay before selecting **Install / Update** or **Uninstall**. Keep it disconnected throughout the operation. The EXE refuses to enable writes if the CarPlay Wi-Fi process is active or the check fails. Review the confirmation and wait for the final read-only and file checks before restarting the head unit.
5. Use **Open folder** for activity logs and backups. Keep backups private. See [the installer guide](installer/README.md) for details.

## macOS installer

The macOS app is a universal build for Apple silicon and Intel Macs. It requires macOS 13 (Ventura) or later. It includes its SSH client.

1. Download `BMW-CarPlay-HUD-Installer-v0.9.2-beta.dmg` and open it. Drag **BMW CarPlay HUD Installer** to **Applications**.
2. The app is ad-hoc signed and not notarized. macOS blocks the first launch. Open the app once, then go to **System Settings > Privacy & Security** and select **Open Anyway**. On macOS 15 and later, right-click **Open** no longer works. You can also run this command in Terminal:

   ```sh
   xattr -dr com.apple.quarantine "/Applications/BMW CarPlay HUD Installer.app"
   ```

3. Connect the Mac to the ENET cable with a USB-C (or USB-A) to Ethernet adapter. Plug in the adapter before you connect in the app. macOS assigns a 169.254.x.x link-local address automatically. The default head unit endpoint is `169.254.199.119` on port 22.
4. On the first connection, macOS may ask for Local Network access. Select **Allow**.
5. Keep the Mac on power with the lid open. In Terminal, run `caffeinate -i` during install, update and uninstall. Sleep can drop the SSH session. Stop it with Ctrl+C when the operation ends.
6. Do not quit the app during an operation.
7. Enter the address, port and SSH password. Select **Check version** and verify the SSH fingerprint. Then select **Download logs** to collect existing logs, and **Test in RAM** to verify temporary transfers without installation.
8. Disconnect CarPlay before you select **Install / Update** or **Uninstall**. Do this only after the earlier steps are clean. Wait for the final read-only and file checks before you restart the head unit.
9. Use **Open folder** for activity logs and backups. Keep backups private. See [the installer guide](installer/README.md) for details.

## Manual installation

### Step 1: Prepare the USB Drive

Extract **`BMW-CarPlay-HUD-USB-v0.9.2-beta.zip`** and copy the files below to the root of a FAT32 or exFAT USB drive. Keep the files from the same release together. If using the source repository, copy the two scripts from `hook/`, the four binaries from `build/` and `VERSION` from the repository root.

- `libnbt_carplay_hud_real.so`
- `cphud-waze`
- `cphud-hg` *(G-series Ethernet KOMBI)*
- `cphud-most` *(F-series MOST cluster/HUD)*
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

Find your USB drive name in `/mnt/` and run the install commands (set `SIDECAR=cphud-hg` for G-series Ethernet clusters, or `SIDECAR=cphud-most` for F-series MOST cars):

```sh
ls -l /mnt/
# Replace umassXXXXX below with your actual USB folder name from ls -l /mnt/
USB=/mnt/umassXXXXX
SIDECAR=cphud-hg   # use cphud-most on F-series MOST cars

(
set -e
for f in libnbt_carplay_hud_real.so cphud-waze "$SIDECAR" mm-ipod-wrapper.sh iap2_ident.cfgfrag VERSION; do
    test -s "$USB/$f" || exit 1
done
test "$(cat "$USB/VERSION")" = v0.9.2-beta || exit 1
trap 'mount -ur /fs/sda0 || echo "READ-ONLY NOT VERIFIED"' 0
trap 'exit 1' 1 2 15
mount -uw /fs/sda0
mkdir -p /fs/sda0/opt/aa-cp
cp "$USB/libnbt_carplay_hud_real.so" /fs/sda0/opt/aa-cp/libnbt_carplay_hud.so
cp "$USB/cphud-waze"                 /fs/sda0/opt/aa-cp/cphud-waze
cp "$USB/$SIDECAR"                   /fs/sda0/opt/aa-cp/cphud-hg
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
