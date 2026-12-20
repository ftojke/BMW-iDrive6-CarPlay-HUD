package main

import (
	"context"
	"os/exec"
	"runtime"
	"testing"
	"time"
)

func TestTransactionFaults(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("transaction scenarios require a POSIX shell")
	}
	python, err := exec.LookPath("python3")
	if err != nil {
		t.Skip("python3 unavailable")
	}
	if _, err := exec.LookPath("/bin/sh"); err != nil {
		t.Skip("/bin/sh unavailable")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 120*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, python, "faults.py")
	cmd.Dir = "."
	output, err := cmd.CombinedOutput()
	if err != nil {
		t.Fatalf("transaction fault scenarios failed: %v\n%s", err, output)
	}
}
