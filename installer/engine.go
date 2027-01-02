// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"archive/zip"
	"bytes"
	"crypto/rand"
	"crypto/sha256"
	"embed"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"time"
)

//go:embed payload/* transaction.sh
var bundle embed.FS

//go:embed guard/carplay.sh
var carplayGuard string

var (
	errCarPlayActive  = errors.New("CarPlay is active. Disconnect your iPhone from CarPlay and try again. No installation files were changed.")
	errCarPlayUnknown = errors.New("Could not verify that CarPlay is disconnected. No installation files were changed. Check the connection and try again.")
)

func (e *engine) requireDisconnected() error {
	state, err := e.text(carplayGuard + "\ncarplay_state")
	if err == nil {
		switch state {
		case "CLEAR":
			return nil
		case "ACTIVE":
			return errCarPlayActive
		}
	}
	return errCarPlayUnknown
}

const (
	bin    = "/fs/sda0/opt/conn/bin/carplay/mm-ipod"
	config = "/var/opt/conn/carplay/iap2_Wifi.cfg"
	app    = "/fs/sda0/opt/aa-cp"
	driver = "/opt/conn/lib/carplay/ipod-drvr-iap2.so"
)

var files = []string{"libnbt_carplay_hud.so", "cphud-waze", "cphud-hg", "mm-ipod-wrapper.sh", "VERSION"}
var logs = []string{"cphud.log", "cphud_hg.log", "cphud_waze.log"}
var versionRE = regexp.MustCompile("^v[0-9]+[.][0-9]+[.][0-9]+(-[a-zA-Z0-9.-]+)?$")

func payload(name string) []byte {
	b, err := bundle.ReadFile("payload/" + name)
	if err != nil {
		panic(err)
	}
	return b
}
func version() string { return strings.TrimSpace(string(payload("VERSION"))) }
func elf(b []byte) bool {
	return len(b) >= 20 && string(b[:6]) == "\x7fELF\x01\x01" && b[18] == 40 && b[19] == 0
}
func digest(b []byte) string { return fmt.Sprintf("%X", sha256.Sum256(b)) }
func checkBundle() error {
	if !versionRE.MatchString(version()) {
		return errors.New("Invalid embedded version")
	}
	for _, f := range []string{"libnbt_carplay_hud.so", "cphud-waze", "cphud-hg", "cphud-most", "check"} {
		if !elf(payload(f)) {
			return fmt.Errorf("Invalid embedded ARM binary: %s", f)
		}
	}
	if !bytes.HasPrefix(payload("mm-ipod-wrapper.sh"), []byte("#!/bin/sh\n")) {
		return errors.New("Invalid embedded wrapper")
	}
	return nil
}
func mergeConfig(data []byte) ([]byte, error) {
	if len(bytes.TrimSpace(data)) == 0 || bytes.IndexByte(data, 0) >= 0 {
		return nil, errors.New("Invalid CarPlay configuration")
	}
	count := 0
	inside := false
	entries := map[string][]string{}
	for _, s := range strings.Split(string(data), "\n") {
		s = strings.TrimSpace(s)
		if strings.HasPrefix(s, "[") {
			inside = strings.EqualFold(s, "[ident]")
			if inside {
				count++
			}
		} else if inside {
			key, value, ok := strings.Cut(s, "=")
			if !ok {
				continue
			}
			key = strings.ToLower(strings.TrimSpace(key))
			if key != "sendmsgs" && key != "recvmsgs" {
				continue
			}
			if _, exists := entries[key]; exists {
				return nil, errors.New("Duplicate [ident] key")
			}
			entries[key] = strings.Fields(strings.ReplaceAll(strings.ToLower(value), ",", " "))
		}
	}
	if count == 0 {
		out := bytes.Clone(data)
		if out[len(out)-1] != '\n' {
			out = append(out, '\n')
		}
		out = append(out, payload("iap2_ident.cfgfrag")...)
		if !bytes.Contains(out, []byte("[ident]")) {
			return nil, errors.New("Missing embedded route configuration")
		}
		return out, nil
	}
	if count != 1 {
		return nil, errors.New("Duplicate [ident] sections")
	}
	for k, ids := range map[string][]string{"sendmsgs": {"0x5200", "0x5203"}, "recvmsgs": {"0x5201", "0x5202", "0x5204"}} {
		for _, id := range ids {
			if !strings.Contains(" "+strings.Join(entries[k], " ")+" ", " "+id+" ") {
				return nil, fmt.Errorf("Existing [ident] lacks %s in %s. Manual review required", id, k)
			}
		}
	}
	return data, nil
}

