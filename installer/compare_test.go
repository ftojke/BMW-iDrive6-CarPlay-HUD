package main

import (
	"archive/zip"
	"crypto/sha256"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func compareFixtureBackup(t *testing.T, folder, name, manifest string) string {
	t.Helper()
	path := filepath.Join(folder, name)
	f, err := os.Create(path)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	z := zip.NewWriter(f)
	w, err := z.Create("manifest.tsv")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := io.WriteString(w, manifest); err != nil {
		t.Fatal(err)
	}
	if err := z.Close(); err != nil {
		t.Fatal(err)
	}
	return path
}

func TestCompareClasses(t *testing.T) {
	e, u := backupFixture(t)
	manifest := fmt.Sprintf("D\t-\t-\t/fs/sda0\nF\t%x\t4\t%s\nF\t%x\t2\t/fs/sda0/hash\nF\t%x\t2\t/fs/sda0/size\nL\t-\t-\t/fs/sda0/type\nD\t-\t-\t/fs/sda0/removed\n",
		sha256.Sum256(u.data[backupTestFile]), backupTestFile, sha256.Sum256([]byte("AB")), sha256.Sum256([]byte("DEF")))
	compareFixtureBackup(t, e.folder, "System-Backup-20260101-000000-00000000.zip", manifest)
	u.data["/fs/sda0/hash"] = []byte("XY")
	u.data["/fs/sda0/size"] = []byte("DEF")
	u.walkReply = "D /fs/sda0\nF " + backupTestFile + "\nF /fs/sda0/hash\nF /fs/sda0/size\nD /fs/sda0/type\nF /fs/sda0/empty\nCPHUD_WALK_END\n"
	var summary string
	e.report = func(n int, s string) {
		if n == 100 {
			summary = s
		} else if strings.Contains(s, "/fs/sda0") {
			t.Errorf("progress contains a file path: %q", s)
		}
	}
	if err := e.start("compare"); err != nil {
		t.Fatalf("compare failed: %v", err)
	}
	path := outputFile(t, e.folder, "Compare-*.txt")
	b, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	want := "Added\t/fs/sda0/empty\nChanged\t/fs/sda0/hash\nRemoved\t/fs/sda0/removed\nChanged\t/fs/sda0/size\nChanged\t/fs/sda0/type\n"
	if string(b) != want {
		t.Errorf("compare report = %q, want %q", b, want)
	}
	if summary != "2 unchanged, 3 changed, 1 added, 1 removed.\n"+path {
		t.Errorf("compare summary = %q", summary)
	}
	if len(u.commands) != 6 || u.commands[0] != "/bin/uname -a" || u.commands[1] != renderWalker("'/fs/sda0' '/var/opt/conn'", "''") || u.commands[2] != backupTestCat {
		t.Fatalf("unexpected compare commands: %q", u.commands)
	}
	for _, cmd := range u.commands[2:] {
		if !strings.HasPrefix(cmd, "cat '") {
			t.Errorf("compare sent a non-cat command: %q", cmd)
		}
	}
}

func TestCompareUsesNewestName(t *testing.T) {
	e, u := backupFixture(t)
	compareFixtureBackup(t, e.folder, "System-Backup-20260101-000000-00000000.zip", "invalid old manifest\n")
	newest := compareFixtureBackup(t, e.folder, "System-Backup-20260102-000000-00000000.zip", "D\t-\t-\t/fs/sda0\n")
	oldTime := time.Unix(1234567, 0)
	if err := os.Chtimes(newest, oldTime, oldTime); err != nil {
		t.Fatal(err)
	}
	u.walkReply = "D /fs/sda0\nCPHUD_WALK_END\n"
	if err := e.start("compare"); err != nil {
		t.Fatalf("could not compare using latest backup name: %v", err)
	}
	path := outputFile(t, e.folder, "Compare-*.txt")
	if content, err := os.ReadFile(path); len(content) != 0 || err != nil {
		t.Fatalf("expected no differences: %q %v", content, err)
	}
}

func TestCompareNoBackup(t *testing.T) {
	e, u := backupFixture(t)
	compareFixtureBackup(t, e.folder, "Backup-stock.zip", "D\t-\t-\t/fs/sda0\n")
	if err := e.start("compare"); err == nil || err.Error() != "No system backup found. Run Back up system first." {
		t.Fatalf("compare error = %v, want no system backup", err)
	}
	if len(u.commands) != 1 {
		t.Fatalf("compared without a backup: %q", u.commands)
	}
}

func TestCompareMalformedManifest(t *testing.T) {
	for name, manifest := range map[string]string{
		"columns":     "D\t-\t/fs/sda0\n",
		"hash":        "F\tnot-a-hash\t1\t/fs/sda0/a\n",
		"size":        fmt.Sprintf("F\t%x\t-1\t/fs/sda0/a\n", sha256.Sum256(nil)),
		"type":        "Q\t-\t-\t/fs/sda0\n",
		"placeholder": "L\t-\t0\t/fs/sda0/link\n",
		"duplicate":   "D\t-\t-\t/fs/sda0\nD\t-\t-\t/fs/sda0\n",
		"path":        "D\t-\t-\t/fs/sda0/../sda1\n",
	} {
		t.Run(name, func(t *testing.T) {
			e, u := backupFixture(t)
			compareFixtureBackup(t, e.folder, "System-Backup-20260101-000000-00000000.zip", manifest)
			if err := e.start("compare"); err == nil || !strings.Contains(err.Error(), "Invalid backup manifest at line") {
				t.Fatalf("compare accepted a malformed manifest or returned the wrong error: %v", err)
			}
			if len(u.commands) != 1 {
				t.Fatalf("compared with a malformed manifest: %q", u.commands)
			}
		})
	}
}
