// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"archive/zip"
	"bytes"
	"errors"
	"fmt"
	"io"
	"regexp"
	"strconv"
	"strings"
)

const recRoot = "/var/opt/aa-cp"

// Serialize the final checks and activation across installer instances.
// The lock lives in RAM and is released when the remote shell exits.
const recorderLock = `
lock=/dev/shmem/cphud_rec_start.lock
(set -C; : > "$lock") || { echo BUSY; exit 0; }
trap 'rm -f "$lock"' 0
`

const startRecorder = recorderLock + `
if test -f /dev/shmem/cphud_rg.on; then echo NAVIGATION; exit 0; fi
for d in /var/opt/aa-cp/waze_rec.pending-*; do
    if test -d "$d"; then echo PENDING; exit 0; fi
done
test -x /opt/aa-cp/cphud-waze || { echo MISSING; exit 0; }
test ! -L /var/opt/aa-cp/waze_rec || exit 1
if test -d /var/opt/aa-cp/waze_rec; then echo ACTIVE
else mkdir -p /var/opt/aa-cp/waze_rec && echo STARTED
fi`

// Rename within /var so the daemon stops writing before we enumerate files.
// Keep the same directory across retries, even after a PC or HU reboot.
const stopRecorder = `
cd /var/opt/aa-cp || exit 1
for d in waze_rec.pending-*; do
    if test -d "$d"; then
        test ! -L "$d" && test ! -d waze_rec || exit 1
        echo "$d"
        exit 0
    fi
done
test ! -L waze_rec || exit 1
if test ! -d waze_rec; then echo OFF; exit 0; fi
mv waze_rec "$dest" && echo "$dest"`

const listRecorder = `
test ! -L "$dir" && cd "$dir" || exit 1
for f in *.ppm index.csv; do
    test ! -L "$f" || exit 1
    test -f "$f" || continue
    n=$(wc -c < "$f") || exit 1
    echo "$n $f"
done
echo END`

// The head unit has no rmdir, so check for leftovers before rm -r.
const removeEmptyDir = `
test -d "$dir" && test ! -L "$dir" || exit 1
for f in "$dir"/* "$dir"/.*; do
    case "$f" in */.|*/..) continue;; esac
    if test -e "$f" || test -L "$f"; then exit 1; fi
done
rm -r "$dir"`

var pendingName = regexp.MustCompile("^waze_rec[.]pending-[0-9a-f]{24}$")
var captureName = regexp.MustCompile("^(index[.]csv|[0-9]{3}_[A-Za-z0-9_-]+[.]ppm)$")

func (e *engine) wazeRecorder(action string) error {
	prompt := "Enable Waze recording on the head unit? Up to 60 banner images may contain street names and locations. Recording stays enabled across restarts until you use Stop & download ZIP."
	if action == "waze-stop" {
		prompt = "Stop recording and save Waze images, OCR results and available navigation logs on this PC? Captures will be removed from the head unit after ZIP verification."
	}
	if !e.ask(prompt) {
		e.report(0, "Cancelled. No files changed.")
		return nil
	}
	if action == "waze-start" {
		state, err := e.text(startRecorder)
		if err != nil {
			return fmt.Errorf("Could not confirm Waze recorder status: %w", err)
		}
		switch state {
		case "BUSY":
			return errors.New("Another recorder operation is starting. Try again shortly.")
		case "NAVIGATION":
			return errors.New("Apple Maps / Google Maps recording is active. Stop and download it before starting Waze.")
		case "MISSING":
			return errors.New("Install Waze HUD support before recording.")
		case "PENDING":
			return errors.New("Previous download unfinished. Use Stop & download ZIP first.")
		case "ACTIVE":
			e.report(100, "Recorder already enabled. Existing captures count toward the 60-image limit. Use Stop & download ZIP before a new session.")
		case "STARTED":
			e.report(100, "Recorder enabled. You can disconnect ENET. Use Waze full screen, then reconnect when parked and select Stop & download ZIP.")
		default:
			return errors.New("Unexpected Waze recorder status.")
		}
		return nil
	}
	name, err := e.text("dest=waze_rec.pending-" + e.token + "\n" + stopRecorder)
	if err != nil || (name != "OFF" && !pendingName.MatchString(name)) {
		return errors.New("Could not confirm recorder shutdown. Check the connection and retry Stop & download ZIP.")
	}
	if name == "OFF" {
		e.report(100, "Recorder is off. No pending captures.")
		return nil
	}
	e.report(20, "Recorder stopped. Checking captures.")
	return e.downloadWaze(recRoot + "/" + name)
}

