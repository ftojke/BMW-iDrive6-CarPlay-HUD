# CarPlay HUD for BMW NBT Evo | Windows x64 and macOS

This is the standalone Windows x64 installer for v0.9.2-beta. The single EXE includes the Go SSH client, the HUD software (Ethernet KOMBI and experimental MOST modules) and a small QNX filesystem status reader. No PuTTY, external scripts, .NET runtime or Windows administrator access are needed to use the installer. SSH must already work on the head unit.

## First vehicle test

The installer writes a local Activity-*.log in the installer folder for each action. The worker records progress independently of the window. The log omits credentials, connection details, configuration data and remote error text. For system backup and compare, the log records stage names and the window shows the final summary with the saved file name. If the window stalls, keep the unit powered and check the latest log before taking any further action. A missing or incomplete log cannot confirm success.

1. Park the car, keep the head unit on stable power and connect ENET. Do not perform an installation while driving.
2. Enter the head unit IPv4 address, SSH port and password. The default endpoint is 169.254.199.119 on port 22. Verify the server fingerprint with a trusted source before accepting it. The installer remembers accepted keys after a successful login and warns you if a key changes. The password stays masked for reuse while the window is open. Changing the IP address or port clears it. You can also clear the field or close the installer. The installer does not save the SSH password to disk. Each action uses one SSH connection.
3. Select **Check version**. This reads the driver, installation and configuration without writing to the unit. Stop on an identity, driver, original file or configuration mismatch.
4. Select **Test in RAM**. Confirm the temporary transfer. The app checks the read-only flag, sends and reads back the staged files, runs the loader and both payload self-tests, checks the flag again and removes its temporary files from /dev/shmem. This test does not remount the volume, replace the wrapper or stop navigation processes. It cannot validate persistent writes on the vehicle.
5. For the first test, stop here. Save any error text from Activity. Do not share passwords, configuration files or backup ZIPs.

**Download logs** reads available navigation logs and the mount entry. Inspect the local ZIP for private information before sharing it. An absent flag in the text output of mount does not establish the volume mode.

## Waze recorder

Only one recorder can be enabled at a time. Stop and download the current session before switching. On macOS, **Additional diagnostics** expands both recorder rows in the main window. Closing the diagnostics controls leaves recording enabled.

1. With Waze HUD support already installed, park near the route you want to test. Connect ENET, enter your SSH password, open **Additional diagnostics** and select **Start recording** in the Waze row. You can disconnect ENET after confirmation.
2. Use Waze full screen in CarPlay. The recorder saves up to 60 banner images in `/var/opt/aa-cp/waze_rec`. It stays enabled across restarts. Starting again keeps previous images and does not reset the limit.
3. Once parked, reconnect ENET, reopen **Additional diagnostics** and select **Stop & download ZIP**. This stops recording without a remount or reboot. If the transfer fails, reconnect and use the same button to retry. Captures are removed from the unit only after the installer verifies the local ZIP. An empty session creates no ZIP.
4. Select **Open folder** and review `Waze-Debug-*.zip` before sharing. It can contain route details in banner images, OCR results and navigation logs. Share only the diagnostic ZIP you reviewed.

## Installation and removal

**Install / Update** and **Uninstall** require explicit confirmation. Disconnect CarPlay before either operation and keep it disconnected until the final result. The installer checks the Wi-Fi transport before prompting, again under the installation lock and immediately before enabling writes. A running CarPlay process or an inconclusive check stops the operation. A recognized Bluetooth-only instance is allowed. These checks cannot prevent the phone from reconnecting after the last check. Keep the unit powered and the cable connected until the final result. After a verified change, restart the head unit before reconnecting CarPlay. Uninstall restores the original executable, restores the original configuration if available and removes the known HUD payload. Unrelated files and empty directories may remain.

**Open folder** opens the user's installer folder. On Windows it is under LocalAppData/CarPlay HUD/Installer. On macOS it is under ~/Library/Application Support/CarPlay HUD/Installer. Automatic install backups contain the original executable and configuration. Backups are unencrypted and stay on this computer.

## System backup and compare

Run **Back up system** before the first install. It copies regular files under `/fs/sda0` and `/var/opt/conn`, including hidden files, to `System-Backup-*.zip` in the installer folder. Use **Open folder** to find it. The ZIP includes a SHA-256 manifest with file sizes, entry types and unreadable files. The scan skips symlink targets. Consult `manifest.tsv` before using a copy marked unreadable.

