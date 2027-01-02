// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"bytes"
	"encoding/base64"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"

	"golang.org/x/crypto/ssh"
)

// One TCP connection and one authenticated SSH client per user action.
// Each operation uses a fresh exec channel, never a terminal or SFTP.
type remote interface {
	run(cmd string, input []byte) ([]byte, error)
	stream(cmd string, w io.Writer) (int64, error)
}
type link struct {
	socket net.Conn
	client *ssh.Client
}

func connect(endpoint, password, folder string, confirm func(string) bool) (*link, error) {
	host, _, err := net.SplitHostPort(endpoint)
	if err != nil || net.ParseIP(host).To4() == nil {
		return nil, errors.New("Enter an IPv4 address and SSH port.")
	}
	d := net.Dialer{Timeout: 6 * time.Second}
	if net.ParseIP(host).IsLinkLocalUnicast() {
		adapters, _ := net.Interfaces()
		for _, a := range adapters {
			if a.Flags&net.FlagUp == 0 || a.Flags&net.FlagLoopback != 0 {
				continue
			}
			addrs, _ := a.Addrs()
			for _, addr := range addrs {
				ip, _, _ := net.ParseCIDR(addr.String())
				if ip.To4() != nil && ip.IsLinkLocalUnicast() {
					d.LocalAddr = &net.TCPAddr{IP: ip}
					break
				}
			}
			if d.LocalAddr != nil {
				break
			}
		}
	}
	c, err := d.Dial("tcp4", endpoint)
	if err != nil {
		return nil, fmt.Errorf("ENET / SSH connection failed: %w", err)
	}
	c.SetDeadline(time.Now().Add(20 * time.Second))
	var accepted, acceptedType string
	known, _ := readKnownUnits(folder)
	cfg := &ssh.ClientConfig{User: "root", Auth: []ssh.AuthMethod{ssh.Password(password)},
		HostKeyCallback: func(_ string, _ net.Addr, key ssh.PublicKey) error {
			fp := ssh.FingerprintSHA256(key)
			if accepted != "" {
				if fp != accepted || key.Type() != acceptedType {
					return errors.New("SSH key changed during the session")
				}
				return nil
			}
			old, found := known[endpoint]
			prompt := "Verify this head unit's SSH fingerprint before you continue.\n\n" + endpoint + "\n" + key.Type() + "\n" + fp + "\n\nTrust this key?"
			if found && (old.kind != key.Type() || old.fp != fp) {
				prompt = "Warning: this head unit's SSH key has changed since last time.\n\n" + endpoint + "\nOld fingerprint: " + old.fp + "\nNew fingerprint: " + fp + "\n\nTrust the new key?"
			}
			if (!found || old.kind != key.Type() || old.fp != fp) && !confirm(prompt) {
				return errors.New("SSH host key not accepted")
			}
			accepted = fp
			acceptedType = key.Type()
			c.SetDeadline(time.Now().Add(20 * time.Second))
			return nil
		}}
	conn, ch, r, err := ssh.NewClientConn(c, endpoint, cfg)
	if err != nil {
		c.Close()
		return nil, fmt.Errorf("SSH handshake or login failed: %w", err)
	}
	c.SetDeadline(time.Time{})
	saveKnownUnit(folder, endpoint, acceptedType, accepted)
	return &link{c, ssh.NewClient(conn, ch, r)}, nil
}
func (l *link) close() { l.client.Close(); l.socket.Close() }

type capture struct {
	bytes.Buffer
	limit  int
	excess bool
}

func (c *capture) Write(p []byte) (int, error) {
	n := len(p)
	if n > c.limit {
		c.excess = true
		p = p[:c.limit]
	}
	c.limit -= len(p)
	c.Buffer.Write(p)
	return n, nil
}
func (l *link) run(cmd string, input []byte) ([]byte, error) {
	l.socket.SetDeadline(time.Now().Add(120 * time.Second))
	defer l.socket.SetDeadline(time.Time{})
	s, err := l.client.NewSession()
	if err != nil {
		return nil, err
	}
	defer s.Close()
	// Use only Write, not bytes.Buffer.ReadFrom, so limits always apply.
	out := &capture{limit: 32 << 20}
	diag := &capture{limit: 8192}
	s.Stdout = writer{out}
	s.Stderr = writer{diag}
	if input != nil {
		s.Stdin = bytes.NewReader(input)
	}
	err = s.Run(cmd)
	if out.excess {
		return nil, errors.New("Unexpectedly large reply from head unit")
	}
	if err != nil {
		return out.Bytes(), fmt.Errorf("%w %s", err, strings.TrimSpace(diag.String()))
	}
	return out.Bytes(), nil
}