func (e *engine) downloadWaze(dir string) error {
	retry := errors.New("Capture transfer incomplete. Files retained on the head unit. Retry Stop & download ZIP.")
	list := "dir=" + dir + "\n" + listRecorder
	manifest, err := e.text(list)
	if err != nil {
		return retry
	}
	lines := strings.Split(manifest, "\n")
	if lines[len(lines)-1] != "END" || len(lines) > 62 {
		return retry
	}
	items := map[string][]byte{}
	var paths []string
	images := 0
	for i, line := range lines[:len(lines)-1] {
		fields := strings.Fields(line)
		if len(fields) != 2 || !captureName.MatchString(fields[1]) {
			return retry
		}
		n, err := strconv.Atoi(fields[0])
		if err != nil || n < 0 || n > 1<<20 {
			return retry
		}
		path := dir + "/" + fields[1]
		b, err := e.read(path)
		if err != nil || len(b) != n {
			return retry
		}
		items["waze_rec/"+fields[1]] = b
		paths = append(paths, path)
		if fields[1] != "index.csv" {
			images++
		}
		e.report(22+58*(i+1)/(len(lines)-1), fmt.Sprintf("Downloaded %d of %d capture files", i+1, len(lines)-1))
	}
	if len(paths) == 0 {
		if _, err = e.text("dir=" + dir + "\n" + removeEmptyDir); err != nil {
			return retry
		}
		e.report(100, "Recorder stopped. No captures found. No ZIP created.")
		return nil
	}
	for _, log := range []string{"cphud_waze.log", "cphud.log"} {
		if b, x := e.read("/dev/shmem/" + log); x == nil && len(b) > 0 {
			items[log] = b
		}
	}
	e.report(85, "Saving and verifying Waze ZIP.")
	path, err := e.archive("Waze-Debug", items)
	if err == nil {
		err = verifyCaptureZip(path, items)
	}
	if err != nil {
		return fmt.Errorf("%w\n%v", retry, err)
	}
	current, err := e.text(list)
	if err != nil || current != manifest {
		return retry
	}
	// Never recursively delete the directory or touch unrecognized files.
	if _, err = e.text("rm -f " + strings.Join(paths, " ") + " || exit 1\ndir=" + dir + "\n" + removeEmptyDir); err != nil {
		return fmt.Errorf("ZIP verified at %s. Head unit cleanup unconfirmed. Retry Stop & download ZIP.", path)
	}
	e.report(100, fmt.Sprintf("Recorder off. %d images saved. Review private details before sharing. Select Open folder.\n%s", images, path))
	return nil
}

func verifyCaptureZip(path string, items map[string][]byte) error {
	z, err := zip.OpenReader(path)
	if err != nil {
		return err
	}
	defer z.Close()
	seen := map[string]bool{}
	for _, f := range z.File {
		want, ok := items[f.Name]
		if !ok || seen[f.Name] {
			return errors.New("Unexpected ZIP entry")
		}
		r, err := f.Open()
		if err != nil {
			return err
		}
		got, err := io.ReadAll(io.LimitReader(r, int64(len(want))+1))
		r.Close()
		if err != nil || !bytes.Equal(got, want) {
			return errors.New("ZIP verification failed")
		}
		seen[f.Name] = true
	}
	if len(seen) != len(items) {
		return errors.New("Incomplete ZIP")
	}
	return nil
}
