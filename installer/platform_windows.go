// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"os"
	"path/filepath"
	"runtime"
	"syscall"

	"golang.org/x/sys/windows"
)

var shell = windows.NewLazySystemDLL("shell32.dll")

func privateFolder() (string, error) {
	base, err := os.UserCacheDir()
	if err != nil {
		return "", err
	}
	path := filepath.Join(base, "CarPlay HUD", "Installer")
	if err = os.MkdirAll(path, 0700); err != nil {
		return "", err
	}
	user, err := windows.GetCurrentProcessToken().GetTokenUser()
	if err != nil {
		return "", err
	}
	sd, err := windows.SecurityDescriptorFromString("D:P(A;OICI;FA;;;" + user.User.Sid.String() + ")")
	if err != nil {
		return "", err
	}
	acl, _, err := sd.DACL()
	if err != nil {
		return "", err
	}
	if err = windows.SetNamedSecurityInfo(path, windows.SE_FILE_OBJECT, windows.DACL_SECURITY_INFORMATION|windows.PROTECTED_DACL_SECURITY_INFORMATION, nil, nil, acl, nil); err != nil {
		return "", err
	}
	return path, nil
}

func openPath(owner uintptr, path string) error {
	p := str(path)
	result := call(shell, "ShellExecuteW", owner, 0, ptr(p), 0, 0, 1)
	runtime.KeepAlive(p)
	if result <= 32 {
		return syscall.Errno(result)
	}
	return nil
}