type writer struct{ c *capture }

func (w writer) Write(p []byte) (int, error) { return w.c.Write(p) }

type remoteExitError struct{ err error }

func (e *remoteExitError) Error() string { return e.err.Error() }
func (e *remoteExitError) Unwrap() error { return e.err }

type streamWriter struct {
	io.Writer
	socket net.Conn
	n      int64
	err    error
}

func (w *streamWriter) Write(p []byte) (int, error) {
	if w.err = w.socket.SetDeadline(time.Now().Add(60 * time.Second)); w.err != nil {
		return 0, w.err
	}
	n, err := w.Writer.Write(p)
	w.n += int64(n)
	if err == nil && n != len(p) {
		err = io.ErrShortWrite
	}
	w.err = err
	return n, err
}

func (l *link) stream(cmd string, w io.Writer) (int64, error) {
	if err := l.socket.SetDeadline(time.Now().Add(60 * time.Second)); err != nil {
		return 0, err
	}
	defer l.socket.SetDeadline(time.Time{})
	s, err := l.client.NewSession()
	if err != nil {
		return 0, err
	}
	defer s.Close()
	diag := &capture{limit: 8192}
	out := &streamWriter{Writer: w, socket: l.socket}
	stderr := &streamWriter{Writer: writer{diag}, socket: l.socket}
	s.Stdout, s.Stderr = out, stderr
	err = s.Run(cmd)
	if out.err != nil {
		return out.n, out.err
	}
	if stderr.err != nil {
		return out.n, stderr.err
	}
	if err != nil {
		var exit *ssh.ExitError
		if info := strings.TrimSpace(diag.String()); info != "" {
			err = fmt.Errorf("%w %s", err, info)
		}
		if errors.As(err, &exit) && exit.ExitStatus() > 0 && exit.Signal() == "" {
			err = &remoteExitError{err}
		}
	}
	return out.n, err
}

type knownUnit struct{ kind, fp string }

func readKnownUnits(folder string) (map[string]knownUnit, error) {
	units := make(map[string]knownUnit)
	f, err := os.Open(filepath.Join(folder, "known_units"))
	if os.IsNotExist(err) {
		return units, nil
	}
	if err != nil {
		return units, err
	}
	defer f.Close()
	data, err := io.ReadAll(io.LimitReader(f, 64<<10))
	if err != nil {
		return units, err
	}
	if len(data) == 64<<10 {
		return units, errors.New("known units file too large")
	}
	duplicates := make(map[string]bool)
	for _, line := range strings.Split(string(data), "\n") {
		parts := strings.Split(line, "\t")
		if len(parts) != 3 {
			continue
		}
		host, port, err := net.SplitHostPort(parts[0])
		n, portErr := strconv.Atoi(port)
		if err != nil || net.ParseIP(host).To4() == nil || portErr != nil || n < 1 || n > 65535 {
			continue
		}
		if parts[1] == "" || strings.ContainsAny(parts[1], " \r\n\x00") || !strings.HasPrefix(parts[2], "SHA256:") {
			continue
		}
		sum, err := base64.RawStdEncoding.DecodeString(strings.TrimPrefix(parts[2], "SHA256:"))
		if err != nil || len(sum) != 32 {
			continue
		}
		if _, duplicate := units[parts[0]]; duplicate || duplicates[parts[0]] {
			delete(units, parts[0])
			duplicates[parts[0]] = true
			continue
		}
		units[parts[0]] = knownUnit{parts[1], parts[2]}
	}
	return units, nil
}

func saveKnownUnit(folder, endpoint, kind, fp string) {
	units, err := readKnownUnits(folder)
	if err != nil {
		return
	}
	units[endpoint] = knownUnit{kind, fp}
	f, err := os.CreateTemp(folder, ".known_units-*")
	if err != nil {
		return
	}
	name := f.Name()
	defer os.Remove(name)
	for endpoint, unit := range units {
		if _, err = fmt.Fprintf(f, "%s\t%s\t%s\n", endpoint, unit.kind, unit.fp); err != nil {
			break
		}
	}
	if closeErr := f.Close(); err == nil {
		err = closeErr
	}
	if err == nil {
		_ = os.Rename(name, filepath.Join(folder, "known_units"))
	}
}
