// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"bytes"
	"errors"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

type recorderShell struct {
	root     string
	truncate bool
}

func (s *recorderShell) run(cmd string, _ []byte) ([]byte, error) {
	if cmd == "/bin/uname -a" {
		return []byte("QNX hu-omap"), nil
	}
	cmd = strings.NewReplacer(app+"/VERSION", "./VERSION", recRoot, "./data", "/opt/aa-cp/cphud-waze", "./waze", "/dev/shmem/", "./logs/").Replace(cmd)
	// The head unit does not ship rmdir.
	c := exec.Command("sh", "-c", "rmdir() { return 127; }\n"+cmd)
	c.Dir = s.root
	out, err := c.Output()
	if s.truncate && strings.HasPrefix(cmd, "cat ") && (strings.Contains(cmd, ".ppm") || strings.Contains(cmd, "rg.log")) {
		return nil, nil
	}
	return out, err
}

func (s *recorderShell) stream(cmd string, w io.Writer) (int64, error) {
	out, err := s.run(cmd, nil)
	if err != nil {
		return 0, err
	}
	n, err := w.Write(out)
	return int64(n), err
}

func TestRecorderShellStream(t *testing.T) {
	s := &recorderShell{}
	var out bytes.Buffer
	n, err := s.stream("/bin/uname -a", &out)
	if err != nil || out.String() != "QNX hu-omap" || n != int64(out.Len()) {
		t.Fatalf("stream wrote %q, %d bytes, error %v", out.String(), n, err)
	}
}

func TestRecorderShell(t *testing.T) {
	if _, err := exec.LookPath("sh"); err != nil {
		t.Skip("requires a POSIX shell")
	}
	s := &recorderShell{root: t.TempDir()}
	write := func(name string, data []byte) {
		path := filepath.Join(s.root, name)
		if err := os.MkdirAll(filepath.Dir(path), 0700); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(path, data, 0700); err != nil {
			t.Fatal(err)
		}
	}
	write("logs/placeholder", nil)
	write("waze", []byte("#!/bin/sh\n"))
	e := engine{hu: s, folder: t.TempDir(), report: func(int, string) {}, ask: func(string) bool { return true }}
	run := func(action string) {
		t.Helper()
		if err := e.start(action); err != nil {
			t.Fatal(err)
		}
	}
	run("waze-start")
	active := filepath.Join(s.root, "data", "waze_rec")
	if _, err := os.Stat(active); err != nil {
		t.Fatal(err)
	}
	want := map[string][]byte{"waze_rec/001_L1_HIGHWAY_OUT_LEFT.ppm": {0, 10, 13, 255}, "waze_rec/index.csv": []byte("401\n"), "cphud_waze.log": []byte("log")}
	for name, b := range want {
		if strings.HasPrefix(name, "waze_rec/") {
			write("data/"+name, b)
		} else {
			write("logs/"+name, b)
		}
	}
	run("waze-start")
	s.truncate = true
	if e.start("waze-stop") == nil {
		t.Fatal("accepted short read")
	}
	if _, err := os.Stat(active); !errors.Is(err, os.ErrNotExist) {
		t.Fatal("still active")
	}
	if e.start("waze-start") == nil {
		t.Fatal("started over pending captures")
	}
	s.truncate = false
	folder := e.folder
	e.folder = filepath.Join(folder, "missing")
	if e.start("waze-stop") == nil {
		t.Fatal("accepted failed ZIP write")
	}
	e.folder = folder
	run("waze-stop")
	zips, _ := filepath.Glob(filepath.Join(folder, "*.zip"))
	if len(zips) != 1 {
		t.Fatal(zips)
	}
	if err := verifyCaptureZip(zips[0], want); err != nil {
		t.Fatal(err)
	}
	run("waze-stop")
	run("waze-start")
	run("waze-stop")
	files, err := os.ReadDir(filepath.Join(s.root, "data"))
	if err != nil || len(files) != 0 {
		t.Fatal(files, err)
	}
}

