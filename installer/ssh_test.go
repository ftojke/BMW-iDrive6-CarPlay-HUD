package main

import (
	"bytes"
	"crypto/ed25519"
	"crypto/rand"
	"errors"
	"golang.org/x/crypto/ssh"
	"io"
	"net"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"testing"
	"time"
)

const streamBlocks = 513

var streamBlock = bytes.Repeat([]byte{0, 10, 13, 0xff}, 16<<10)

type deadlineRecorder struct {
	net.Conn
	mu      sync.Mutex
	updates int
	last    time.Time
}

func (c *deadlineRecorder) SetDeadline(d time.Time) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if !d.IsZero() && time.Until(d) > 59*time.Second && time.Until(d) <= 60*time.Second {
		c.updates++
	}
	c.last = d
	return c.Conn.SetDeadline(d)
}

// Only in the test binary. The loopback server understands fixed requests,
// never executes a shell and has no filesystem access.
func localSSH(t *testing.T, fake ...*fakeUnit) (string, string) {
	t.Helper()
	_, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	key, err := ssh.NewSignerFromKey(priv)
	if err != nil {
		t.Fatal(err)
	}
	cfg := &ssh.ServerConfig{PasswordCallback: func(c ssh.ConnMetadata, p []byte) (*ssh.Permissions, error) {
		if c.User() == "root" && string(p) == "fixture" {
			return nil, nil
		}
		return nil, errors.New("denied")
	}}
	cfg.AddHostKey(key)
	l, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { l.Close() })
	go func() {
		c, err := l.Accept()
		if err != nil {
			return
		}
		defer c.Close()
		c.SetDeadline(time.Now().Add(20 * time.Second))
		srv, chs, reqs, err := ssh.NewServerConn(c, cfg)
		if err != nil {
			return
		}
		defer srv.Close()
		go ssh.DiscardRequests(reqs)
		var staged []byte
		for ch := range chs {
			channel, in, err := ch.Accept()
			if err != nil {
				return
			}
			r := <-in
			if r == nil || r.Type != "exec" {
				return
			}
			var x struct{ Command string }
			if ssh.Unmarshal(r.Payload, &x) != nil {
				return
			}
			r.Reply(true, nil)
			status := uint32(0)
			switch {
			case len(fake) > 0:
				var input []byte
				if strings.HasPrefix(x.Command, "umask 077;") {
					input, _ = io.ReadAll(channel)
				}
				output, xerr := fake[0].run(x.Command, input)
				if xerr != nil {
					status = 1
					channel.Stderr().Write([]byte(xerr.Error()))
				}
				if len(output) > 0 {
					channel.Write(output)
				}
			case strings.HasPrefix(x.Command, "umask 077;"):
				staged, _ = io.ReadAll(channel)
			case strings.HasPrefix(x.Command, "cat '/dev/shmem/cphud_test."):
				channel.Write(staged)
			case x.Command == "/bin/uname -a":
				channel.Write([]byte("QNX hu-omap 6.5.0\n"))
			case x.Command == "mount":
				channel.Write([]byte("disk on /fs/sda0 type qnx6\n"))
			case x.Command == "cat '/dev/shmem/cphud.log'":
				channel.Write([]byte("test\n"))
			case x.Command == "stream fixture":
				for i := 0; i < streamBlocks; i++ {
					if _, err := channel.Write(streamBlock); err != nil {
						break
					}
				}
			default:
				status = 1
				channel.Stderr().Write([]byte("test failure"))
			}
			channel.SendRequest("exit-status", false, ssh.Marshal(struct{ Code uint32 }{status}))
			channel.Close()
		}
	}()
	return l.Addr().String(), ssh.FingerprintSHA256(key.PublicKey())
}

func TestSSHStreamLarge(t *testing.T) {
	addr, key := localSSH(t)
	c, err := connect(addr, "fixture", t.TempDir(), func(s string) bool { return strings.Contains(s, key) })
	if err != nil {
		t.Fatal(err)
	}
	defer c.close()
	socket := &deadlineRecorder{Conn: c.socket}
	c.socket = socket
	var out bytes.Buffer
	n, err := c.stream("stream fixture", &out)
	want := streamBlocks * len(streamBlock)
	if err != nil || n != int64(want) || out.Len() != want {
		t.Fatalf("stream delivered %d bytes, buffered %d, want %d: %v", n, out.Len(), want, err)
	}
	for i := 0; i < want; i += len(streamBlock) {
		if !bytes.Equal(out.Bytes()[i:i+len(streamBlock)], streamBlock) {
			t.Fatalf("wrong content at byte %d", i)
		}
	}
	if socket.updates < 2 || !socket.last.IsZero() {
		t.Fatalf("idle deadline updated %d times, final deadline %v", socket.updates, socket.last)
	}
}

