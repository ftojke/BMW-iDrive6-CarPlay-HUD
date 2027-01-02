package main

import (
	"errors"
	"io"
	"os"
	"strings"
	"testing"
)

type coverageRemote struct {
	*fakeUnit
	override func(string) ([]byte, error, bool)
}

func (r coverageRemote) run(cmd string, input []byte) ([]byte, error) {
	if b, err, ok := r.override(cmd); ok {
		r.commands = append(r.commands, cmd)
		return b, err
	}
	return r.fakeUnit.run(cmd, input)
}

func (r coverageRemote) stream(cmd string, w io.Writer) (int64, error) {
	if b, err, ok := r.override(cmd); ok {
		r.commands = append(r.commands, cmd)
		n, writeErr := w.Write(b)
		if writeErr != nil {
			return int64(n), writeErr
		}
		return int64(n), err
	}
	return r.fakeUnit.stream(cmd, w)
}

func TestEngineCoverage(t *testing.T) {
	t.Run("disconnect", func(t *testing.T) {
		for _, tc := range []struct {
			state   string
			failure bool
			want    error
		}{{"CLEAR", false, nil}, {"ACTIVE", false, errCarPlayActive}, {"UNKNOWN", false, errCarPlayUnknown}, {"", true, errCarPlayUnknown}} {
			u := unit(t)
			u.carplay = tc.state
			u.probeFailed = tc.failure
			if got := trial(t, u).requireDisconnected(); !errors.Is(got, tc.want) {
				t.Fatalf("%s: %v", tc.state, got)
			}
		}
	})
	t.Run("exists", func(t *testing.T) {
		u := unit(t)
		e := trial(t, u)
		for _, tc := range []struct {
			path string
			want bool
		}{{bin, true}, {"missing", false}} {
			got, err := e.exists(tc.path)
			if err != nil || got != tc.want {
				t.Fatalf("%s: %v %v", tc.path, got, err)
			}
		}
		for _, tc := range []struct {
			output string
			err    error
		}{{"MAYBE", nil}, {"", os.ErrPermission}} {
			e.hu = coverageRemote{u, func(string) ([]byte, error, bool) { return []byte(tc.output), tc.err, true }}
			if _, err := e.exists("anything"); err == nil {
				t.Fatal("accepted invalid file check")
			}
		}
	})
	t.Run("inspect", func(t *testing.T) {
		for _, tc := range []struct {
			name      string
			setup     func(*fakeUnit)
			want      string
			installed bool
		}{
			{"stock", func(*fakeUnit) {}, "Stock", false},
			{"conflicting stock", func(u *fakeUnit) { u.data[bin+".real"] = u.data[bin] }, "error", false},
			{"unknown wrapper", func(u *fakeUnit) { u.data[bin] = []byte("unknown") }, "error", false},
			{"bad backup", func(u *fakeUnit) { u.data[bin] = payload("mm-ipod-wrapper.sh"); u.data[bin+".real"] = []byte("bad") }, "error", false},
			{"legacy", func(u *fakeUnit) { u.data[bin+".real"] = u.data[bin]; u.data[bin] = payload("mm-ipod-wrapper.sh") }, "Legacy (no version file)", true},
			{"versioned", func(u *fakeUnit) {
				u.data[bin+".real"] = u.data[bin]
				u.data[bin] = payload("mm-ipod-wrapper.sh")
				u.data[app+"/VERSION"] = []byte("v1.2.3\n")
				u.data[config+".orig"] = []byte("original")
			}, "v1.2.3", true},
			{"bad version", func(u *fakeUnit) {
				u.data[bin+".real"] = u.data[bin]
				u.data[bin] = payload("mm-ipod-wrapper.sh")
				u.data[app+"/VERSION"] = []byte("bad")
			}, "error", false},
			{"bad config backup", func(u *fakeUnit) { u.data[config+".orig"] = []byte(" \x00") }, "error", false},
			{"missing binary", func(u *fakeUnit) { delete(u.data, bin) }, "error", false},
			{"missing config", func(u *fakeUnit) { delete(u.data, config) }, "error", false},
		} {
			t.Run(tc.name, func(t *testing.T) {
				u := unit(t)
				tc.setup(u)
				s, err := trial(t, u).inspect()
				if tc.want == "error" {
					if err == nil {
						t.Fatal("expected error")
					}
					return
				}
				if err != nil || s.label != tc.want || s.installed != tc.installed {
					t.Fatalf("snapshot %+v: %v", s, err)
				}
				if tc.name == "versioned" && string(s.orig) != "original" {
					t.Fatal("backup missing")
				}
			})
		}
	})
	t.Run("cleanup", func(t *testing.T) {
		u := unit(t)
		e := trial(t, u)
		var report string
		e.report = func(_ int, s string) { report = s }
		e.stage = []string{"/tmp/one", "/tmp/two"}
		e.hu = coverageRemote{u, func(cmd string) ([]byte, error, bool) {
			if strings.HasPrefix(cmd, "rm -f ") {
				return nil, os.ErrPermission, true
			}
			return nil, nil, false
		}}
		e.cleanup()
		if !strings.Contains(report, "cleanup") || u.commands[len(u.commands)-1] != "rm -f /tmp/one /tmp/two" {
			t.Fatalf("cleanup: %q %v", report, u.commands)
		}
	})
	t.Run("selftest", func(t *testing.T) {
		got := selftest("/tmp/staged.")
		for _, want := range []string{"LD_PRELOAD=/tmp/staged.libnbt_carplay_hud.so", "NBT_CARPLAY_SELFTEST=1 /bin/uname", "/tmp/staged.cphud-waze --selftest", "/tmp/staged.cphud-hg --selftest"} {
			if !strings.Contains(got, want) {
				t.Fatalf("missing %s: %s", want, got)
			}
		}
	})
	t.Run("wrong board", func(t *testing.T) {
		u := unit(t)
		u.wrongBoard = true
		if err := trial(t, u).start("install"); err == nil || !strings.Contains(err.Error(), "hu-omap") {
			t.Fatalf("got %v", err)
		}
	})
}
