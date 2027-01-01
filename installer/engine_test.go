package main

import (
	"archive/zip"
	"bytes"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

type fakeUnit struct {
	transport                                       string
	data                                            map[string][]byte
	commands                                        []string
	badUpload, wrongDriver, wrongBoard, badSelftest bool
	mode, reply                                     string
	carplay                                         string
	probeFailed                                     bool
	walkReply                                       string
	walkStreamErr                                   error
}

func unit(t *testing.T) *fakeUnit {
	u := &fakeUnit{mode: "RO", transport: "ETHERNET", data: map[string][]byte{bin: payload("cphud-hg"), config: []byte("[wifi]\n")}}
	u.data[driver], _ = os.ReadFile("../p0/20261104_214328/bin/ipod-drvr-iap2.so")
	return u
}
func (u *fakeUnit) run(cmd string, input []byte) ([]byte, error) {
	u.commands = append(u.commands, cmd)
	switch {
	case cmd == carplayGuard+"\ncarplay_state":
		if u.probeFailed {
			return nil, errors.New("pidin unavailable")
		}
		if u.carplay != "" {
			return []byte(u.carplay), nil
		}
		return []byte("CLEAR"), nil
	case cmd == "/bin/uname -a":
		if u.wrongBoard {
			return []byte("QNX hu-jacinto"), nil
		}
		return []byte("QNX hu-omap 6.5.0"), nil
	case strings.Contains(cmd, "\necho CPHUD_WALK_END\n"):
		return nil, errors.New("walker must use stream")
	case cmd == "mount":
		return []byte("/dev/test on /fs/sda0 type qnx6 (ro)"), nil
	case strings.HasPrefix(cmd, "if test -f '"):
		if _, ok := u.data[strings.Split(cmd, "'")[1]]; ok {
			return []byte("YES"), nil
		}
		return []byte("NO"), nil
	case strings.HasPrefix(cmd, "cat '"):
		name := strings.Split(cmd, "'")[1]
		if name == driver && u.wrongDriver {
			return []byte("different"), nil
		}
		if b, ok := u.data[name]; ok {
			return b, nil
		}
		return nil, os.ErrNotExist
	case strings.HasPrefix(cmd, "umask 077;"):
		if u.badUpload {
			input = []byte("partial")
		}
		u.data[strings.Split(cmd, "'")[1]] = input
		return nil, nil
	case strings.HasSuffix(cmd, ".detect --detect"):
		path := strings.Fields(cmd)[2]
		if cmd != "chmod 700 "+path+" && "+path+" --detect" || !bytes.Equal(u.data[path], payload("cphud-most")) {
			return nil, errors.New("wrong detector")
		}
		if u.transport == "error" {
			return nil, errors.New("detector failed")
		}
		return []byte(u.transport), nil
	case strings.HasPrefix(cmd, "chmod 700 "):
		return nil, nil
	case strings.Contains(cmd, "NBT_CARPLAY_SELFTEST"):
		if u.badSelftest {
			return nil, errors.New("selftest failed")
		}
		return nil, nil
	case strings.HasPrefix(cmd, "rm -f "):
		for _, path := range strings.Fields(cmd)[2:] {
			delete(u.data, path)
		}
		return nil, nil
	case strings.HasPrefix(cmd, "/dev/shmem/") && strings.HasSuffix(cmd, ".check"):
		return []byte(u.mode), nil
	case strings.HasPrefix(cmd, "test ! -f"):
		return nil, nil
	case strings.HasPrefix(cmd, "#!/bin/sh"):
		if u.reply != "" {
			return []byte(u.reply), nil
		}
		nonce := strings.Split(strings.Split(cmd, "\nid=")[1], "\n")[0]
		p := "/dev/shmem/cphud_" + nonce + "."
		if strings.Contains(cmd, "\nop=uninstall\n") {
			u.data[bin] = u.data[bin+".real"]
			delete(u.data, bin+".real")
			u.data[config] = u.data[config+".orig"]
			delete(u.data, config+".orig")
			for _, name := range files {
				delete(u.data, app+"/"+name)
			}
		} else {
			if _, exists := u.data[bin+".real"]; !exists {
				u.data[bin+".real"] = u.data[bin]
			}
			if cfg, ok := u.data[p+"config"]; ok {
				u.data[config+".orig"] = u.data[config]
				u.data[config] = cfg
			}
			for _, name := range files {
				u.data[app+"/"+name] = u.data[p+name]
			}
			u.data[bin] = u.data[p+"mm-ipod-wrapper.sh"]
		}
		return []byte("CPHUD_END RO complete ok ok\n"), nil
	}
	return nil, fmt.Errorf("unexpected request: %.50s", cmd)
}

func (u *fakeUnit) stream(cmd string, w io.Writer) (int64, error) {
	u.commands = append(u.commands, cmd)
	if strings.Contains(cmd, "CPHUD_WALK_END") {
		if u.walkStreamErr != nil {
			return 0, u.walkStreamErr
		}
		n, err := io.WriteString(w, u.walkReply)
		return int64(n), err
	}
	name := strings.ReplaceAll(strings.TrimSuffix(strings.TrimPrefix(cmd, "cat '"), "'"), `'\''`, "'")
	b, ok := u.data[name]
	if !ok {
		return 0, &remoteExitError{os.ErrNotExist}
	}
	n, err := w.Write(b)
	return int64(n), err
}
func trial(t *testing.T, u *fakeUnit) *engine {
	return &engine{hu: u, folder: t.TempDir(), token: "12345678", report: func(int, string) {}, ask: func(string) bool { return true }}
}
func TestEmbeddedPackage(t *testing.T) {
	if err := checkBundle(); err != nil {
		t.Fatal(err)
	}
	if strings.Contains(string(payload("mm-ipod-wrapper.sh")), "\r") {
		t.Fatal("CRLF")
	}
}
func TestConfig(t *testing.T) {
	raw := []byte("[test]\r\nfirst=2")
	b, err := mergeConfig(raw)
	if err != nil || !bytes.HasPrefix(b, raw) {
		t.Fatal(err)
	}
	n, err := mergeConfig(b)
	if err != nil || !bytes.Equal(n, b) {
		t.Fatal("non-idempotent config")
	}
	for _, bad := range []string{"", "[ident]", "[ident]\n[ident]\n", string(b) + "sendmsgs=0x1234\n"} {
		if _, err = mergeConfig([]byte(bad)); err == nil {
			t.Fatal("accepted invalid config")
		}
	}
}
func TestClusterSelection(t *testing.T) {
	u := unit(t)
	if len(u.data[driver]) == 0 {
		t.Skip("requires local driver capture")
	}
	if bytes.Equal(payload("cphud-hg"), payload("cphud-most")) {
		t.Fatal("duplicate modules")
	}
	for _, transport := range []string{"MOST", "ETHERNET", "MOST"} {
		u.transport = transport
		want := "cphud-hg"
		if transport == "MOST" {
			want = "cphud-most"
		}
		for _, action := range []string{"ram", "install"} {
			before := u.data[app+"/cphud-hg"]
			if err := trial(t, u).start(action); err != nil {
				t.Fatal(transport, action, err)
			}
			expected := payload(want)
			if action == "ram" {
				expected = before
			}
			if !bytes.Equal(u.data[app+"/cphud-hg"], expected) {
				t.Fatal(transport, action, "wrong installed module")
			}
			for path := range u.data {
				if strings.HasPrefix(path, "/dev/shmem/") || path == app+"/cphud-most" || path == app+"/detect" {
					t.Fatal("unexpected file", path)
				}
			}
		}
	}
	for reply, reason := range map[string]string{
		"":                 `unexpected detector reply ""`,
		"UNKNOWN":          `unexpected detector reply "UNKNOWN"`,
		"MOST\nETHERNET":   "unexpected detector reply",
		"error":            "detector failed",
		"UNKNOWN no reply": "Reason: no reply.",
	} {
		u.transport = reply
		u.commands = nil
		err := trial(t, u).start("install")
		if err == nil || strings.Contains(strings.Join(u.commands, "\n"), "mount -uw") {
			t.Fatal("unsafe selection", reply)
		}
		if !strings.Contains(err.Error(), reason) {
			t.Fatal("missing reason", reply, err)
		}
		if !bytes.Equal(u.data[app+"/cphud-hg"], payload("cphud-most")) {
			t.Fatal("existing module changed on failed detection")
		}
	}
	if err := trial(t, u).start("uninstall"); err != nil {
		t.Fatal(err)
	}
}

func TestLifecycle(t *testing.T) {
	u := unit(t)
	if len(u.data[driver]) == 0 {
		t.Skip("local car driver capture not available")
	}
	for _, a := range []string{"check", "install", "install", "check", "uninstall"} {
		e := trial(t, u)
		if err := e.start(a); err != nil {
			t.Fatal(a, err)
		}
		if a != "check" {
			backups, _ := filepath.Glob(e.folder + "/Backup-*.zip")
			if len(backups) != 1 {
				t.Fatal("no backup")
			}
		}
	}
	if !elf(u.data[bin]) || string(u.data[config]) != "[wifi]\n" {
		t.Fatal("not restored")
	}
}
func TestRAMOnly(t *testing.T) {
	u := unit(t)
	if len(u.data[driver]) == 0 {
		t.Skip("optional local driver capture missing")
	}
	e := trial(t, u)
	if err := e.start("ram"); err != nil {
		t.Fatal(err)
	}
	cmd := strings.Join(u.commands, "\n")
	if strings.Contains(cmd, "mount -u") || strings.Contains(cmd, "slay ") || !strings.Contains(cmd, "NBT_CARPLAY_SELFTEST") || !strings.Contains(cmd, "rm -f /dev/shmem/cphud_") {
		t.Fatal("RAM mode violated its command boundary")
	}
}
func TestStopBeforeWrite(t *testing.T) {
	for _, f := range []string{"board", "hash", "cancel", "config", "upload", "selftest", "RW", "unknown", "wrapper"} {
		t.Run(f, func(t *testing.T) {
			u := unit(t)
			e := trial(t, u)
			if f != "board" && f != "hash" && len(u.data[driver]) == 0 {
				t.Skip("requires local capture")
			}
			switch f {
			case "board":
				u.wrongBoard = true
			case "hash":
				u.wrongDriver = true
			case "cancel":
				e.ask = func(string) bool { return false }
			case "config":
				u.data[config] = []byte("[ident]")
			case "upload":
				u.badUpload = true
			case "selftest":
				u.badSelftest = true
			case "RW", "unknown":
				u.mode = f
			case "wrapper":
				u.data[bin] = []byte("not a recognized wrapper")
			}
			err := e.start("install")
			if (err == nil) != (f == "cancel") {
				t.Fatal(err)
			}
			if strings.Contains(strings.Join(u.commands, "\n"), "mount -uw") {
				t.Fatal("unexpected write")
			}
		})
	}
}
func TestIndependentReadback(t *testing.T) {
	for _, s := range []string{"RO", "RW", "unknown"} {
		for _, r := range []string{"CPHUD_END RO complete ok ok", "CPHUD_END RO copy ok ok", "CPHUD_END RO complete failed ok", "CPHUD_END UNVERIFIED complete ok ok", "invalid"} {
			u := unit(t)
			u.mode = s
			u.reply = r
			ok := trial(t, u).apply("install") == nil
			if ok != (s == "RO" && r == "CPHUD_END RO complete ok ok") {
				t.Fatal(s, r)
			}
		}
	}
}

func TestCarPlayInterlock(t *testing.T) {
	for _, operation := range []string{"install", "update", "uninstall"} {
		for _, state := range []string{"ACTIVE", "UNKNOWN", "partial", "failure"} {
			t.Run(operation+"/"+state, func(t *testing.T) {
				u := unit(t)
				if len(u.data[driver]) == 0 {
					t.Skip("requires local driver capture")
				}
				if operation != "install" {
					u.data[bin+".real"] = u.data[bin]
					u.data[bin] = payload("mm-ipod-wrapper.sh")
				}
				u.carplay = state
				u.probeFailed = state == "failure"
				e := trial(t, u)
				e.ask = func(string) bool { t.Fatal("unexpected confirmation"); return false }
				action := operation
				if operation == "update" {
					action = "install"
				}
				want := errCarPlayUnknown
				if state == "ACTIVE" {
					want = errCarPlayActive
				}
				if err := e.start(action); !errors.Is(err, want) {
					t.Fatalf("got %v, want %v", err, want)
				}
				if len(e.stage) != 0 || u.commands[len(u.commands)-1] != carplayGuard+"\ncarplay_state" {
					t.Fatal("work continued after blocked probe")
				}
				if fs, err := os.ReadDir(e.folder); err != nil || len(fs) != 0 {
					t.Fatal("unexpected backup")
				}
			})
		}
	}
	for marker, want := range map[string]error{"carplay-active": errCarPlayActive, "carplay-unknown": errCarPlayUnknown} {
		u := unit(t)
		u.reply = "CPHUD_END UNCHANGED " + marker + " ok ok"
		if err := trial(t, u).apply("update"); !errors.Is(err, want) {
			t.Fatal(err)
		}
		if len(u.commands) != 2 || !strings.Contains(u.commands[0], carplayGuard) || strings.Contains(u.commands[0], "@CARPLAY_GUARD@") {
			t.Fatal("missing guard or extra commands after refusal")
		}
	}
}
func TestCarPlayAllowsNonPersistentActions(t *testing.T) {
	for _, action := range []string{"logs", "check", "ram"} {
		u := unit(t)
		if action != "logs" && len(u.data[driver]) == 0 {
			t.Skip("requires local driver capture")
		}
		u.carplay = "ACTIVE"
		if err := trial(t, u).start(action); err != nil {
			t.Fatal(action, err)
		}
		for _, cmd := range u.commands {
			if strings.Contains(cmd, "carplay_state") || strings.Contains(cmd, "mount -u") || strings.Contains(cmd, "slay ") {
				t.Fatal("unexpected command", cmd)
			}
		}
	}
}
func TestPartialLogs(t *testing.T) {
	u := unit(t)
	u.data["/dev/shmem/cphud.log"] = []byte("demo")
	e := trial(t, u)
	if err := e.start("logs"); err != nil {
		t.Fatal(err)
	}
	z, _ := filepath.Glob(e.folder + "/*.zip")
	if len(z) != 1 {
		t.Fatal(z)
	}
	a, err := zip.OpenReader(z[0])
	if err != nil {
		t.Fatal(err)
	}
	defer a.Close()
	if len(a.File) != 2 {
		t.Fatal("unexpected archive contents")
	}
	for _, cmd := range u.commands {
		if !strings.HasPrefix(cmd, "cat '") && cmd != "mount" && cmd != "/bin/uname -a" {
			t.Fatal(cmd)
		}
	}
}
