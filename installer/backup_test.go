package main

import (
	"archive/zip"
	"crypto/sha256"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"regexp"
	"runtime"
	"strings"
	"testing"
)

const backupTestFile = "/fs/sda0/it's a file"
const backupTestCat = `cat '/fs/sda0/it'\''s a file'`

func backupFixture(t *testing.T) (*engine, *fakeUnit) {
	t.Helper()
	u := unit(t)
	u.wrongDriver = true
	u.data[backupTestFile] = []byte{0, 10, 13, 0xff}
	u.data["/fs/sda0/empty"] = nil
	u.walkReply = "D /fs/sda0\nF " + backupTestFile + "\nF /fs/sda0/empty\nD /fs/sda0/dir\nL /fs/sda0/link\nS /fs/sda0/special\nX /fs/sda0/excluded\nM /var/opt/conn\nCPHUD_WALK_END\n"
	return trial(t, u), u
}

func outputFile(t *testing.T, folder, pattern string) string {
	t.Helper()
	matches, err := filepath.Glob(filepath.Join(folder, pattern))
	if err != nil || len(matches) != 1 {
		t.Fatalf("output %s = %v, want one file: %v", pattern, matches, err)
	}
	return matches[0]
}

func backupContents(t *testing.T, folder string) map[string]string {
	t.Helper()
	name := outputFile(t, folder, "System-Backup-*.zip")
	if !regexp.MustCompile(`^System-Backup-[0-9]{8}-[0-9]{6}-[0-9a-f]{8}\.zip$`).MatchString(filepath.Base(name)) {
		t.Fatalf("invalid file name %q", name)
	}
	info, err := os.Stat(name)
	if err != nil {
		t.Fatal(err)
	}
	if runtime.GOOS != "windows" && info.Mode().Perm() != 0600 {
		t.Fatalf("backup permissions = %o", info.Mode().Perm())
	}
	z, err := zip.OpenReader(name)
	if err != nil {
		t.Fatal(err)
	}
	defer z.Close()
	if len(z.File) == 0 || z.File[len(z.File)-1].Name != "manifest.tsv" {
		t.Fatal("manifest.tsv must be the last ZIP entry")
	}
	contents := make(map[string]string)
	for _, f := range z.File {
		reader, err := f.Open()
		if err != nil {
			t.Fatal(err)
		}
		b, err := io.ReadAll(reader)
		reader.Close()
		if err != nil {
			t.Fatal(err)
		}
		contents[f.Name] = string(b)
	}
	return contents
}

func TestShellQuote(t *testing.T) {
	for input, want := range map[string]string{"": "''", "/fs/sda0/foo": "'/fs/sda0/foo'", backupTestFile: `'/fs/sda0/it'\''s a file'`, "'$()": `''\''$()'`} {
		if got := shellQuote(input); got != want {
			t.Errorf("shellQuote(%q) = %q, want %q", input, got, want)
		}
	}
}

func TestBackupZIPAndManifest(t *testing.T) {
	e, u := backupFixture(t)
	if err := e.start("backup"); err != nil {
		t.Fatalf("backup failed: %v", err)
	}
	contents := backupContents(t, e.folder)
	if empty, ok := contents["files/fs/sda0/empty"]; len(contents) != 3 || !ok || empty != "" || contents["files"+backupTestFile] != string(u.data[backupTestFile]) {
		t.Fatalf("ZIP contents = %q", contents)
	}
	want := fmt.Sprintf("D\t-\t-\t/fs/sda0\nF\t%x\t4\t%s\nF\t%x\t0\t/fs/sda0/empty\nD\t-\t-\t/fs/sda0/dir\nL\t-\t-\t/fs/sda0/link\nS\t-\t-\t/fs/sda0/special\nX\t-\t-\t/fs/sda0/excluded\nM\t-\t-\t/var/opt/conn\n", sha256.Sum256(u.data[backupTestFile]), backupTestFile, sha256.Sum256(nil))
	if contents["manifest.tsv"] != want {
		t.Fatalf("manifest = %q, want %q", contents["manifest.tsv"], want)
	}
}

func TestBackupStreamsSystemListing(t *testing.T) {
	e, _ := backupFixture(t)
	if err := e.start("backup"); err != nil {
		t.Fatalf("backup failed when walker run was unavailable: %v", err)
	}
}

func TestBackupReadOnly(t *testing.T) {
	e, u := backupFixture(t)
	if err := e.start("backup"); err != nil {
		t.Fatalf("backup failed: %v", err)
	}
	if len(u.commands) != 4 || u.commands[0] != "/bin/uname -a" || u.commands[1] != renderWalker("'/fs/sda0' '/var/opt/conn'", "''") || u.commands[2] != backupTestCat {
		t.Fatalf("unexpected backup commands: %q", u.commands)
	}
	for _, cmd := range u.commands[2:] {
		if !regexp.MustCompile(`^cat '(?:[^']|'\\'')*'$`).MatchString(cmd) || regexp.MustCompile(`\b(rm|mv|cp|chmod|mount|mkdir)\b|>`).MatchString(cmd) {
			t.Errorf("unexpected backup command %q", cmd)
		}
	}
}

