package main

import (
	"os"
	"os/exec"
	"path/filepath"
	"reflect"
	"runtime"
	"sort"
	"strings"
	"testing"
)

func TestWalkScript(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("requires /bin/sh")
	}
	root := filepath.Join(t.TempDir(), "root")
	for _, dir := range []string{"deep/nest", "empty", ".hidden", "excluded"} {
		if err := os.MkdirAll(filepath.Join(root, dir), 0700); err != nil {
			t.Fatal(err)
		}
	}
	for _, name := range []string{"deep/nest/data", ".hidden/.file", "..extra", "one's file", `back\slash`, "excluded/nope"} {
		if err := os.WriteFile(filepath.Join(root, name), nil, 0600); err != nil {
			t.Fatal(err)
		}
	}
	for name, target := range map[string]string{"dir-link": "deep", "loop": "loop", "broken": "missing"} {
		if err := os.Symlink(target, filepath.Join(root, name)); err != nil {
			t.Fatal(err)
		}
	}
	cmd := exec.Command("/bin/sh", "-c", renderWalker("'"+root+"' '"+root+"/missing'", "'"+root+"/excluded'"))
	cmd.Env = []string{"PATH=" + t.TempDir()}
	b, err := cmd.CombinedOutput()
	if err != nil {
		t.Fatalf("walker failed: %v\n%s", err, b)
	}
	lines := strings.Split(strings.TrimSuffix(string(b), "\n"), "\n")
	if lines[len(lines)-1] != "CPHUD_WALK_END" {
		t.Fatalf("walker did not end with CPHUD_WALK_END: %q", lines)
	}
	got := lines[:len(lines)-1]
	want := []string{
		"D " + root, "D " + root + "/.hidden", "D " + root + "/deep", "D " + root + "/deep/nest", "D " + root + "/empty",
		"F " + root + "/.hidden/.file", "F " + root + "/..extra", "F " + root + "/deep/nest/data", "F " + root + "/one's file", "F " + root + `/back\slash`,
		"L " + root + "/broken", "L " + root + "/dir-link", "L " + root + "/loop", "M " + root + "/missing", "X " + root + "/excluded",
	}
	sort.Strings(got)
	sort.Strings(want)
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("walker entries = %q\nwant %q", got, want)
	}
}
