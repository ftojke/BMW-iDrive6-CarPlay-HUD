// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"errors"
	"fmt"
	"net"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"
)

func validateEndpoint(host, port, password string) (string, error) {
	ip := strings.TrimSpace(host)
	n, err := strconv.Atoi(port)
	if err != nil || n < 1 || n > 65535 || net.ParseIP(ip).To4() == nil {
		return "", errors.New("Enter the IPv4 address and a port from 1 to 65535.")
	}
	if password == "" {
		return "", errors.New("Enter the head unit SSH password.")
	}
	return net.JoinHostPort(ip, strconv.Itoa(n)), nil
}

func writeLicense(folder string) (string, error) {
	name := filepath.Join(folder, "LICENSE.txt")
	if err := os.WriteFile(name, payload("LICENSE.txt"), 0600); err != nil {
		return "", err
	}
	return name, nil
}

// Record stage names before dispatch to the UI. Keep network addresses,
// configuration, paths, remote stderr and credentials out of the log.
func runAction(action, addr, password, folder string, report func(int, string), confirm func(string) bool) {
	var last int
	f, logErr := os.CreateTemp(folder, "Activity-"+action+"-*.log")
	if logErr == nil {
		defer f.Close()
	} else {
		report(-1, "Local activity log unavailable.")
	}
	logStage := func(s string) {
		if f != nil {
			fmt.Fprintln(f, time.Now().Format(time.RFC3339Nano), action, s)
		}
	}
	progress := func(n int, s string) {
		if n >= 0 {
			last = n
		}
		logStage(fmt.Sprintf("%d %s", n, activityStage(action, n, s)))
		report(n, s)
	}
	err := perform(action, addr, password, folder, progress, confirm)
	if err != nil {
		logStage(fmt.Sprintf("Stopped at %d", last))
		report(-4, err.Error())
		return
	}
	if last == 0 {
		logStage("Cancelled")
	} else {
		logStage("Complete")
	}
	report(-3, "")
}

func activityStage(action string, level int, message string) string {
	if level == 4 {
		return "Connecting"
	}
	if action == "backup" || action == "compare" {
		switch {
		case level == 5:
			return "Listing system files"
		case level == 10:
			return "Directory listing complete"
		case action == "backup" && level == 100:
			return "System backup saved"
		case action == "backup":
			return "Backing up files"
		case level == 100:
			return "Compare saved"
		default:
			return "Comparing files"
		}
	}
	switch level {
	case 26:
		return "Installed state checked"
	case 36:
		return "Backup saved"
	case 100:
		switch action {
		case "logs":
			return "Logs saved"
		case "waze-stop":
			return "Waze recorder stopped"
		case "rg-stop":
			return "Route recorder stopped"
		}
	}
	return message
}

func perform(action, addr, password, folder string, report func(int, string), ask func(string) bool) error {
	report(4, "Connecting to "+addr)
	client, err := connect(addr, password, folder, ask)
	if err != nil {
		return err
	}
	defer client.close()
	e := engine{hu: client, folder: folder, report: report, ask: ask}
	return e.start(action)
}
