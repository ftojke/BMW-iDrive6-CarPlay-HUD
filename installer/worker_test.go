// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"
)

func TestEndpointValidation(t *testing.T) {
	for _, tc := range []struct{ host, port, password, addr, err string }{
		{" 127.0.0.1 ", "00022", "secret", "127.0.0.1:22", ""},
		{"127.0.0.1", "0", "secret", "", "Enter the IPv4 address and a port from 1 to 65535."},
		{"127.0.0.1", "65536", "secret", "", "Enter the IPv4 address and a port from 1 to 65535."},
		{"127.0.0.1", " 22", "secret", "", "Enter the IPv4 address and a port from 1 to 65535."},
		{"::1", "22", "secret", "", "Enter the IPv4 address and a port from 1 to 65535."},
		{"localhost", "22", "secret", "", "Enter the IPv4 address and a port from 1 to 65535."},
		{"127.0.0.1", "22", "", "", "Enter the head unit SSH password."},
		{"bad", "22", "", "", "Enter the IPv4 address and a port from 1 to 65535."},
	} {
		t.Run(tc.host+"/"+tc.port+"/"+tc.password, func(t *testing.T) {
			got, err := validateEndpoint(tc.host, tc.port, tc.password)
			if got != tc.addr {
				t.Errorf("address = %q, want %q", got, tc.addr)
			}
			if tc.err == "" && err != nil {
				t.Fatalf("unexpected error: %v", err)
			}
			if tc.err != "" && (err == nil || err.Error() != tc.err) {
				t.Errorf("error = %v, want %q", err, tc.err)
			}
		})
	}
}

func TestLicenseWrite(t *testing.T) {
	folder := t.TempDir()
	path, err := writeLicense(folder)
	if err != nil {
		t.Fatal(err)
	}
	if path != filepath.Join(folder, "LICENSE.txt") {
		t.Fatalf("path = %q", path)
	}
	data, err := os.ReadFile(path)
	if err != nil || !bytes.Equal(data, payload("LICENSE.txt")) {
		t.Fatalf("license contents: %v", err)
	}
	if _, err := writeLicense(filepath.Join(folder, "missing")); err == nil {
		t.Fatal("expected write error")
	}
}
