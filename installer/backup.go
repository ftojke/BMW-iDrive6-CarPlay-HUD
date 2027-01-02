// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"archive/zip"
	"bufio"
	"crypto/sha256"
	"errors"
	"fmt"
	"io"
	"os"
	"path"
	"path/filepath"
	"strings"
	"time"
)

const (
	systemRoot     = "/fs/sda0"
	connectionRoot = "/var/opt/conn"
	walkEnd        = "CPHUD_WALK_END"
)

type systemEntry struct {
	kind byte
	path string
	hash string
	size int64
}

func shellQuote(s string) string { return "'" + strings.ReplaceAll(s, "'", `'\''`) + "'" }

func validSystemPath(name string) bool {
	return !strings.ContainsAny(name, "\x00\r\n\t") && path.Clean(name) == name &&
		(name == systemRoot || strings.HasPrefix(name, systemRoot+"/") ||
			name == connectionRoot || strings.HasPrefix(name, connectionRoot+"/"))
}

func (e *engine) listSystem() ([]systemEntry, error) {
	e.report(5, "Listing system files")
	listing := &capture{limit: 32 << 20}
	_, err := e.hu.stream(renderWalker(shellQuote(systemRoot)+" "+shellQuote(connectionRoot), "''"), writer{listing})
	if err != nil {
		return nil, fmt.Errorf("Directory listing stream failed: %w", err)
	}
	if listing.excess {
		return nil, errors.New("Directory listing exceeds 32 MiB")
	}
	text := strings.TrimSpace(strings.ReplaceAll(listing.String(), "\r", ""))
	lines := strings.Split(text, "\n")
	if lines[len(lines)-1] != walkEnd {
		return nil, errors.New("Directory listing incomplete")
	}
	entries := make([]systemEntry, 0, len(lines)-1)
	seen := make(map[string]bool)
	for _, line := range lines[:len(lines)-1] {
		if len(line) < 3 || line[1] != ' ' || !strings.ContainsRune("FDLSXM", rune(line[0])) ||
			!validSystemPath(line[2:]) || seen[line[2:]] {
			return nil, errors.New("Invalid directory listing")
		}
		seen[line[2:]] = true
		entries = append(entries, systemEntry{kind: line[0], path: line[2:]})
	}
	return entries, nil
}

func (e *engine) readSystemFile(entry *systemEntry, copyTo io.Writer) error {
	h := sha256.New()
	var w io.Writer = h
	if copyTo != nil {
		w = io.MultiWriter(copyTo, h)
	}
	n, err := e.hu.stream("cat "+shellQuote(entry.path), w)
	if err != nil {
		var exit *remoteExitError
		if !errors.As(err, &exit) {
			return err
		}
		entry.kind = 'E'
		return nil
	}
	entry.hash = fmt.Sprintf("%x", h.Sum(nil))
	entry.size = n
	return nil
}

func (e *engine) fileProgress(entries []systemEntry, label string) func() {
	total, done, previous := 0, 0, 10
	for _, entry := range entries {
		if entry.kind == 'F' {
			total++
		}
	}
	e.report(previous, "Directory listing complete")
	return func() {
		done++
		percent := 10 + 85*done/total
		if percent > previous {
			e.report(percent, label)
			previous = percent
		}
	}
}

func (e *engine) saveSystemOutput(prefix, suffix string, write func(io.Writer) error) (string, error) {
	name := prefix + "-" + time.Now().Format("20060102-150405") + "-" + e.token[:8] + suffix
	localPath := filepath.Join(e.folder, name)
	f, err := os.OpenFile(localPath, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
	if err != nil {
		return "", err
	}
	complete := false
	defer func() {
		if !complete {
			f.Close()
			os.Remove(localPath)
		}
	}()
	if err = write(f); err != nil {
		return "", err
	}
	if err = f.Sync(); err != nil {
		return "", err
	}
	if err = f.Close(); err != nil {
		return "", err
	}
	complete = true
	return localPath, nil
}

// Wait for bytes before creating the entry so a failed cat with no output
// leaves only its E record. An E record also marks any partial entry unusable.
type backupFile struct {
	zip  *zip.Writer
	name string
	w    io.Writer
}

func (f *backupFile) Write(p []byte) (int, error) {
	if f.w == nil {
		w, err := f.zip.Create(f.name)
		if err != nil {
			return 0, err
		}
		f.w = w
	}
	return f.w.Write(p)
}

func (e *engine) backup() error {
	entries, err := e.listSystem()
	if err != nil {
		return err
	}
	advance := e.fileProgress(entries, "Backing up files")
	files, unreadable := 0, 0
	var bytes int64
	name, err := e.saveSystemOutput("System-Backup", ".zip", func(w io.Writer) error {
		z := zip.NewWriter(w)
		for i := range entries {
			entry := &entries[i]
			if entry.kind != 'F' {
				continue
			}
			file := backupFile{zip: z, name: "files" + entry.path}
			if err := e.readSystemFile(entry, &file); err != nil {
				return err
			}
			if entry.kind == 'E' {
				unreadable++
			} else {
				if file.w == nil {
					if _, err := file.Write(nil); err != nil {
						return err
					}
				}
				files++
				bytes += entry.size
			}
			advance()
		}
		if err := writeManifest(z, entries); err != nil {
			return err
		}
		return z.Close()
	})
	if err != nil {
		return err
	}
	e.report(100, fmt.Sprintf("%d files, %d bytes, %d unreadable.\n%s", files, bytes, unreadable, name))
	return nil
}

func writeManifest(z *zip.Writer, entries []systemEntry) error {
	w, err := z.Create("manifest.tsv")
	if err != nil {
		return err
	}
	out := bufio.NewWriter(w)
	for _, entry := range entries {
		if entry.kind == 'F' {
			_, err = fmt.Fprintf(out, "F\t%s\t%d\t%s\n", entry.hash, entry.size, entry.path)
		} else {
			_, err = fmt.Fprintf(out, "%c\t-\t-\t%s\n", entry.kind, entry.path)
		}
		if err != nil {
			return err
		}
	}
	return out.Flush()
}
