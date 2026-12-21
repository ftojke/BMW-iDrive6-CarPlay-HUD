package main

import (
	"image"
	"image/png"
	"net"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"
	"unsafe"
)

func TestWindow(t *testing.T) {
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	if err := createWindow(); err != nil {
		t.Fatal(err)
	}
	defer u("DestroyWindow", win.h)
	if text(win.host) != "169.254.199.119" || text(win.port) != "22" || len(win.controls) != 4+len(uiButtons) {
		t.Fatal("missing controls")
	}
	if u("GetWindowLongW", win.pass, 0xfffffff0)&0x20 == 0 {
		t.Fatal("password not masked")
	}
	win.busyState(true)
	for id := range uiActions {
		if u("IsWindowEnabled", win.controls[id]) != 0 {
			t.Fatal("enabled action while busy")
		}
	}
	win.busyState(false)
	for id, caption := range uiButtons {
		h := win.controls[id]
		if text(h) != caption || u("IsWindowEnabled", h) == 0 {
			t.Errorf("missing or disabled button %q", caption)
		}
		if style := u("GetWindowLongW", h, 0xfffffff0); style&0xf != 0 || style&0x10000000 == 0 {
			t.Errorf("expected visible native push button %q, style %#x", caption, style)
		}
	}
	var bounds [4]rect
	for i, id := range []int{11, 24, 25, 23} {
		h := win.controls[id]
		if u("GetParent", h) != win.h {
			t.Fatalf("button %d is missing from the main window", id)
		}
		u("GetWindowRect", h, ptr(&bounds[i]))
	}
	actions, backup, compare, diagnostics := bounds[0], bounds[1], bounds[2], bounds[3]
	if actions.bottom > backup.top || backup.top != compare.top || backup.right > compare.left || compare.bottom > diagnostics.top {
		t.Fatalf("backup and compare buttons are outside their row: %+v %+v", backup, compare)
	}
	checkWindowRendering(t, win.h, 672, 622)
	if u("IsWindowVisible", win.diag) != 0 {
		t.Fatal("diagnostics visible on startup")
	}
	win.click(23)
	if u("IsWindowVisible", win.diag) == 0 || u("IsWindowEnabled", win.h) != 0 {
		t.Fatal("diagnostics did not open")
	}
	checkWindowRendering(t, win.diag, 648, 246)
	u("SendMessageW", win.diag, 0x10, 0, 0)
	if u("IsWindowVisible", win.diag) != 0 || u("IsWindowEnabled", win.h) == 0 {
		t.Fatal("diagnostics did not close")
	}
	// Run on the window's owning OS thread, not a subtest goroutine.
	testMissedWakeups(t)
	testWindowRAM(t)
	testPasswordSession(t)
}

func testPasswordSession(t *testing.T) {
	t.Helper()
	if text(win.pass) != "" {
		t.Fatal("expected empty password at startup")
	}
	u := unit(t)
	if len(u.data[driver]) == 0 {
		t.Skip("requires local driver capture")
	}
	endpoint, key := localSSH(t, u)
	host, port, err := net.SplitHostPort(endpoint)
	if err != nil {
		t.Fatal(err)
	}
	win.folder = t.TempDir()
	setText(win.host, host)
	setText(win.port, port)
	setText(win.pass, "fixture")
	win.click(11)
	// Exercise the actual Check version button with a loopback server.
	// Answer only this test server's fingerprint in the test process.
	timeout := time.After(8 * time.Second)
	for win.busy {
		select {
		case e := <-events:
			if e.reply != nil {
				e.reply <- strings.Contains(e.message, key)
				continue
			}
			if e.level == -4 {
				t.Fatal(e.message)
			}
			win.receive(e)
		case <-timeout:
			t.Fatal("Check version did not finish")
		}
	}
	if win.status != "Complete" || text(win.pass) != "fixture" {
		t.Fatal("password was lost between actions")
	}
	setText(win.host, "127.0.0.2")
	if text(win.pass) != "" {
		t.Fatal("password retained on host change")
	}
	setText(win.pass, "fixture")
	setText(win.port, "2222")
	if text(win.pass) != "" {
		t.Fatal("password retained on port change")
	}
	files, err := os.ReadDir(win.folder)
	if err != nil || len(files) != 1 || !strings.HasPrefix(files[0].Name(), "Activity-check-") {
		t.Fatal("unexpected local files")
	}
	b, err := os.ReadFile(filepath.Join(win.folder, files[0].Name()))
	if err != nil || strings.Contains(string(b), "fixture") {
		t.Fatal("invalid activity log")
	}
}

func pumpUntilIdle(t *testing.T, timerOnly bool) {
	t.Helper()
	end := time.Now().Add(10 * time.Second)
	for win.busy && time.Now().Before(end) {
		var msg message
		if u("PeekMessageW", ptr(&msg), 0, 0, 0, 1) == 0 {
			time.Sleep(time.Millisecond * 5)
			continue
		}
		if timerOnly && msg.msg == uiMessage {
			continue
		}
		if u("IsDialogMessageW", win.h, ptr(&msg)) == 0 {
			u("TranslateMessage", ptr(&msg))
			u("DispatchMessageW", ptr(&msg))
		}
	}
	if win.busy || win.status != "Complete" || win.progress != 100 || u("IsWindowEnabled", win.controls[17]) == 0 {
		t.Fatalf("missing terminal state: %s, busy=%v, progress=%d, %q", win.status, win.busy, win.progress, text(win.history))
	}
}

