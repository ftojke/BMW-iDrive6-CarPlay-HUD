// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import "testing"

func TestButtonCaptions(t *testing.T) {
	want := map[int]string{11: "Check version", 12: "Download logs", 13: "Install / Update", 14: "Uninstall", 15: "Open folder", 16: "Licenses", 17: "Test in RAM"}
	if len(uiButtons) != 7 {
		t.Fatalf("%d buttons", len(uiButtons))
	}
	for id, c := range want {
		if uiButtons[id] != c {
			t.Errorf("button %d = %q, want %q", id, uiButtons[id], c)
		}
	}
	for id, a := range map[int]string{11: "check", 12: "logs", 13: "install", 14: "uninstall", 17: "ram"} {
		if uiActions[id] != a {
			t.Errorf("action %d = %q", id, uiActions[id])
		}
	}
	if uiActions[15] != "" || uiActions[16] != "" {
		t.Error("folder and license buttons are not actions")
	}
}

func TestButtonEnabledWhileBusy(t *testing.T) {
	for id := range uiButtons {
		if !buttonEnabled(id, false) {
			t.Errorf("button %d disabled when idle", id)
		}
		wantBusy := id == 15 || id == 16
		if buttonEnabled(id, true) != wantBusy {
			t.Errorf("button %d enabled while busy = %v, want %v", id, !wantBusy, wantBusy)
		}
	}
}

func TestPasswordClearRule(t *testing.T) {
	cases := []struct {
		oh, op, nh, np string
		clear          bool
	}{
		{"169.254.199.119", "22", "169.254.199.119", "22", false},
		{"169.254.199.119", "22", "169.254.199.12", "22", true},
		{"169.254.199.119", "22", "169.254.199.119", "2", true},
		{"", "", "", "", false},
	}
	for _, c := range cases {
		if got := passwordShouldClear(c.oh, c.op, c.nh, c.np); got != c.clear {
			t.Errorf("%+v got %v", c, got)
		}
	}
}

func TestQuitBlockedWhileBusy(t *testing.T) {
	if canQuit(true) || !canQuit(false) {
		t.Fatal("quit must be blocked only while busy")
	}
}

func TestEventMapping(t *testing.T) {
	m := newUIModel()
	if m.status != "Ready" || m.busy || m.progress != 0 {
		t.Fatalf("initial %+v", m)
	}
	m.begin("Check version")
	if !m.busy || m.status != "Check version" || m.log != "" {
		t.Fatalf("begin %+v", m)
	}
	u := m.apply(4, "Connecting to x")
	if m.progress != 4 || m.log != "Connecting to x\n" || u.alert != "" || !m.busy {
		t.Fatalf("progress %+v %+v", m, u)
	}
	u = m.apply(-1, "Local activity log unavailable.")
	if m.progress != 4 || m.log != "Connecting to x\nLocal activity log unavailable.\n" {
		t.Fatalf("level -1 %+v", m)
	}
	u = m.apply(-3, "")
	if m.busy || m.status != "Complete" || m.tone != toneGood || u.alert != "" {
		t.Fatalf("complete %+v", m)
	}
}

func TestEventCancelledAndStopped(t *testing.T) {
	m := newUIModel()
	m.begin("Install / Update")
	m.apply(-3, "")
	if m.busy || m.status != "Cancelled" || m.tone != toneMuted {
		t.Fatalf("cancelled %+v", m)
	}
	m.begin("Install / Update")
	m.apply(40, "Backup saved")
	u := m.apply(-4, "boom\r\nline2")
	if m.busy || m.status != "Stopped" || m.tone != toneBad || u.alert != "boom\r\nline2" {
		t.Fatalf("stopped %+v %+v", m, u)
	}
	if want := "Backup saved\nboom\nline2\n"; m.log != want {
		t.Fatalf("log %q, want %q", m.log, want)
	}
	m.begin("Check version")
	if m.progress != 0 || m.log != "" || m.tone != toneBlue {
		t.Fatalf("begin resets %+v", m)
	}
}
