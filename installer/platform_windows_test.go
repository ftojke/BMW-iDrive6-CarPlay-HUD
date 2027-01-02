// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"os"
	"path/filepath"
	"testing"
	"unsafe"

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
	control, _, err := sd.Control()
	if err != nil {
		t.Fatalf("security descriptor control: %v", err)
	}
	if control&windows.SE_DACL_PROTECTED == 0 {
		t.Fatalf("security descriptor control = %#x, missing SE_DACL_PROTECTED", control)
	}
	dacl, _, err := sd.DACL()
	if err != nil {
		t.Fatalf("security descriptor DACL: %v", err)
	}
	if dacl == nil {
		t.Fatal("security descriptor DACL = nil, want one ACE")
	}
	if dacl.AceCount != 1 {
		t.Fatalf("DACL ACE count = %d, want 1", dacl.AceCount)
	}
	var ace *windows.ACCESS_ALLOWED_ACE
	if err := windows.GetAce(dacl, 0, &ace); err != nil {
		t.Fatalf("get DACL ACE 0: %v", err)
	}
	if ace.Header.AceType != windows.ACCESS_ALLOWED_ACE_TYPE {
		t.Fatalf("ACE type = %#x, want %#x", ace.Header.AceType, windows.ACCESS_ALLOWED_ACE_TYPE)
	}
	if ace.Mask != 0x1F01FF {
		t.Fatalf("ACE mask = %#x, want %#x", ace.Mask, 0x1F01FF)
	}
	const inheritFlags = windows.OBJECT_INHERIT_ACE | windows.CONTAINER_INHERIT_ACE
	if ace.Header.AceFlags&inheritFlags != inheritFlags {
		t.Fatalf("ACE flags = %#x, want inheritance flags %#x", ace.Header.AceFlags, inheritFlags)
	}
	user, err := windows.GetCurrentProcessToken().GetTokenUser()
	if err != nil {
		t.Fatalf("current process token user: %v", err)
	}
	sid := (*windows.SID)(unsafe.Pointer(&ace.SidStart))
	if !sid.Equals(user.User.Sid) {
		t.Fatalf("ACE SID = %s, want %s", sid, user.User.Sid)
	}
	if err := openPath(0, filepath.Join(t.TempDir(), "missing")); err == nil {
		t.Fatal("opening missing path succeeded")
	}
}
