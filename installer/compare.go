// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"archive/zip"
	"bufio"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
)

func (e *engine) latestSystemManifest() (map[string]systemEntry, error) {
	files, err := os.ReadDir(e.folder)
	if err != nil {
		return nil, err
	}
	for i := len(files) - 1; i >= 0; i-- {
		f := files[i]
		name := f.Name()
		if f.Type().IsRegular() && strings.HasPrefix(name, "System-Backup-") && strings.HasSuffix(name, ".zip") {
			return readSystemManifest(filepath.Join(e.folder, name))
		}
	}
	return nil, errors.New("No system backup found. Run Back up system first.")
}

func readSystemManifest(name string) (map[string]systemEntry, error) {
	z, err := zip.OpenReader(name)
	if err != nil {
		if z != nil {
			z.Close()
		}
		return nil, fmt.Errorf("Cannot open system backup: %w", err)
	}
	defer z.Close()
	var manifest *zip.File
	for _, f := range z.File {
		if f.Name == "manifest.tsv" {
			if manifest != nil {
				return nil, errors.New("System backup has multiple manifests")
			}
			manifest = f
		}
	}
	if manifest == nil {
		return nil, errors.New("System backup has no manifest")
	}
	r, err := manifest.Open()
	if err != nil {
		return nil, fmt.Errorf("Cannot read backup manifest: %w", err)
	}
	defer r.Close()
	entries := make(map[string]systemEntry)
	s := bufio.NewScanner(r)
	for line := 1; s.Scan(); line++ {
		entry, valid := parseManifestLine(s.Text())
		if _, exists := entries[entry.path]; !valid || exists {
			return nil, fmt.Errorf("Invalid backup manifest at line %d", line)
		}
		entries[entry.path] = entry
	}
	if err := s.Err(); err != nil {
		return nil, fmt.Errorf("Cannot read backup manifest: %w", err)
	}
	return entries, nil
}

func parseManifestLine(line string) (systemEntry, bool) {
	fields := strings.Split(line, "\t")
	if len(fields) != 4 || len(fields[0]) != 1 || !strings.Contains("FDLSXME", fields[0]) || !validSystemPath(fields[3]) {
		return systemEntry{}, false
	}
	entry := systemEntry{kind: fields[0][0], path: fields[3]}
	if entry.kind != 'F' {
		return entry, fields[1] == "-" && fields[2] == "-"
	}
	hash, err := hex.DecodeString(fields[1])
	if err != nil || len(hash) != 32 || strings.Trim(fields[2], "0123456789") != "" {
		return systemEntry{}, false
	}
	entry.hash = strings.ToLower(fields[1])
	entry.size, err = strconv.ParseInt(fields[2], 10, 64)
	return entry, err == nil
}

func (e *engine) compare() error {
	baseline, err := e.latestSystemManifest()
	if err != nil {
		return err
	}
	entries, err := e.listSystem()
	if err != nil {
		return err
	}
	advance := e.fileProgress(entries, "Comparing files")
	unchanged, changed, added := 0, 0, 0
	differences := make(map[string]string)
	for _, entry := range entries {
		if entry.kind == 'F' {
			if err := e.readSystemFile(&entry, nil); err != nil {
				return err
			}
			advance()
		}
		old, found := baseline[entry.path]
		switch {
		case !found:
			added++
			differences[entry.path] = "Added"
		case old != entry:
			changed++
			differences[entry.path] = "Changed"
		default:
			unchanged++
		}
		delete(baseline, entry.path)
	}
	for name := range baseline {
		differences[name] = "Removed"
	}
	name, err := e.saveSystemOutput("Compare", ".txt", func(w io.Writer) error {
		paths := make([]string, 0, len(differences))
		for name := range differences {
			paths = append(paths, name)
		}
		sort.Strings(paths)
		out := bufio.NewWriter(w)
		for _, name := range paths {
			if _, err := fmt.Fprintln(out, differences[name]+"\t"+name); err != nil {
				return err
			}
		}
		return out.Flush()
	})
	if err != nil {
		return err
	}
	e.report(100, fmt.Sprintf("%d unchanged, %d changed, %d added, %d removed.\n%s", unchanged, changed, added, len(baseline), name))
	return nil
}
