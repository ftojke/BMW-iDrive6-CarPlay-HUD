// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import "strings"

// Platform-neutral UI rules for both native windows: captions, which
// buttons lock while an action runs, when the password clears, and how worker
// events become status text. The native shell only draws what this decides.

var uiActions = map[int]string{
	11: "check", 12: "logs", 13: "install", 14: "uninstall", 17: "ram",
	18: "waze-start", 19: "waze-stop", 21: "rg-start", 22: "rg-stop",
	24: "backup", 25: "compare",
}
var uiButtons = map[int]string{
	11: "Check version", 12: "Download logs", 13: "Install / Update", 14: "Uninstall",
	15: "Open folder", 16: "Licenses", 17: "Test in RAM", 18: "Start recording",
	19: "Stop && download ZIP", 21: "Start recording", 22: "Stop && download ZIP",
	23: "Additional diagnostics", 24: "Back up system", 25: "Compare with backup",
}

// Lock the endpoint fields, worker actions and diagnostics toggle during a run.
func controlEnabled(id int, busy bool) bool {
	return !busy || !(id >= 1 && id <= 3 || id == 23 || uiActions[id] != "")
}

func diagnosticButton(id int) bool { return id == 18 || id == 19 || id == 21 || id == 22 }

func diagnosticsVisible(visible bool, id int) bool {
	if id == 23 {
		return !visible
	}
	return visible && !diagnosticButton(id)
}

func displayCaption(caption string) string { return strings.ReplaceAll(caption, "&&", "&") }

// A retained password must never follow the user to another endpoint.
func passwordShouldClear(oldHost, oldPort, newHost, newPort string) bool {
	return oldHost != newHost || oldPort != newPort
}

func canQuit(busy bool) bool { return !busy }

type tone int

const (
	toneMuted tone = iota
	toneBlue
	toneGood
	toneBad
)

type uiModel struct {
	busy     bool
	progress int
	status   string
	tone     tone
	log      string
}

type uiUpdate struct{ alert string }

func newUIModel() *uiModel { return &uiModel{status: "Ready", tone: toneMuted} }

func (m *uiModel) begin(caption string) {
	m.busy, m.progress, m.status, m.tone, m.log = true, 0, caption, toneBlue, ""
}

// apply folds one worker event in. Levels: >=0 progress, -1 note, -3 done,
// -4 failed. A failure message is also returned as an alert.
func (m *uiModel) apply(level int, msg string) uiUpdate {
	if level >= 0 {
		m.progress = level
	}
	if level == -3 || level == -4 {
		m.busy = false
		switch {
		case level == -4:
			m.status, m.tone = "Stopped", toneBad
		case m.progress == 0:
			m.status, m.tone = "Cancelled", toneMuted
		default:
			m.status, m.tone = "Complete", toneGood
		}
	}
	if msg != "" {
		m.log += strings.ReplaceAll(msg, "\r", "") + "\n"
	}
	if level == -4 {
		return uiUpdate{alert: msg}
	}
	return uiUpdate{}
}
