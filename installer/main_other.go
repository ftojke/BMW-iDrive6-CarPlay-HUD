//go:build !windows && !(darwin && cgo)

package main

import (
	"fmt"
	"os"
)

func main() { fmt.Fprintln(os.Stderr, "unsupported platform"); os.Exit(1) }
