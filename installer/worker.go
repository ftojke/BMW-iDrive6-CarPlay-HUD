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
		stage := s
		switch n {
		case 4:
			stage = "Connecting"
		case 26:
			stage = "Installed state checked"
		case 36:
			stage = "Backup saved"
		case 100:
			if action == "logs" {
				stage = "Logs saved"
			} else if action == "waze-stop" {
				stage = "Waze recorder stopped"
			}
		}
		logStage(fmt.Sprintf("%d %s", n, stage))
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

func perform(action, addr, password, folder string, report func(int, string), ask func(string) bool) error {
	report(4, "Connecting to "+addr)
	client, err := connect(addr, password, ask)
	if err != nil {
		return err
	}
	defer client.close()
	e := engine{hu: client, folder: folder, report: report, ask: ask}
	return e.start(action)
}