type engine struct {
	hu     remote
	folder string
	report func(int, string)
	ask    func(string) bool
	token  string
	stage  []string
}

func (e *engine) text(cmd string) (string, error) {
	b, err := e.hu.run(cmd, nil)
	return strings.TrimSpace(strings.ReplaceAll(string(b), "\r", "")), err
}
func (e *engine) read(path string) ([]byte, error) { return e.hu.run("cat '"+path+"'", nil) }
func (e *engine) prefix() string                   { return "/dev/shmem/cphud_" + e.token }
func (e *engine) send(name string, b []byte) error {
	path := e.prefix() + "." + name
	e.stage = append(e.stage, path)
	if _, err := e.hu.run("umask 077; set -C; cat > '"+path+"'", b); err != nil {
		return fmt.Errorf("Upload %s: %w", name, err)
	}
	return e.verify(path, b)
}
func (e *engine) verify(path string, want []byte) error {
	b, err := e.read(path)
	if err != nil {
		return err
	}
	if !bytes.Equal(b, want) {
		return fmt.Errorf("File verification failed: %s", path)
	}
	return nil
}
func (e *engine) cleanup() {
	if len(e.stage) > 0 {
		if _, err := e.text("rm -f " + strings.Join(e.stage, " ")); err != nil {
			e.report(-1, "Temporary file cleanup could not be confirmed.")
		}
	}
}
func (e *engine) exists(path string) (bool, error) {
	s, err := e.text("if test -f '" + path + "'; then echo YES; else echo NO; fi")
	if err != nil {
		return false, err
	}
	if s != "YES" && s != "NO" {
		return false, errors.New("Unexpected SSH file check output")
	}
	return s == "YES", nil
}

type snapshot struct {
	installed                bool
	label                    string
	active, stock, cfg, orig []byte
}

func (e *engine) inspect() (s snapshot, err error) {
	s.active, err = e.read(bin)
	if err != nil {
		return
	}
	real, err := e.exists(bin + ".real")
	if err != nil {
		return
	}
	if elf(s.active) {
		if real {
			return s, errors.New("Stock binary and .real both present. Check previous installation first")
		}
		s.label = "Stock"
		s.stock = s.active
	} else {
		if !real || !bytes.Contains(s.active, []byte("mm-ipod.real")) || !bytes.Contains(s.active, []byte("libnbt_carplay_hud.so")) {
			return s, errors.New("Unknown mm-ipod wrapper or missing stock backup")
		}
		s.stock, err = e.read(bin + ".real")
		if err != nil {
			return
		}
		if !elf(s.stock) {
			return s, errors.New("Invalid mm-ipod.real backup")
		}
		s.installed = true
		s.label = "Legacy (no version file)"
		found, x := e.exists(app + "/VERSION")
		if x != nil {
			return s, x
		}
		if found {
			s.label, err = e.text("cat '" + app + "/VERSION'")
			if err != nil {
				return
			}
			if !versionRE.MatchString(s.label) {
				return s, errors.New("Unexpected installed VERSION")
			}
		}
	}
	s.cfg, err = e.read(config)
	if err != nil {
		return
	}
	orig, err := e.exists(config + ".orig")
	if err != nil {
		return
	}
	if orig {
		s.orig, err = e.read(config + ".orig")
		if err != nil {
			return
		}
		if len(bytes.TrimSpace(s.orig)) == 0 || bytes.IndexByte(s.orig, 0) >= 0 {
			return s, errors.New("Invalid configuration backup")
		}
	}
	return s, nil
}

