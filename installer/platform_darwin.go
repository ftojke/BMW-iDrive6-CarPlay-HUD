// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"syscall"
)

// privateFolder returns ~/Library/Application Support/CarPlay HUD/Installer,
// created user-only. Symlinked or foreign-owned directories are refused.
func privateFolder() (string, error) {
	base, err := os.UserConfigDir()
	if err != nil {
		return "", err
	}
	return privateFolderIn(base, os.Getuid())
}

func privateFolderIn(base string, uid int) (string, error) {
	path := base
	for _, part := range []string{"CarPlay HUD", "Installer"} {
		path = filepath.Join(path, part)
		if err := os.MkdirAll(filepath.Dir(path), 0700); err != nil {
			return "", err
		}
		if _, err := os.Lstat(path); os.IsNotExist(err) {
			if err = os.Mkdir(path, 0700); err != nil {
				return "", err
			}
		}
		fi, err := os.Lstat(path)
		if err != nil {
			return "", err
		}
		if fi.Mode()&os.ModeSymlink != 0 {
			return "", fmt.Errorf("%s is a symbolic link", path)
		}
		if !fi.IsDir() {
			return "", fmt.Errorf("%s is not a folder", path)
		}
		if st, ok := fi.Sys().(*syscall.Stat_t); !ok || int(st.Uid) != uid {
			return "", fmt.Errorf("%s is not owned by the current user", path)
		}
		if err = os.Chmod(path, 0700); err != nil {
			return "", err
		}
	}
	return path, nil
}

// openPath opens a file or folder with its default application.
func openPath(path string) error {
	if _, err := os.Stat(path); err != nil {
		return err
	}
	return exec.Command("open", path).Run()
}