func TestSSHStreamExitStderr(t *testing.T) {
	addr, key := localSSH(t)
	c, err := connect(addr, "fixture", t.TempDir(), func(s string) bool { return strings.Contains(s, key) })
	if err != nil {
		t.Fatal(err)
	}
	defer c.close()
	n, err := c.stream("expected failure", io.Discard)
	if n != 0 || err == nil || !strings.Contains(err.Error(), "test failure") {
		t.Fatalf("stream exit = (%d, %v), want zero bytes and test failure from stderr", n, err)
	}
}
func TestSSHLoopback(t *testing.T) {
	addr, key := localSSH(t)
	c, err := connect(addr, "fixture", t.TempDir(), func(s string) bool { return strings.Contains(s, key) })
	if err != nil {
		t.Fatal(err)
	}
	defer c.close()
	e := engine{token: "test", hu: c, folder: t.TempDir(), report: func(int, string) {}}
	if err = e.send("data", bytes.Repeat([]byte{0, 10, 13, 0xff}, 600000)); err != nil {
		t.Fatal(err)
	}
	if _, err = e.text("expected failure"); err == nil || !strings.Contains(err.Error(), "test failure") {
		t.Fatal(err)
	}
	e.stage = nil
	if err = e.start("logs"); err != nil {
		t.Fatal(err)
	}
}
func TestSSHWorkflow(t *testing.T) {
	u := unit(t)
	if len(u.data[driver]) == 0 {
		t.Skip("optional local driver capture missing")
	}
	addr, key := localSSH(t, u)
	c, err := connect(addr, "fixture", t.TempDir(), func(s string) bool { return strings.Contains(s, key) })
	if err != nil {
		t.Fatal(err)
	}
	defer c.close()
	for _, a := range []string{"ram", "install", "check", "install", "uninstall"} {
		e := trial(t, u)
		e.hu = c
		if err = e.start(a); err != nil {
			t.Fatal(a, err)
		}
	}
}
func TestRejectHostKey(t *testing.T) {
	addr, _ := localSSH(t)
	if _, err := connect(addr, "fixture", t.TempDir(), func(string) bool { return false }); err == nil {
		t.Fatal("untrusted key accepted")
	}
}
func TestRejectPassword(t *testing.T) {
	addr, _ := localSSH(t)
	if _, err := connect(addr, "incorrect", t.TempDir(), func(string) bool { return true }); err == nil {
		t.Fatal("invalid credentials accepted")
	}
}

func TestKnownUnitsFirstConnection(t *testing.T) {
	folder := t.TempDir()
	addr, fp := localSSH(t)
	prompts := 0
	_ = perform("logs", addr, "fixture", folder, func(int, string) {}, func(s string) bool {
		prompts++
		if !strings.Contains(s, fp) || strings.Contains(s, "for this connection") {
			t.Errorf("unexpected prompt: %s", s)
		}
		return true
	})
	if prompts != 1 {
		t.Fatalf("prompts = %d, want 1", prompts)
	}
	data, err := os.ReadFile(filepath.Join(folder, "known_units"))
	if err != nil || string(data) != addr+"\tssh-ed25519\t"+fp+"\n" {
		t.Fatalf("known units = %q, %v", data, err)
	}
}

