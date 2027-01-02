// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestPrivateFolderCreatesUserOnlyDirs(t *testing.T) {
	home := t.TempDir()
	t.Setenv("HOME", home)
	got, err := privateFolder()
	if err != nil {
		t.Fatal(err)
	}
	want := filepath.Join(home, "Library", "Application Support", "CarPlay HUD", "Installer")
	if got != want {
		t.Fatalf("path %q, want %q", got, want)
	}
	for _, p := range []string{got, filepath.Dir(got)} {
		fi, err := os.Stat(p)
		if err != nil {
			t.Fatal(err)
		}
		if fi.Mode().Perm() != 0700 {
			t.Fatalf("%s mode %v, want 0700", p, fi.Mode().Perm())
		}
	}
}

func TestPrivateFolderTightensLooseMode(t *testing.T) {
	home := t.TempDir()
	t.Setenv("HOME", home)
	dir := filepath.Join(home, "Library", "Application Support", "CarPlay HUD", "Installer")
	if err := os.MkdirAll(dir, 0755); err != nil {
		t.Fatal(err)
	}
	if _, err := privateFolder(); err != nil {
		t.Fatal(err)
	}
	fi, _ := os.Stat(dir)
	if fi.Mode().Perm() != 0700 {
		t.Fatalf("mode %v, want 0700", fi.Mode().Perm())
	}
}

func TestPrivateFolderRejectsSymlinks(t *testing.T) {
	for _, level := range []string{"CarPlay HUD", "Installer"} {
		home := t.TempDir()
		t.Setenv("HOME", home)
		base := filepath.Join(home, "Library", "Application Support")
		parent := filepath.Join(base, "CarPlay HUD")
		target := t.TempDir()
		if level == "CarPlay HUD" {
			os.MkdirAll(base, 0700)
			os.Symlink(target, parent)
		} else {
			os.MkdirAll(parent, 0700)
			os.Symlink(target, filepath.Join(parent, "Installer"))
		}
		if _, err := privateFolder(); err == nil || !strings.Contains(err.Error(), "symbolic link") {
			t.Fatalf("%s symlink: err %v", level, err)
		}
	}
}

func TestPrivateFolderRejectsForeignOwner(t *testing.T) {
	base := t.TempDir()
	if _, err := privateFolderIn(base, os.Getuid()+1); err == nil || !strings.Contains(err.Error(), "owned") {
		t.Fatalf("err %v", err)
	}
	if _, err := privateFolderIn(t.TempDir(), os.Getuid()); err != nil {
		t.Fatal(err)
	}
}

func TestOpenPathMissingFails(t *testing.T) {
	if err := openPath(filepath.Join(t.TempDir(), "nope")); err == nil {
		t.Fatal("want error for a missing path")
	}
}
