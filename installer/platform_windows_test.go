// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"os"
	"path/filepath"
	"testing"

	"golang.org/x/sys/windows"
)

func TestPlatformFolderAndOpenMissingPath(t *testing.T) {
	t.Setenv("LocalAppData", t.TempDir())
	base, err := os.UserCacheDir()
	if err != nil {
		t.Fatal(err)
	}
	folder, err := privateFolder()
	if err != nil {
		t.Fatal(err)
	}
	if want := filepath.Join(base, "CarPlay HUD", "Installer"); folder != want {
		t.Fatalf("folder = %q, want %q", folder, want)
	}
	if info, err := os.Stat(folder); err != nil || !info.IsDir() {
		t.Fatalf("private folder: %v", err)
	}
	sd, err := windows.GetNamedSecurityInfo(folder, windows.SE_FILE_OBJECT, windows.DACL_SECURITY_INFORMATION)
	if err != nil {
		t.Fatal(err)
	}
	user, err := windows.GetCurrentProcessToken().GetTokenUser()
	if err != nil {
		t.Fatal(err)
	}
	wantACL := "D:P(A;OICI;FA;;;" + user.User.Sid.String() + ")"
	if got := sd.String(); got != wantACL {
		t.Fatalf("security descriptor = %q, want %q", got, wantACL)
	}
	if err := openPath(0, filepath.Join(t.TempDir(), "missing")); err == nil {
		t.Fatal("opening missing path succeeded")
	}
}