func TestKnownUnitsCases(t *testing.T) {
	for _, tc := range []struct {
		name       string
		contents   func(string, string) string
		password   string
		accept     bool
		wantPrompt bool
		changed    bool
		saved      bool
	}{
		{"matching", func(a, f string) string { return a + "\tssh-ed25519\t" + f + "\n" }, "fixture", false, false, false, true},
		{"changed accepted", func(a, f string) string {
			return a + "\tssh-ed25519\tSHA256:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n"
		}, "fixture", true, true, true, true},
		{"changed declined", func(a, f string) string {
			return a + "\tssh-ed25519\tSHA256:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n"
		}, "fixture", false, true, true, false},
		{"failed login", func(a, f string) string { return "" }, "wrong", true, true, false, false},
		{"malformed", func(a, f string) string { return a + "\tssh-ed25519\tbad\n" }, "fixture", true, true, false, true},
		{"oversized", func(a, f string) string { return a + "\tssh-ed25519\t" + f + "\n" + strings.Repeat("x", 64<<10) }, "fixture", true, true, false, false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			folder := t.TempDir()
			addr, fp := localSSH(t)
			path := filepath.Join(folder, "known_units")
			original := tc.contents(addr, fp)
			if original != "" {
				if err := os.WriteFile(path, []byte(original), 0600); err != nil {
					t.Fatal(err)
				}
			}
			prompts := 0
			err := perform("logs", addr, tc.password, folder, func(int, string) {}, func(s string) bool {
				prompts++
				if tc.changed && (!strings.Contains(strings.ToLower(s), "changed") || !strings.Contains(s, "SHA256:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA") || !strings.Contains(s, fp)) {
					t.Errorf("missing changed warning: %s", s)
				}
				return tc.accept
			})
			if (prompts > 0) != tc.wantPrompt {
				t.Errorf("prompts = %d", prompts)
			}
			if (tc.name == "changed declined" || tc.name == "failed login") && err == nil {
				t.Error("expected connection failure")
			}
			data, readErr := os.ReadFile(path)
			if tc.saved && (readErr != nil || string(data) != addr+"\tssh-ed25519\t"+fp+"\n") {
				t.Errorf("saved = %q, %v", data, readErr)
			}
			if !tc.saved && string(data) != original {
				t.Errorf("changed file: %q", data)
			}
		})
	}
}

func TestKnownUnitsPreservesOtherEndpoints(t *testing.T) {
	folder := t.TempDir()
	addr, fp := localSSH(t)
	path := filepath.Join(folder, "known_units")
	other := "127.0.0.1:1234\tssh-ed25519\tSHA256:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n"
	if err := os.WriteFile(path, []byte(other), 0600); err != nil {
		t.Fatal(err)
	}
	_ = perform("logs", addr, "fixture", folder, func(int, string) {}, func(string) bool { return true })
	data, err := os.ReadFile(path)
	if err != nil || !strings.Contains(string(data), other) || !strings.Contains(string(data), addr+"\tssh-ed25519\t"+fp+"\n") {
		t.Fatalf("saved = %q, %v", data, err)
	}
	if runtime.GOOS != "windows" {
		info, err := os.Stat(path)
		if err != nil || info.Mode().Perm() != 0600 {
			t.Fatalf("mode = %v, %v", info, err)
		}
	}
}

func TestKnownUnitsSaveFailure(t *testing.T) {
	folder := t.TempDir()
	addr, _ := localSSH(t)
	if err := os.Mkdir(filepath.Join(folder, "known_units"), 0700); err != nil {
		t.Fatal(err)
	}
	err := perform("logs", addr, "fixture", folder, func(int, string) {}, func(string) bool { return true })
	if err != nil {
		t.Fatalf("save failure affected connection: %v", err)
	}
}

func TestKnownUnitsRepeatConnection(t *testing.T) {
	_, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	signer, err := ssh.NewSignerFromKey(priv)
	if err != nil {
		t.Fatal(err)
	}
	cfg := &ssh.ServerConfig{PasswordCallback: func(_ ssh.ConnMetadata, p []byte) (*ssh.Permissions, error) {
		if string(p) == "fixture" {
			return nil, nil
		}
		return nil, errors.New("denied")
	}}
	cfg.AddHostKey(signer)
	listener, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	go func() {
		for i := 0; i < 2; i++ {
			c, e := listener.Accept()
			if e != nil {
				return
			}
			go func() {
				defer c.Close()
				s, ch, req, e := ssh.NewServerConn(c, cfg)
				if e != nil {
					return
				}
				defer s.Close()
				go ssh.DiscardRequests(req)
				for channel := range ch {
					channel.Reject(ssh.UnknownChannelType, "unused")
				}
			}()
		}
	}()
	folder := t.TempDir()
	prompts := 0
	for i := 0; i < 2; i++ {
		c, err := connect(listener.Addr().String(), "fixture", folder, func(string) bool { prompts++; return true })
		if err != nil {
			t.Fatal(err)
		}
		c.close()
	}
	if prompts != 1 {
		t.Fatalf("prompts = %d, want 1", prompts)
	}
}