func testMissedWakeups(t *testing.T) {
	win.busyState(true)
	win.historyText = ""
	win.receive(uiEvent{62, "Verifying RAM copy of VERSION", nil})
	report(68, "Running staged self-tests")
	report(100, "RAM self-tests passed")
	report(-3, "")
	pumpUntilIdle(t, true)
	if !strings.Contains(text(win.history), "RAM self-tests passed") {
		t.Fatal("activity missing result")
	}
}
func testWindowRAM(t *testing.T) {
	unit := unit(t)
	if len(unit.data[driver]) == 0 {
		t.Skip("requires local driver capture")
	}
	folder := t.TempDir()
	addr, key := localSSH(t, unit)
	win.busyState(true)
	win.historyText = ""
	win.progress = 0
	go runAction("ram", addr, "fixture", folder, report, func(s string) bool {
		return strings.Contains(s, key) || strings.Contains(s, "Test the package in RAM?")
	})
	pumpUntilIdle(t, false)
	paths, _ := filepath.Glob(filepath.Join(folder, "Activity-ram-*.log"))
	if len(paths) != 1 {
		t.Fatal("missing worker log")
	}
	b, err := os.ReadFile(paths[0])
	if err != nil {
		t.Fatal(err)
	}
	for _, s := range []string{"Verifying RAM copy of VERSION", "Verifying RAM copy of configuration", "Running staged self-tests", "Removing temporary RAM files", "RAM self-tests passed. Read-only verified."} {
		if !strings.Contains(string(b), s) || !strings.Contains(text(win.history), s) {
			t.Errorf("missing %s", s)
		}
	}
	if !strings.Contains(string(b), "ram Complete") || strings.Contains(string(b), "fixture") || strings.Contains(string(b), addr) {
		t.Fatal("invalid worker log")
	}
}

func checkWindowRendering(t *testing.T, parent uintptr, w, hgt int) {
	dc := u("GetDC", parent)
	defer u("ReleaseDC", parent, dc)
	mem := g("CreateCompatibleDC", dc)
	defer g("DeleteDC", mem)
	width, height := int(px(w)), int(px(hgt))
	header := [11]int32{40, int32(width), -int32(height), 1 | 32<<16}
	var bits unsafe.Pointer
	bmp := g("CreateDIBSection", dc, ptr(&header), 0, ptr(&bits), 0, 0)
	if bmp == 0 {
		t.Fatal("DIB creation failed")
	}
	defer g("DeleteObject", bmp)
	old := g("SelectObject", mem, bmp)
	defer g("SelectObject", mem, old)
	if parent == win.diag {
		drawDiagnostics(mem)
	} else {
		win.draw(mem)
	}
	for _, h := range win.controls {
		if u("GetParent", h) != parent {
			continue
		}
		var r rect
		u("GetWindowRect", h, ptr(&r))
		u("MapWindowPoints", 0, parent, ptr(&r), 2)
		g("SaveDC", mem)
		g("SetViewportOrgEx", mem, uintptr(r.left), uintptr(r.top), 0)
		// WM_PRINT asks Windows to paint the actual control, including its caption.
		u("SendMessageW", h, 0x317, mem, 14)
		g("RestoreDC", mem, ^uintptr(0))
	}
	g("GdiFlush")
	b := unsafe.Slice((*byte)(bits), width*height*4)
	img := image.NewRGBA(image.Rect(0, 0, width, height))
	for i := 0; i < len(b); i += 4 {
		img.Pix[i], img.Pix[i+1], img.Pix[i+2], img.Pix[i+3] = b[i+2], b[i+1], b[i], 255
	}
	for id, caption := range uiButtons {
		if u("GetParent", win.controls[id]) != parent {
			continue
		}
		var r rect
		u("GetWindowRect", win.controls[id], ptr(&r))
		u("MapWindowPoints", 0, parent, ptr(&r), 2)
		// A blank rectangle with a contrasting frame must fail this check.
		pad := px(5)
		lo, hi := 255, 0
		for y := r.top + pad; y < r.bottom-pad; y++ {
			for x := r.left + pad; x < r.right-pad; x++ {
				v := int(img.RGBAAt(int(x), int(y)).G)
				if v < lo {
					lo = v
				}
				if v > hi {
					hi = v
				}
			}
		}
		if hi-lo < 75 {
			t.Errorf("no visible caption on %q (contrast %d)", caption, hi-lo)
		}
	}
	if path := os.Getenv("HUD_TEST_PREVIEW"); path != "" {
		if parent == win.diag {
			path = path + ".diagnostics.png"
		}
		f, err := os.Create(path)
		if err != nil {
			t.Fatal(err)
		}
		defer f.Close()
		if err = png.Encode(f, img); err != nil {
			t.Fatal(err)
		}
	}
}