func (e *engine) archive(kind string, items map[string][]byte) (string, error) {
	name := kind + "-" + time.Now().Format("20060102-150405") + "-" + e.token[:8] + ".zip"
	path := filepath.Join(e.folder, name)
	f, err := os.OpenFile(path, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
	if err != nil {
		return "", err
	}
	complete := false
	defer func() {
		if !complete {
			f.Close()
			os.Remove(path)
		}
	}()
	z := zip.NewWriter(f)
	for name, b := range items {
		w, x := z.Create(name)
		if x != nil {
			return "", x
		}
		if _, x = w.Write(b); x != nil {
			return "", x
		}
	}
	if err = z.Close(); err != nil {
		return "", err
	}
	if err = f.Sync(); err != nil {
		return "", err
	}
	if err = f.Close(); err != nil {
		return "", err
	}
	complete = true
	return path, nil
}

func (e *engine) download() error {
	items := map[string][]byte{}
	var report strings.Builder
	for i, name := range logs {
		e.report(25+15*i, "Reading "+name)
		b, err := e.read("/dev/shmem/" + name)
		if err != nil || len(b) == 0 {
			fmt.Fprintln(&report, name, "missing, empty or unavailable")
			continue
		}
		items[name] = b
		fmt.Fprintln(&report, name, len(b), "bytes")
	}
	n := len(items)
	m, err := e.text("mount")
	line := regexp.MustCompile("(?m)^.* on /fs/sda0/?[ \t].*$").FindString(m)
	if err != nil || line == "" {
		line = "Mount entry unavailable"
	}
	fmt.Fprintln(&report, line)
	if n == 0 && line == "Mount entry unavailable" {
		return errors.New("No logs or mount information available")
	}
	items["mount.txt"] = []byte(report.String())
	path, err := e.archive("CarPlay-HUD-Logs", items)
	if err != nil {
		return err
	}
	e.report(100, fmt.Sprintf("%d of 3 logs. Review for private details before sharing.\n%s", n, path))
	return nil
}

func (e *engine) mode() (string, error) {
	s, err := e.text(e.prefix() + ".check")
	if err != nil {
		return "", err
	}
	if s != "RO" && s != "RW" {
		return "", errors.New("Unknown filesystem state")
	}
	return s, nil
}

func (e *engine) start(action string) error {
	if err := checkBundle(); err != nil {
		return err
	}
	var random [12]byte
	if _, err := rand.Read(random[:]); err != nil {
		return err
	}
	e.token = fmt.Sprintf("%x", random)
	if action == "backup" || action == "compare" {
		e.report(5, "Checking head unit identity")
	} else {
		defer e.cleanup()
		e.report(12, "Checking head unit identity")
	}
	id, err := e.text("/bin/uname -a")
	if err != nil {
		return err
	}
	if !regexp.MustCompile("(?m)^QNX[ \t]+hu-omap\\b").MatchString(id) || strings.Contains(id, "hu-jacinto") {
		return errors.New("Expected hu-omap running QNX")
	}
	switch action {
	case "logs":
		return e.download()
	case "backup":
		return e.backup()
	case "compare":
		return e.compare()
	}
	if action == "rg-start" || action == "rg-stop" {
		return e.routeRecorder(action)
	}
	if action == "waze-start" || action == "waze-stop" {
		return e.wazeRecorder(action)
	}
	e.report(18, "Verifying CarPlay driver SHA-256")
	drv, err := e.read(driver)
	if err != nil {
		return err
	}
	if digest(drv) != strings.TrimSpace(string(payload("driver.sha256"))) {
		return errors.New("Incompatible ipod-drvr-iap2.so. No changes made")
	}
	s, err := e.inspect()
	if err != nil {
		return err
	}
	e.report(26, "Installed: "+s.label)
	if action == "check" {
		_, err = mergeConfig(s.cfg)
		if err != nil {
			return err
		}
		e.report(100, "Compatible driver and configuration. No files changed.")
		return nil
	}
	if action != "install" && action != "uninstall" && action != "ram" {
		return errors.New("Unknown operation")
	}
	if action == "uninstall" && !s.installed {
		e.report(100, "Already stock. Nothing to remove.")
		return nil
	}
	if action == "install" && s.installed {
		action = "update"
	}
	if action != "ram" {
		e.report(28, "Checking that CarPlay is disconnected")
		if err = e.requireDisconnected(); err != nil {
			return err
		}
	}
	cfg := s.cfg
	if action != "uninstall" {
		cfg, err = mergeConfig(s.cfg)
		if err != nil {
			return err
		}
	}
	note := ""
	if action == "uninstall" && s.orig == nil {
		note = "\nNo .orig backup. Current Wi-Fi configuration will be preserved.\n"
	}
	question := fmt.Sprintf("%s CarPlay HUD?\n\nInstalled: %s\nPackage: %s\n%s\nPark the car, keep power stable and disconnect CarPlay. Do not interrupt the operation.\n\nProceed with the change?", strings.ToUpper(action), s.label, version(), note)
	if action == "ram" {
		question = "Test the package in RAM?\n\nThe test copies temporary files to /dev/shmem, verifies them, runs self-tests and removes them. It does not remount the filesystem or stop CarPlay.\n\nRun this test while parked."
	}
	if !e.ask(question) {
		e.report(0, "Cancelled. No files changed.")
		return nil
	}
	if action != "ram" {
		e.report(32, "Saving local backup")
		backup := map[string][]byte{"mm-ipod.before": s.active, "mm-ipod.stock": s.stock, "iap2_Wifi.cfg.before": s.cfg}
		if s.orig != nil {
			backup["iap2_Wifi.cfg.stock"] = s.orig
		}
		path, err := e.archive("Backup", backup)
		if err != nil {
			return err
		}
		e.report(36, "Backup: "+path)
	}
	if err = e.send("check", payload("check")); err != nil {
		return err
	}
	p := e.prefix()
	if _, err = e.text("chmod 700 " + p + ".check"); err != nil {
		return err
	}
	if mode, x := e.mode(); x != nil || mode != "RO" {
		return errors.New("Cannot confirm initial read-only state of /fs/sda0. Refusing to start")
	}
	e.report(40, "Verified read-only before changes")
	selected := payload
	if action != "uninstall" {
		e.report(41, "Detecting cluster connection in RAM. This can take 40 seconds")
		if err = e.send("detect", payload("cphud-most")); err != nil {
			return err
		}
		transport, detectErr := e.text("chmod 700 " + p + ".detect && " + p + ".detect --detect")
		if detectErr != nil {
			return fmt.Errorf("Cluster detection failed before installation: %w", detectErr)
		}
		switch transport {
		case "ETHERNET":
			e.report(42, "Ethernet KOMBI detected. Using High Guidance.")
		case "MOST":
			e.report(42, "MOST HUDTerminal detected. Using experimental MOST guidance.")
			selected = func(name string) []byte {
				if name == "cphud-hg" {
					return payload("cphud-most")
				}
				return payload(name)
			}
		default:
			reason, known := strings.CutPrefix(transport, "UNKNOWN ")
			if !known {
				reason = fmt.Sprintf("unexpected detector reply %.200q", transport)
			}
			return fmt.Errorf("No Ethernet KOMBI or MOST HUDTerminal detected. Reason: %.300s. Wake the cluster and retry. No installation files changed", reason)
		}
		for i, name := range files {
			e.report(42+i*5, "Verifying RAM copy of "+name)
			if err = e.send(name, selected(name)); err != nil {
				return err
			}
		}
		if !bytes.Equal(cfg, s.cfg) {
			e.report(65, "Verifying RAM copy of configuration")
			if err = e.send("config", cfg); err != nil {
				return err
			}
		}
		e.report(68, "Running staged self-tests")
		if _, err = e.text("chmod 755 " + p + ".libnbt_carplay_hud.so " + p + ".cphud-hg " + p + ".cphud-waze && " + selftest(p+".")); err != nil {
			return err
		}
	}
	if action == "ram" {
		e.report(82, "Checking read-only after RAM self-tests")
		if m, x := e.mode(); x != nil || m != "RO" {
			return errors.New("Could not verify read-only status after RAM test")
		}
		e.report(94, "Removing temporary RAM files")
		if _, x := e.text("rm -f " + strings.Join(e.stage, " ")); x != nil {
			return fmt.Errorf("RAM test finished but cleanup failed: %w", x)
		}
		e.stage = nil
		e.report(100, "RAM self-tests passed. Read-only verified. No installation performed.")
		return nil
	}
	if err = e.verify(bin, s.active); err != nil {
		return err
	}
	if err = e.verify(config, s.cfg); err != nil {
		return err
	}
	if s.installed {
		if err = e.verify(bin+".real", s.stock); err != nil {
			return err
		}
	}
	e.report(76, "Applying changes on the head unit")
	if err = e.apply(action); err != nil {
		return err
	}
	e.report(90, "Checking the final files")
	if action == "uninstall" {
		if err = e.verify(bin, s.stock); err != nil {
			return err
		}
		if s.orig != nil {
			cfg = s.orig
		}
		for _, f := range append([]string{"mm-ipod.real"}, files...) {
			path := app + "/" + f
			if f == "mm-ipod.real" {
				path = bin + ".real"
			}
			if found, x := e.exists(path); x != nil || found {
				return fmt.Errorf("Restore incomplete: check %s", path)
			}
		}
	} else {
		for _, f := range files {
			if err = e.verify(app+"/"+f, selected(f)); err != nil {
				return err
			}
		}
		if err = e.verify(bin, payload("mm-ipod-wrapper.sh")); err != nil {
			return err
		}
		if err = e.verify(bin+".real", s.stock); err != nil {
			return err
		}
		if _, err = e.text(selftest("/opt/aa-cp/")); err != nil {
			return err
		}
	}
	if err = e.verify(config, cfg); err != nil {
		return err
	}
	e.report(100, "Verified. Restart the head unit before reconnecting CarPlay.")
	return nil
}
func selftest(prefix string) string {
	return "LD_PRELOAD=" + prefix + "libnbt_carplay_hud.so NBT_CARPLAY_SELFTEST=1 /bin/uname && " + prefix + "cphud-waze --selftest && " + prefix + "cphud-hg --selftest"
}

func (e *engine) apply(action string) error {
	b, _ := bundle.ReadFile("transaction.sh")
	cmd := strings.NewReplacer("@OP@", action, "@TOKEN@", e.token, "@CARPLAY_GUARD@", carplayGuard).Replace(string(b))
	reply, opErr := e.text(cmd)
	// Independent readback after the shell's EXIT trap. Never claim success
	// based on a zero SSH status alone. Do not race another installer's lock.
	_, marker, found := strings.Cut("\n"+reply, "\nCPHUD_END ")
	fields := strings.Fields("CPHUD_END " + marker)
	known := found && len(fields) == 5
	mode, err := e.mode()
	if (!known || fields[1] != "UNCHANGED") && (mode != "RO" || err != nil) {
		e.report(82, "Read-only not confirmed. Retrying remount.")
		_, _ = e.text("test ! -f /dev/shmem/cphud_install.lock && mount -ur /fs/sda0")
		mode, err = e.mode()
	}
	if err != nil || mode != "RO" {
		return errors.New("READ-ONLY NOT VERIFIED. Keep power stable. Check /fs/sda0 before any further changes")
	}
	e.report(86, "Verified /fs/sda0 read-only")
	if !known {
		return fmt.Errorf("Operation not confirmed (busy or incomplete). Check installed state. %v", opErr)
	}
	if fields[1] == "UNCHANGED" && fields[4] == "ok" {
		switch fields[2] {
		case "carplay-active":
			return errCarPlayActive
		case "carplay-unknown":
			return errCarPlayUnknown
		}
	}
	if opErr != nil || fields[1] != "RO" || fields[2] != "complete" || fields[3] != "ok" || fields[4] != "ok" {
		return fmt.Errorf("Change not confirmed at %s. Rollback: %s. Cleanup: %s. %v", fields[2], fields[3], fields[4], opErr)
	}
	return nil
}