func TestRecorderKeepsUnrecognizedFiles(t *testing.T) {
	if _, err := exec.LookPath("sh"); err != nil {
		t.Skip("requires a POSIX shell")
	}
	for _, name := range []string{"notes.txt", ".hidden"} {
		s := &recorderShell{root: t.TempDir()}
		dir := filepath.Join(s.root, "data", "waze_rec")
		if err := os.MkdirAll(dir, 0700); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(filepath.Join(dir, name), []byte("keep"), 0600); err != nil {
			t.Fatal(err)
		}
		e := engine{hu: s, folder: t.TempDir(), report: func(int, string) {}, ask: func(string) bool { return true }}
		if e.start("waze-stop") == nil {
			t.Fatalf("removed directory containing %s", name)
		}
		kept, _ := filepath.Glob(filepath.Join(s.root, "data", "waze_rec.pending-*", name))
		if len(kept) != 1 {
			t.Fatalf("%s was deleted", name)
		}
	}
}

func TestVerifyWazeZip(t *testing.T) {
	e := engine{folder: t.TempDir(), token: "12345678"}
	path, err := e.archive("Test", map[string][]byte{"index.csv": []byte("401")})
	if err != nil {
		t.Fatal(err)
	}
	if verifyCaptureZip(path, map[string][]byte{"index.csv": []byte("4o1")}) == nil {
		t.Fatal("accepted mismatched ZIP contents")
	}
}

func TestRouteRecorder(t *testing.T) {
	if _, err := exec.LookPath("sh"); err != nil {
		t.Skip("requires POSIX shell")
	}
	s := &recorderShell{root: t.TempDir()}
	e := engine{hu: s, folder: t.TempDir(), report: func(int, string) {}, ask: func(string) bool { return true }}
	if e.start("rg-start") == nil {
		t.Fatal("missing version accepted")
	}
	if err := os.WriteFile(filepath.Join(s.root, "VERSION"), payload("VERSION"), 0600); err != nil {
		t.Fatal(err)
	}
	dir := filepath.Join(s.root, "logs")
	if err := os.Mkdir(dir, 0700); err != nil {
		t.Fatal(err)
	}
	run := func(action string) {
		t.Helper()
		if err := e.start(action); err != nil {
			t.Fatal(err)
		}
	}
	if err := os.WriteFile(filepath.Join(s.root, "waze"), []byte("#!/bin/sh\n"), 0700); err != nil {
		t.Fatal(err)
	}
	run("waze-start")
	if err := e.start("rg-start"); err == nil || !strings.Contains(err.Error(), "Waze recording") {
		t.Fatal("expected Waze interlock", err)
	}
	run("waze-stop")
	run("rg-start")
	if err := e.start("waze-start"); err == nil || !strings.Contains(err.Error(), "Google Maps recording") {
		t.Fatal("expected navigation interlock", err)
	}
	path := filepath.Join(dir, "cphud_rg.log")
	data := []byte("T 123 pid=123\nRG 5201 0005000101\n")
	if err := os.WriteFile(path, data, 0600); err != nil {
		t.Fatal(err)
	}
	run("rg-start")
	s.truncate = true
	if e.start("rg-stop") == nil {
		t.Fatal("truncated transfer accepted")
	}
	s.truncate = false
	if e.start("rg-start") == nil {
		t.Fatal("pending capture overwritten")
	}
	run("rg-stop")
	zips, _ := filepath.Glob(filepath.Join(e.folder, "Navigation-Debug-*.zip"))
	if len(zips) != 1 {
		t.Fatal(zips)
	}
	if err := verifyCaptureZip(zips[0], map[string][]byte{"route.log": data, "VERSION": payload("VERSION")}); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(path); !os.IsNotExist(err) {
		t.Fatal("capture left behind")
	}
	run("rg-stop")
}
