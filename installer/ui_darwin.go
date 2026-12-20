// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0

//go:build darwin && cgo

package main

/*
#cgo CFLAGS: -fobjc-arc
#cgo LDFLAGS: -framework Cocoa
#include <stdlib.h>
#include "appkit_darwin.h"
*/
import "C"

import (
	"net"
	"runtime"
	"strings"
	"unsafe"
)

// The Go side owns the rules; appkit_darwin.m only draws. Everything below
// except the worker goroutine runs on the main thread, so no locking.

func init() { runtime.LockOSThread() }

var mac = struct {
	model            *uiModel
	folder           string
	lastHost, lastPt string
}{model: newUIModel(), lastHost: "169.254.199.119", lastPt: "22"}

func cstr(s string) *C.char { return C.CString(strings.ReplaceAll(s, "\x00", "")) }

func alert(msg string, kind int) {
	p := cstr(msg)
	defer C.free(unsafe.Pointer(p))
	C.ak_alert(p, C.int(kind))
}

func render(reset bool, appended string) {
	m := mac.model
	st, ap := cstr(m.status), cstr(appended)
	defer C.free(unsafe.Pointer(st))
	defer C.free(unsafe.Pointer(ap))
	busy, r := 0, 0
	if m.busy {
		busy = 1
	}
	if reset {
		r = 1
	}
	C.ak_apply(st, C.int(m.tone), C.int(m.progress), C.int(busy), ap, C.int(r))
}

// Worker-side callbacks: safe from any goroutine.
func workerReport(level int, msg string) {
	p := cstr(msg)
	defer C.free(unsafe.Pointer(p))
	C.ak_post(C.int(level), p)
}

func workerConfirm(msg string) bool {
	p := cstr(msg)
	defer C.free(unsafe.Pointer(p))
	return C.ak_confirm(p) == 1
}

//export goEvent
func goEvent(level C.int, msg *C.char) {
	m := mac.model
	before := len(m.log)
	u := m.apply(int(level), C.GoString(msg))
	render(false, m.log[before:])
	if u.alert != "" {
		alert(u.alert, 2)
	}
}

//export goFieldsChanged
func goFieldsChanged(host, port *C.char) {
	h, p := C.GoString(host), C.GoString(port)
	if passwordShouldClear(mac.lastHost, mac.lastPt, h, p) {
		C.ak_clear_password()
	}
	mac.lastHost, mac.lastPt = h, p
}

//export goShouldQuit
func goShouldQuit() C.int {
	if canQuit(mac.model.busy) {
		C.ak_clear_password()
		return 1
	}
	alert("Operation in progress. Wait for the final status before closing.", 1)
	return 0
}

//export goClick
func goClick(id C.int) {
	switch int(id) {
	case 15:
		if mac.folder == "" {
			return
		}
		if err := openPath(mac.folder); err != nil {
			alert(mac.folder, 0)
		}
		return
	case 16:
		name, err := writeLicense(mac.folder)
		if err != nil {
			alert(err.Error(), 2)
			return
		}
		if err = openPath(name); err != nil {
			alert(name, 0)
		}
		return
	}
	action := uiActions[int(id)]
	if action == "" || mac.model.busy {
		return
	}
	var h, p, w *C.char
	C.ak_fields(&h, &p, &w)
	host, port, pass := C.GoString(h), C.GoString(p), C.GoString(w)
	C.free(unsafe.Pointer(h))
	C.free(unsafe.Pointer(p))
	C.free(unsafe.Pointer(w))
	endpoint, err := validateEndpoint(host, port, pass)
	if err != nil {
		if pass == "" && net.ParseIP(strings.TrimSpace(host)).To4() != nil {
			C.ak_focus_password()
		}
		alert(err.Error(), 1)
		return
	}
	// The secure field keeps the password for this endpoint until the user
	// clears it, changes the endpoint, or quits. It is never written to disk.
	mac.model.begin(uiButtons[int(id)])
	render(true, "")
	folder := mac.folder
	go runAction(action, endpoint, pass, folder, workerReport, workerConfirm)
}

func main() {
	var err error
	if mac.folder, err = privateFolder(); err != nil {
		alert("Cannot create a private backup folder: "+err.Error(), 2)
		return
	}
	v := cstr(version())
	defer C.free(unsafe.Pointer(v))
	C.ak_run(v)
}