func TestBackupUnreadable(t *testing.T) {
	e, u := backupFixture(t)
	delete(u.data, backupTestFile)
	var summary string
	e.report = func(n int, s string) {
		if n == 100 {
			summary = s
		}
	}
	if err := e.start("backup"); err != nil {
		t.Fatalf("backup with unreadable file failed: %v", err)
	}
	contents := backupContents(t, e.folder)
	if _, exists := contents["files"+backupTestFile]; exists || !strings.Contains(contents["manifest.tsv"], "E\t-\t-\t"+backupTestFile+"\n") || !strings.HasPrefix(summary, "1 files, 0 bytes, 1 unreadable.\n") {
		t.Fatalf("unreadable file not recorded correctly: %q, %q", contents, summary)
	}
}

func TestBackupConnectionFailure(t *testing.T) {
	e, u := backupFixture(t)
	e.hu = coverageRemote{u, func(cmd string) ([]byte, error, bool) {
		return []byte("partial"), io.ErrUnexpectedEOF, cmd == backupTestCat
	}}
	if err := e.start("backup"); !errors.Is(err, io.ErrUnexpectedEOF) {
		t.Fatalf("backup error = %v, want connection failure", err)
	}
	files, err := os.ReadDir(e.folder)
	if err != nil || len(files) != 0 {
		t.Fatalf("partial ZIP was left behind: %v %v", files, err)
	}
}

func TestBackupIncompleteListing(t *testing.T) {
	e, u := backupFixture(t)
	u.walkReply = "D /fs/sda0\nF " + backupTestFile + "\n"
	if err := e.start("backup"); err == nil || err.Error() != "Directory listing incomplete" {
		t.Fatalf("backup error = %v, want Directory listing incomplete", err)
	}
	if len(u.commands) != 2 {
		t.Fatalf("read files from an incomplete listing: %q", u.commands)
	}
}

func TestSystemListingStreamError(t *testing.T) {
	e, u := backupFixture(t)
	u.walkReply = "partial"
	u.walkStreamErr = io.ErrUnexpectedEOF
	_, err := e.listSystem()
	if !errors.Is(err, io.ErrUnexpectedEOF) || !strings.Contains(err.Error(), io.ErrUnexpectedEOF.Error()) {
		t.Fatalf("listing error = %v, want stream cause", err)
	}
}

func TestSystemListingTooLarge(t *testing.T) {
	e, u := backupFixture(t)
	u.walkReply = strings.Repeat("x", (32<<20)+1)
	_, err := e.listSystem()
	if err == nil || err.Error() != "Directory listing exceeds 32 MiB" {
		t.Fatalf("listing error = %v, want size limit error", err)
	}
}

func TestSystemListingReportsActivity(t *testing.T) {
	e, _ := backupFixture(t)
	var level int
	var message string
	e.report = func(n int, s string) { level, message = n, s }
	if _, err := e.listSystem(); err != nil {
		t.Fatal(err)
	}
	if level != 5 || message != "Listing system files" {
		t.Fatalf("listing report = %d %q", level, message)
	}
}

func TestBackupProgress(t *testing.T) {
	e, u := backupFixture(t)
	var listing strings.Builder
	for i := 0; i < 110; i++ {
		name := fmt.Sprintf("/fs/sda0/file%d", i)
		fmt.Fprintln(&listing, "F", name)
		u.data[name] = []byte{42}
	}
	u.walkReply = listing.String() + "CPHUD_WALK_END\n"
	var levels []int
	var summary string
	e.report = func(n int, s string) {
		levels = append(levels, n)
		if n == 100 {
			summary = s
		} else if strings.Contains(s, "/fs/sda0") {
			t.Errorf("progress contains file path: %q", s)
		}
	}
	if err := e.start("backup"); err != nil {
		t.Fatalf("backup failed: %v", err)
	}
	if len(levels) < 4 || levels[2] != 10 || levels[len(levels)-2] != 95 || levels[len(levels)-1] != 100 {
		t.Fatalf("unexpected progress: %v", levels)
	}
	for i := 3; i < len(levels); i++ {
		if levels[i] <= levels[i-1] {
			t.Fatalf("progress did not advance: %v", levels)
		}
	}
	name := outputFile(t, e.folder, "System-Backup-*.zip")
	if summary != "110 files, 110 bytes, 0 unreadable.\n"+name {
		t.Fatalf("unexpected summary %q", summary)
	}
}
