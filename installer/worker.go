// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"errors"
	"net"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

func validateEndpoint(host, port, password string) (string, error) {
	ip := strings.TrimSpace(host)
	n, err := strconv.Atoi(port)
	if err != nil || n < 1 || n > 65535 || net.ParseIP(ip).To4() == nil {
		return "", errors.New("Enter the IPv4 address and a port from 1 to 65535.")
	}
	if password == "" {
		return "", errors.New("Enter the head unit SSH password.")
	}
	return net.JoinHostPort(ip, strconv.Itoa(n)), nil
}

func writeLicense(folder string) (string, error) {
	name := filepath.Join(folder, "LICENSE.txt")
	if err := os.WriteFile(name, payload("LICENSE.txt"), 0600); err != nil {
		return "", err
	}
	return name, nil
}