**Compare with backup** checks the current file hashes, sizes and entry types against the newest system backup by name. It saves the changed, added and removed paths in `Compare-*.txt` in the same folder. Both actions are read-only on the head unit and use only shell builtins and `cat` to list and read its files.

## Write protection

The read-only check uses the ST_RDONLY flag from QNX statvfs. A write transaction requires an initial read-only state and successful staging. The transaction runs as one shell request on the head unit. It sets an exit trap before the write remount, stages replacements alongside their destinations and keeps copies of replaced files until commit. The handler tries to undo an incomplete operation. A failed rollback or cleanup still leads to the remount step. It tries to return to read-only up to three times and checks the flag after each attempt. The Windows client independently reads the flag again and can request one additional remount if the lock is absent.

A failed change and a failed remount are separate conditions. Check the final status. If read-only cannot be verified, maintain stable power and have the unit inspected before further changes. Do not assume files were restored if rollback failed. Failure after commit can leave the new files active.

This is not a power-loss-proof transaction. A kernel or storage failure, force-kill, interruption of recovery, loss of power or persistent remount failure can prevent restoration. A stale lock can block future operations. Do not remove an installer lock without confirming the operation is no longer active.

## Rebuild and validation

From the repository root use the local QNX 6.5 ARM Docker toolchain in WSL for the status reader and an isolated QEMU guest for the RAM disk test. The guest test requires the project's toolchain harness under /root/qnx65-armv7-toolchain. The RAM disk and guest startup commands are for the emulator only.

```text
wsl -d Ubuntu-24.04 -u root -- bash installer/guard/build.sh
wsl -d Ubuntu-24.04 -u root -- python3 installer/guard/test-qemu.py
wsl -d Ubuntu-24.04 -- python3 installer/faults.py
```

On Windows use Go 1.27.5 and MinGW windres. Run installer/build.ps1 from PowerShell. The script embeds the repository payload, verifies Go modules, runs tests and produces the Windows GUI executable under build/windows-installer. For the optional local simulated lifecycle tests, the original driver capture must be present under p0. The capture is not embedded.

To test the built EXE, run `python installer/smoke.py <exe-path> preview.png` with Pillow installed on the test computer. The test runs a copy in a temporary folder, captures the installer window off-screen, checks the main-window button captions for visible text and closes the app without connecting to the vehicle. Python and Pillow are only needed for this test.

The UI, payload checks, loopback SSH, fault injection and emulated ARM tests do not certify a particular vehicle, its SSH firmware, or antivirus behavior. The EXE is unsigned.

### macOS

Run `installer/build-darwin.sh` on a Mac. It needs Xcode Command Line Tools and the Go version in `installer/go.mod`. The script prepares the payload, runs `go mod verify`, `go vet` and the tests, builds the app and creates the DMG.

- `--payload-only` prepares the payload and stops.
- `--tests-only` prepares the payload, runs the checks and stops.

The output is `build/macos-installer/BMW-CarPlay-HUD-Installer-<version>.dmg`. The app is universal (arm64 and x86_64) and ad-hoc signed. It is not notarized. To verify the build:

```text
lipo -archs "build/macos-installer/BMW CarPlay HUD Installer.app/Contents/MacOS/CarPlay HUD Installer"
codesign --verify --strict --verbose=2 "build/macos-installer/BMW CarPlay HUD Installer.app"
```

The first command must list `arm64` and `x86_64`. The macOS app writes Activity logs and backups to `~/Library/Application Support/CarPlay HUD/Installer`. The app creates the folders with user-only permissions. It refuses a symbolic link or a folder that another user owns.

## Apple Maps and Google Maps recorder

Install the matching HUD build. While parked, connect ENET, open **Additional diagnostics** and select **Start recording** in the Apple Maps / Google Maps row. Wait two seconds, then start a new route so the initial maneuvers are included. ENET can be disconnected. Reconnect while parked, reopen **Additional diagnostics** and choose **Stop & download ZIP** in the same row before the head unit turns off. The head unit stores up to 1 MiB in RAM. If the transfer fails, retry before power-off.

Keep Navigation-Debug ZIPs private. Raw navigation packets may include destinations, street names and other location information, even when the text appears as hex. No automatic upload occurs.

Run `python tools/rgi_decode.py --route <zip-path>` from the repository root. Each T line gives the monotonic time in milliseconds and PID when the worker flushed a batch. RG lines contain the message ID and raw parameters. OUT shows changes to the intended display after stabilization, including lane counts before and after filtering. DROP indicates skipped events. Compare against cphud.log and cphud_hg.log for timeouts and lane graph changes. The trace cannot verify what the physical HUD displayed.
