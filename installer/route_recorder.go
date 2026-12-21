// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"bytes"
	"errors"
	"fmt"
	"strconv"
)

const routeLog = "/dev/shmem/cphud_rg.log"
const routeFiles = `
log=/dev/shmem/cphud_rg.log
flag=/dev/shmem/cphud_rg.on
test ! -L "$log" && test ! -L "$flag" || exit 1
`
const routeSize = `
if test -f "$log"; then wc -c < "$log"; else echo OFF; fi`

func (e *engine) routeRecorder(action string) error {
	start := action == "rg-start"
	prompt := "Stop navigation recording and download a private ZIP? Keep the head unit powered until the ZIP is verified. The recording will then be removed from RAM."
	if start {
		prompt = "Record Apple Maps / Google Maps route messages in RAM? They can include your destination, street names and location. Capture stops at 1 MiB. Download before the head unit powers off. Never post the raw ZIP publicly."
	}
	if !e.ask(prompt) {
		e.report(0, "Cancelled. No files changed.")
		return nil
	}
	if start {
		v, err := e.text("cat '" + app + "/VERSION'")
		if err != nil || v != version() {
			return errors.New("Install the matching HUD version before starting a navigation recording.")
		}
		state, err := e.text(recorderLock + routeFiles + `
if test -d /var/opt/aa-cp/waze_rec; then echo WAZE; exit 0; fi
umask 077
if test -f "$flag"; then echo ACTIVE
elif test -f "$log"; then echo PENDING
else
 (set -C; : > "$log" && : > "$flag") && echo STARTED
fi`)
		if err != nil {
			return err
		}
		switch state {
		case "BUSY":
			return errors.New("Another recorder operation is starting. Try again shortly.")
		case "WAZE":
			return errors.New("Waze recording is enabled. Stop and download it before starting navigation recording.")
		case "ACTIVE":
			e.report(100, "Already enabled. Stop & download ZIP before a new drive.")
		case "PENDING":
			return errors.New("A recording is waiting. Select Stop & download ZIP first.")
		case "STARTED":
			e.report(100, "Recorder enabled. Start a new route. Reconnect while parked and download before the head unit powers off.")
		default:
			return errors.New("Could not confirm recorder state.")
		}
		return nil
	}
	size, err := e.text(routeFiles + `
if test -f "$flag"; then rm -f "$flag" || exit 1; sleep 1; fi
` + routeSize)
	if err != nil {
		return err
	}
	if size == "OFF" {
		e.report(100, "Recorder off. No capture in RAM.")
		return nil
	}
	retry := errors.New("Transfer incomplete. Keep the head unit powered and retry Stop & download ZIP.")
	n, err := strconv.Atoi(size)
	if err != nil || n < 0 || n > 1<<20 {
		return retry
	}
	b, err := e.read(routeLog)
	if err != nil || len(b) != n {
		return retry
	}
	items := map[string][]byte{"route.log": b, "VERSION": payload("VERSION")}
	for _, name := range []string{"cphud.log", "cphud_hg.log"} {
		if data, x := e.read("/dev/shmem/" + name); x == nil && len(data) > 0 {
			items[name] = data
		}
	}
	e.report(75, "Verifying navigation ZIP.")
	path, err := e.archive("Navigation-Debug", items)
	if err == nil {
		err = verifyCaptureZip(path, items)
	}
	if err != nil {
		return fmt.Errorf("%w %v", retry, err)
	}
	_, err = e.text(routeFiles + fmt.Sprintf(`
test ! -f "$flag" && test "$(wc -c < "$log")" -eq %d && rm -f "$log"`, n))
	if err != nil {
		return fmt.Errorf("ZIP verified at %s. RAM cleanup unconfirmed. Retry Stop & download ZIP.", path)
	}
	if !bytes.Contains(b, []byte("RG 52")) {
		e.report(100, "No navigation packets captured. Start recording before starting a new route. Logs saved to "+path)
	} else {
		e.report(100, fmt.Sprintf("Saved %d bytes of route data. Keep the ZIP private.\n%s", n, path))
	}
	return nil
}
