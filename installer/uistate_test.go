// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import "testing"

func TestButtonCaptions(t *testing.T) {
	want := map[int]string{
		11: "Check version", 12: "Download logs", 13: "Install / Update", 14: "Uninstall",
		15: "Open folder", 16: "Licenses", 17: "Test in RAM", 18: "Start recording",
		19: "Stop && download ZIP", 21: "Start recording", 22: "Stop && download ZIP",
		23: "Additional diagnostics", 24: "Back up system", 25: "Compare with backup",
	}
	if len(uiButtons) != len(want) {
		t.Errorf("%d buttons, want %d", len(uiButtons), len(want))
	}
	for id, c := range want {
		if uiButtons[id] != c {
			t.Errorf("button %d = %q, want %q", id, uiButtons[id], c)
		}
	}
	actions := map[int]string{
		11: "check", 12: "logs", 13: "install", 14: "uninstall", 17: "ram",
		18: "waze-start", 19: "waze-stop", 21: "rg-start", 22: "rg-stop",
		24: "backup", 25: "compare",
	}
	if len(uiActions) != len(actions) {
		t.Errorf("%d actions, want %d", len(uiActions), len(actions))
	}
	for id, a := range actions {
		if uiActions[id] != a {
			t.Errorf("action %d = %q", id, uiActions[id])
		}
	}
	for _, id := range []int{15, 16, 23} {
		if uiActions[id] != "" {
			t.Errorf("button %d has unexpected worker action %q", id, uiActions[id])
		}
	}
}

func TestControlEnabledWhileBusy(t *testing.T) {
	for _, id := range []int{1, 2, 3, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25} {
		if !controlEnabled(id, false) {
			t.Errorf("control %d disabled when idle", id)
		}
		wantBusy := id == 15 || id == 16 || id == 20
		if got := controlEnabled(id, true); got != wantBusy {
			t.Errorf("control %d enabled while busy = %v, want %v", id, got, wantBusy)
		}
	}
}

func TestDiagnosticsVisibility(t *testing.T) {
	if !diagnosticsVisible(false, 23) {
		t.Error("diagnostics button did not reveal the rows")
	}
	if diagnosticsVisible(true, 23) {
		t.Error("diagnostics button did not hide the rows")
	}
	for _, id := range []int{18, 19, 21, 22} {
		if !diagnosticButton(id) || diagnosticsVisible(true, id) {
			t.Errorf("recorder button %d did not close diagnostics", id)
		}
	}
	for _, id := range []int{11, 15, 16, 20, 24, 25} {
		if diagnosticButton(id) || !diagnosticsVisible(true, id) || diagnosticsVisible(false, id) {
			t.Errorf("control %d affected diagnostics visibility", id)
		}
	}
}

func TestDisplayCaption(t *testing.T) {
	for _, tc := range []struct{ shared, display string }{
		{"Stop && download ZIP", "Stop & download ZIP"},
		{"Additional diagnostics", "Additional diagnostics"},
	} {
		if got := displayCaption(tc.shared); got != tc.display {
			t.Errorf("displayCaption(%q) = %q, want %q", tc.shared, got, tc.display)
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
