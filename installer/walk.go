// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	_ "embed"
	"strings"
)

//go:embed guard/walk.sh
var walkScript string

func renderWalker(roots, exclude string) string {
	return strings.NewReplacer("@ROOTS@", roots, "@EXCLUDE@", exclude).Replace(walkScript)
}
