// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"bytes"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestEndpointValidation(t *testing.T) {
	for _, tc := range []struct{ host, port, password, addr, err string }{
		{" 127.0.0.1 ", "00022", "secret", "127.0.0.1:22", ""},
		{"127.0.0.1", "0", "secret", "", "Enter the IPv4 address and a port from 1 to 65535."},
		{"127.0.0.1", "65536", "secret", "", "Enter the IPv4 address and a port from 1 to 65535."},
		{"127.0.0.1", " 22", "secret", "", "Enter the IPv4 address and a port from 1 to 65535."},
		{"::1", "22", "secret", "", "Enter the IPv4 address and a port from 1 to 65535."},
		{"localhost", "22", "secret", "", "Enter the IPv4 address and a port from 1 to 65535."},
		{"127.0.0.1", "22", "", "", "Enter the head unit SSH password."},
		{"bad", "22", "", "", "Enter the IPv4 address and a port from 1 to 65535."},
	} {
		t.Run(tc.host+"/"+tc.port+"/"+tc.password, func(t *testing.T) {
			got, err := validateEndpoint(tc.host, tc.port, tc.password)
			if got != tc.addr {
				t.Errorf("address = %q, want %q", got, tc.addr)
			}
			if tc.err == "" && err != nil {
				t.Fatalf("unexpected error: %v", err)
			}
			if tc.err != "" && (err == nil || err.Error() != tc.err) {
				t.Errorf("error = %v, want %q", err, tc.err)
			}
		})
	}
}

func TestLicenseWrite(t *testing.T) {
	folder := t.TempDir()
	path, err := writeLicense(folder)
	if err != nil {
		t.Fatal(err)
	}
	if path != filepath.Join(folder, "LICENSE.txt") {
		t.Fatalf("path = %q", path)
	}
	data, err := os.ReadFile(path)
	if err != nil || !bytes.Equal(data, payload("LICENSE.txt")) {
		t.Fatalf("license contents: %v", err)
	}
	if _, err := writeLicense(filepath.Join(folder, "missing")); err == nil {
		t.Fatal("expected write error")
	}
}

func TestWorkerRunAction(t *testing.T) {
	for _, accept := range []bool{true, false} {
		t.Run(fmt.Sprint(accept), func(t *testing.T) {
			folder := t.TempDir()
			addr, key := localSSH(t)
			var reports []string
			var levels []int
			runAction("logs", addr, "fixture", folder, func(n int, s string) { levels = append(levels, n); reports = append(reports, s) }, func(s string) bool {
				if !strings.Contains(s, key) {
					t.Errorf("missing fingerprint")
				}
				return accept
			})
			if len(levels) < 2 || levels[0] != 4 {
				t.Fatalf("reports: %v", levels)
			}
			want := -4
			if accept {
				want = -3
			}
			if levels[len(levels)-1] != want {
				t.Fatalf("terminal report: %v %v", levels, reports)
			}
			if !accept && !strings.Contains(reports[len(reports)-1], "SSH host key not accepted") {
				t.Fatalf("error: %v", reports)
			}
			files, err := filepath.Glob(filepath.Join(folder, "Activity-logs-*.log"))
			if err != nil || len(files) != 1 {
				t.Fatalf("activity logs: %v %v", files, err)
			}
			data, err := os.ReadFile(files[0])
			if err != nil {
				t.Fatal(err)
			}
			log := string(data)
			for _, secret := range []string{addr, "fixture", folder, key} {
				if strings.Contains(log, secret) {
					t.Errorf("activity log contains %q: %s", secret, log)
				}
			}
			if !strings.Contains(log, "4 Connecting") {
				t.Fatalf("missing connecting stage: %s", log)
			}
			end := "Stopped at 4"
			if accept {
				end = "logs Complete"
				if !strings.Contains(log, "100 Logs saved") {
					t.Fatalf("missing redacted stage: %s", log)
				}
			}
			if !strings.Contains(log, end) {
				t.Errorf("missing %q: %s", end, log)
			}
		})
	}
}

func TestWorkerLogUnavailable(t *testing.T) {
	addr, _ := localSSH(t)
	var levels []int
	var messages []string
	runAction("logs", addr, "fixture", filepath.Join(t.TempDir(), "missing"), func(n int, s string) { levels = append(levels, n); messages = append(messages, s) }, func(string) bool { return false })
	if len(levels) < 3 || levels[0] != -1 || messages[0] != "Local activity log unavailable." || levels[len(levels)-1] != -4 {
		t.Fatalf("reports: %v %v", levels, messages)
	}
}

func TestActivityStage(t *testing.T) {
	for _, tc := range []struct {
		action        string
		level         int
		message, want string
	}{
		{"check", 4, "Connecting to endpoint", "Connecting"},
		{"check", 26, "Installed: stock", "Installed state checked"},
		{"install", 36, "Backup: backup.zip", "Backup saved"},
		{"logs", 100, "Logs saved to logs.zip", "Logs saved"},
		{"backup", 4, "Connecting to endpoint", "Connecting"},
		{"backup", 5, "Listing system files", "Listing system files"},
		{"backup", 10, "Listed /fs/sda0", "Directory listing complete"},
		{"backup", 26, "Reading /fs/sda0/config", "Backing up files"},
		{"backup", 75, "Reading /fs/sda0/config", "Backing up files"},
		{"backup", 100, "1 file, 100 bytes, 0 unreadable.\nSystem-Backup.zip", "System backup saved"},
		{"compare", 4, "Connecting to endpoint", "Connecting"},
		{"compare", 5, "Listing system files", "Listing system files"},
		{"compare", 10, "Listed /fs/sda0", "Directory listing complete"},
		{"compare", 36, "Comparing /fs/sda0/config", "Comparing files"},
		{"compare", 75, "Comparing /fs/sda0/config", "Comparing files"},
		{"compare", 100, "1 unchanged, 0 changed, 0 added, 0 removed.\nCompare.txt", "Compare saved"},
		{"waze-stop", 100, "Recorder off. Images saved to Waze-Debug.zip", "Waze recorder stopped"},
		{"rg-stop", 100, "Saved route data.\nNavigation-Debug.zip", "Route recorder stopped"},
		{"rg-stop", 100, "Recorder off. No capture in RAM.", "Route recorder stopped"},
		{"rg-stop", 75, "Verifying navigation ZIP.", "Verifying navigation ZIP."},
		{"waze-start", 100, "Recorder enabled.", "Recorder enabled."},
		{"rg-start", 100, "Recorder enabled.", "Recorder enabled."},
		{"ram", 100, "RAM self-tests passed.", "RAM self-tests passed."},
		{"uninstall", 100, "Already stock.", "Already stock."},
	} {
		if got := activityStage(tc.action, tc.level, tc.message); got != tc.want {
			t.Errorf("%s level %d (%q) stage = %q, want %q", tc.action, tc.level, tc.message, got, tc.want)
		}
	}
}

func TestWorkerPerformError(t *testing.T) {
	var levels []int
	err := perform("logs", "invalid", "secret", t.TempDir(), func(n int, s string) { levels = append(levels, n) }, func(string) bool { t.Fatal("unexpected confirmation"); return false })
	if err == nil || err.Error() != "Enter an IPv4 address and SSH port." || len(levels) != 1 || levels[0] != 4 {
		t.Fatalf("error %v reports %v", err, levels)
	}
}
