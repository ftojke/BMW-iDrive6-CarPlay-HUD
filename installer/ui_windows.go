// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
package main

import (
	"fmt"
	"net"
	"os"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"syscall"
	"time"
	"unsafe"

	"golang.org/x/sys/windows"
)

var (
	user   = windows.NewLazySystemDLL("user32.dll")
	gdi    = windows.NewLazySystemDLL("gdi32.dll")
	kernel = windows.NewLazySystemDLL("kernel32.dll")
	shell  = windows.NewLazySystemDLL("shell32.dll")
)

func call(d *windows.LazyDLL, name string, args ...uintptr) uintptr {
	v, _, _ := d.NewProc(name).Call(args...)
	return v
}
func u(name string, args ...uintptr) uintptr { return call(user, name, args...) }
func g(name string, args ...uintptr) uintptr { return call(gdi, name, args...) }
func ptr[T any](v *T) uintptr                { return uintptr(unsafe.Pointer(v)) }
func str(s string) *uint16 {
	p, _ := windows.UTF16PtrFromString(strings.ReplaceAll(s, "\x00", ""))
	return p
}
func rgb(c uintptr) uintptr { return c>>16 | c&0xff00 | (c&255)<<16 }
func text(h uintptr) string {
	b := make([]uint16, u("GetWindowTextLengthW", h)+1)
	u("GetWindowTextW", h, ptr(&b[0]), uintptr(len(b)))
	return syscall.UTF16ToString(b)
}
func setText(h uintptr, s string) { p := str(s); u("SetWindowTextW", h, ptr(p)); runtime.KeepAlive(p) }

type rect struct{ left, top, right, bottom int32 }
type point struct{ x, y int32 }
type message struct {
	hwnd uintptr
	msg  uint32
	w, l uintptr
	time uint32
	pt   point
	priv uint32
}
type windowClass struct {
	size, style                              uint32
	proc                                     uintptr
	extra, wextra                            int32
	instance, icon, cursor, background, menu uintptr
	name                                     *uint16
	small                                    uintptr
}
type paint struct {
	dc           uintptr
	erase        int32
	box          rect
	restore, inc int32
	reserved     [32]byte
}
type uiEvent struct {
	level   int
	message string
	reply   chan bool
}

var events = make(chan uiEvent, 128)

const (
	uiMessage  = 0x8001
	eventTimer = 0x4350
	navy       = 0x102540
	ink        = 0x14263c
	muted      = 0x51667d
	blue       = 0x075ec3
	paper      = 0xffffff
	sky        = 0xeff4fa
)

type installerUI struct {
	h, diag, instance, host, port, pass, history uintptr
	regular, medium, small, title, section, mono uintptr
	controls                                     map[int]uintptr
	dpi                                          int
	busy                                         bool
	progress                                     int
	status, folder, historyText                  string
	color                                        uintptr
}

var win installerUI

func px(n int) int32          { return int32((n*win.dpi + 48) / 96) }
func box(x, y, w, h int) rect { return rect{px(x), px(y), px(x + w), px(y + h)} }
func fill(dc uintptr, r rect, col uintptr) {
	b := g("CreateSolidBrush", rgb(col))
	u("FillRect", dc, ptr(&r), b)
	g("DeleteObject", b)
}
func label(dc uintptr, s string, r rect, font, color, flags uintptr) {
	p := str(s)
	old := g("SelectObject", dc, font)
	g("SetBkMode", dc, 1)
	g("SetTextColor", dc, rgb(color))
	u("DrawTextW", dc, ptr(p), ^uintptr(0), ptr(&r), flags|0x800)
	g("SelectObject", dc, old)
	runtime.KeepAlive(p)
}
func font(name string, size, weight int) uintptr {
	p := str(name)
	h := g("CreateFontW", uintptr(-px(size)), 0, 0, 0, uintptr(weight), 0, 0, 0, 1, 0, 0, 5, 0, ptr(p))
	runtime.KeepAlive(p)
	return h
}
func popup(s string, flags uintptr) uintptr {
	p, t := str(s), str("CarPlay HUD   |   NBT Evo")
	v := u("MessageBoxW", win.h, ptr(p), ptr(t), flags)
	runtime.KeepAlive(p)
	runtime.KeepAlive(t)
	return v
}
func post(e uiEvent)         { events <- e; u("PostMessageW", win.h, uiMessage, 0, 0) }
func report(n int, s string) { post(uiEvent{n, s, nil}) }
func ask(s string) bool      { c := make(chan bool, 1); post(uiEvent{-2, s, c}); return <-c }

func privateFolder() (string, error) {
	base, err := os.UserCacheDir()
	if err != nil {
		return "", err
	}
	path := filepath.Join(base, "CarPlay HUD", "Installer")
	if err = os.MkdirAll(path, 0700); err != nil {
		return "", err
	}
	user, err := windows.GetCurrentProcessToken().GetTokenUser()
	if err != nil {
		return "", err
	}
	sd, err := windows.SecurityDescriptorFromString("D:P(A;OICI;FA;;;" + user.User.Sid.String() + ")")
	if err != nil {
		return "", err
	}
	acl, _, err := sd.DACL()
	if err != nil {
		return "", err
	}
	if err = windows.SetNamedSecurityInfo(path, windows.SE_FILE_OBJECT, windows.DACL_SECURITY_INFORMATION|windows.PROTECTED_DACL_SECURITY_INFORMATION, nil, nil, acl, nil); err != nil {
		return "", err
	}
	return path, nil
}

// Record stage names before dispatch to the UI. Keep network addresses,
// configuration, paths, remote stderr and credentials out of the log.
func runAction(action, addr, password, folder string, confirm func(string) bool) {
	var last int
	f, logErr := os.CreateTemp(folder, "Activity-"+action+"-*.log")
	if logErr == nil {
		defer f.Close()
	} else {
		report(-1, "Local activity log unavailable.")
	}
	logStage := func(s string) {
		if f != nil {
			fmt.Fprintln(f, time.Now().Format(time.RFC3339Nano), action, s)
		}
	}
	progress := func(n int, s string) {
		if n >= 0 {
			last = n
		}
		stage := s
		switch n {
		case 4:
			stage = "Connecting"
		case 26:
			stage = "Installed state checked"
		case 36:
			stage = "Backup saved"
		case 100:
			if action == "logs" {
				stage = "Logs saved"
			} else if action == "waze-stop" {
				stage = "Waze recorder stopped"
			}
		}
		logStage(fmt.Sprintf("%d %s", n, stage))
		report(n, s)
	}
	err := perform(action, addr, password, folder, progress, confirm)
	if err != nil {
		logStage(fmt.Sprintf("Stopped at %d", last))
		report(-4, err.Error())
		return
	}
	if last == 0 {
		logStage("Cancelled")
	} else {
		logStage("Complete")
	}
	report(-3, "")
}

func perform(action, addr, password, folder string, report func(int, string), ask func(string) bool) error {
	report(4, "Connecting to "+addr)
	client, err := connect(addr, password, ask)
	if err != nil {
		return err
	}
	defer client.close()
	e := engine{hu: client, folder: folder, report: report, ask: ask}
	return e.start(action)
}

var actions = map[int]string{11: "check", 12: "logs", 13: "install", 14: "uninstall", 17: "ram", 18: "waze-start", 19: "waze-stop", 21: "rg-start", 22: "rg-stop"}
var buttons = map[int]string{11: "Check version", 12: "Download logs", 13: "Install / Update", 14: "Uninstall", 15: "Open folder", 16: "Licenses", 17: "Test in RAM", 18: "Start recording", 19: "Stop && download ZIP", 21: "Start recording", 22: "Stop && download ZIP", 23: "Additional diagnostics"}

func (w *installerUI) busyState(b bool) {
	w.busy = b
	enabled := uintptr(1)
	if b {
		enabled = 0
	}
	for id, h := range w.controls {
		if id <= 3 || id == 23 || actions[id] != "" {
			u("EnableWindow", h, enabled)
		}
	}
	u("InvalidateRect", w.h, 0, 0)
}
func (w *installerUI) click(id int) {
	if id == 23 && !w.busy {
		var r rect
		u("GetWindowRect", w.h, ptr(&r))
		var d rect
		u("GetWindowRect", w.diag, ptr(&d))
		u("SetWindowPos", w.diag, 0, uintptr((r.left+r.right-d.right+d.left)/2), uintptr((r.top+r.bottom-d.bottom+d.top)/2), 0, 0, 1|4)
		u("EnableWindow", w.h, 0)
		u("ShowWindow", w.diag, 5)
		u("SetFocus", w.controls[18])
		return
	}
	if id == 15 {
		if w.folder == "" {
			return
		}
		p := str(w.folder)
		if call(shell, "ShellExecuteW", w.h, 0, ptr(p), 0, 0, 1) <= 32 {
			popup(w.folder, 0x40)
		}
		runtime.KeepAlive(p)
		return
	}
	if id == 16 {
		name := filepath.Join(w.folder, "LICENSE.txt")
		if err := os.WriteFile(name, payload("LICENSE.txt"), 0600); err != nil {
			popup(err.Error(), 0x10)
			return
		}
		p := str(name)
		call(shell, "ShellExecuteW", w.h, 0, ptr(p), 0, 0, 1)
		runtime.KeepAlive(p)
		return
	}
	action := actions[id]
	if action == "" || w.busy {
		return
	}
	ip := strings.TrimSpace(text(w.host))
	port, err := strconv.Atoi(text(w.port))
	if err != nil || port < 1 || port > 65535 || net.ParseIP(ip).To4() == nil {
		popup("Enter the IPv4 address and a port from 1 to 65535.", 0x30)
		return
	}
	pass := text(w.pass)
	if pass == "" {
		u("SetFocus", w.pass)
		popup("Enter the head unit SSH password.", 0x30)
		return
	}
	// The masked edit control retains the password for this endpoint until
	// the user clears it, changes the endpoint, or closes the window.
	w.status = buttons[id]
	w.color = blue
	w.progress = 0
	w.historyText = ""
	setText(w.history, "")
	w.busyState(true)
	endpoint := net.JoinHostPort(ip, strconv.Itoa(port))
	folder := w.folder
	go runAction(action, endpoint, pass, folder, ask)
}

// A wake-up is a hint. A delayed or lost window message must never strand
// the last events or leave the buttons disabled after the worker returned.
func (w *installerUI) drainEvents() {
	for {
		select {
		case e := <-events:
			w.receive(e)
		default:
			return
		}
	}
}
func (w *installerUI) receive(e uiEvent) {
	if e.reply != nil {
		e.reply <- (popup(e.message, 0x134) == 6)
		return
	}
	if e.level >= 0 {
		w.progress = e.level
	}
	if e.level == -3 || e.level == -4 {
		w.busyState(false)
		w.status = "Complete"
		w.color = 0x06745a
		if w.progress == 0 {
			w.status = "Cancelled"
			w.color = muted
		}
		if e.level == -4 {
			w.status = "Stopped"
			w.color = 0xb43128
		}
	}
	if e.message != "" {
		w.historyText += strings.ReplaceAll(strings.ReplaceAll(e.message, "\r", ""), "\n", "\r\n") + "\r\n"
		setText(w.history, w.historyText)
		u("SendMessageW", w.history, 0xb1, ^uintptr(0), ^uintptr(0))
		u("SendMessageW", w.history, 0x115, 7, 0)
	}
	u("InvalidateRect", w.h, 0, 0)
	if e.level == -4 {
		popup(e.message, 0x10)
	}
}
func (w *installerUI) child(id int, class, value string, style, ex uintptr, x, y, width, height int, f uintptr) uintptr {
	c, p := str(class), str(value)
	parent := w.h
	if diagnosticButton(id) {
		parent = w.diag
	}
	h := u("CreateWindowExW", ex, ptr(c), ptr(p), 0x50010000|style, uintptr(px(x)), uintptr(px(y)), uintptr(px(width)), uintptr(px(height)), parent, uintptr(id), w.instance, 0)
	runtime.KeepAlive(c)
	runtime.KeepAlive(p)
	if h == 0 {
		panic("Could not create " + class)
	}
	u("SendMessageW", h, 0x30, f, 1)
	w.controls[id] = h
	return h
}
func (w *installerUI) initControls() {
	w.controls = make(map[int]uintptr)
	w.regular = font("Segoe UI", 15, 400)
	w.medium = font("Segoe UI", 15, 600)
	w.small = font("Segoe UI", 13, 600)
	w.section = font("Segoe UI", 18, 600)
	w.title = font("Segoe UI", 28, 600)
	w.mono = font("Consolas", 14, 400)
	w.host = w.child(1, "EDIT", "169.254.199.119", 0x80, 0x200, 34, 160, 201, 30, w.regular)
	w.port = w.child(2, "EDIT", "22", 0x2080, 0x200, 246, 160, 74, 30, w.regular)
	w.pass = w.child(3, "EDIT", "", 0xa0, 0x200, 332, 160, 306, 30, w.regular)
	for _, h := range []uintptr{w.host, w.port, w.pass} {
		u("SendMessageW", h, 0xd3, 3, 0x50005)
	}
	for j, i := range []int{11, 12, 17, 13, 14} {
		w.child(i, "BUTTON", buttons[i], 0, 0, 34+j*122, 226, 116, 34, w.small)
	}
	w.child(23, "BUTTON", buttons[23], 0, 0, 456, 268, 182, 34, w.small)
	w.child(18, "BUTTON", buttons[18], 0, 0, 298, 88, 140, 34, w.small)
	w.child(19, "BUTTON", buttons[19], 0, 0, 444, 88, 182, 34, w.small)
	w.child(21, "BUTTON", buttons[21], 0, 0, 298, 153, 140, 34, w.small)
	w.child(22, "BUTTON", buttons[22], 0, 0, 444, 153, 182, 34, w.small)
	w.history = w.child(20, "EDIT", "", 0x200000|0x800|0x40|4, 0, 42, 380, 589, 133, w.mono)
	w.child(15, "BUTTON", buttons[15], 0, 0, 522, 531, 116, 30, w.small)
	w.child(16, "BUTTON", buttons[16], 0, 0, 32, 531, 75, 30, w.small)
	w.historyText = "Connect the ENET cable and enter your SSH password.\r\nStart with Check version. Use Test in RAM before installing.\r\n"
	setText(w.history, w.historyText)
	u("SetFocus", w.pass)
}
func (w *installerUI) draw(dc uintptr) {
	fill(dc, box(0, 0, 672, 578), sky)
	fill(dc, box(0, 0, 672, 86), navy)
	fill(dc, box(0, 0, 6, 86), 0x409cff)
	label(dc, "CarPlay HUD", box(32, 11, 400, 38), w.title, paper, 36)
	label(dc, "BMW   /   NBT Evo     •     iDrive 6", box(34, 50, 410, 21), w.small, 0xbdd3ed, 36)
	label(dc, version(), box(432, 19, 206, 24), w.medium, paper, 38)
	label(dc, "Windows installer", box(432, 45, 206, 20), w.small, 0xbdd3ed, 38)
	fill(dc, box(22, 101, 628, 210), paper)
	label(dc, "Head unit", box(34, 107, 210, 26), w.section, ink, 36)
	label(dc, "SSH  /  root", box(440, 108, 198, 24), w.small, muted, 38)
	for _, a := range []struct {
		x int
		s string
	}{{34, "IPv4 address"}, {246, "Port"}, {332, "SSH password"}} {
		label(dc, a.s, box(a.x, 135, 180, 22), w.small, muted, 36)
	}
	for _, field := range []rect{box(33, 159, 203, 32), box(245, 159, 76, 32), box(331, 159, 308, 32)} {
		fill(dc, field, 0xb9cce1)
	}
	label(dc, "Park and keep power stable. Disconnect CarPlay for installation or removal.", box(34, 196, 605, 24), w.small, muted, 36)
	label(dc, "Record a route or capture Waze banners", box(34, 268, 404, 34), w.small, muted, 36)
	label(dc, "Activity", box(34, 315, 140, 32), w.section, ink, 36)
	label(dc, w.status, box(196, 317, 442, 27), w.medium, w.color, 38)
	fill(dc, box(34, 352, 604, 5), 0xd3deed)
	if w.progress > 0 {
		fill(dc, box(34, 352, w.progress*604/100, 5), w.color)
	}
	fill(dc, box(34, 369, 604, 152), paper)
	label(dc, "Backups and logs stay on this computer.", box(120, 532, 394, 28), w.small, muted, 36)
}
func diagnosticButton(id int) bool { return id == 18 || id == 19 || id == 21 || id == 22 }

func drawDiagnostics(dc uintptr) {
	fill(dc, box(0, 0, 648, 246), sky)
	fill(dc, box(0, 0, 648, 60), navy)
	label(dc, "Additional diagnostics", box(22, 10, 604, 40), win.section, paper, 36)
	for i, name := range []string{"Waze", "Apple Maps / Google Maps"} {
		y := 76 + 65*i
		fill(dc, box(12, y, 624, 58), paper)
		label(dc, name, box(24, y+5, 264, 25), win.medium, ink, 36)
		label(dc, []string{"Up to 60 banner images", "Up to 1 MiB in RAM"}[i], box(24, y+29, 264, 22), win.small, muted, 36)
	}
	label(dc, "Use one recorder at a time. Download while parked before powering off.", box(22, 205, 604, 32), win.small, ink, 36)
}

func wndproc(h uintptr, msg uint32, a, b uintptr) uintptr {
	if h == win.diag && h != 0 {
		switch msg {
		case 0x10, 0x111:
			id := int(a & 0xffff)
			if msg == 0x111 && (a>>16 != 0 || (!diagnosticButton(id) && id != 2)) {
				return 0
			}
			u("EnableWindow", win.h, 1)
			u("ShowWindow", h, 0)
			u("SetActiveWindow", win.h)
			u("SetFocus", win.controls[23])
			if msg == 0x111 && diagnosticButton(id) {
				win.click(id)
			}
			return 0
		case 0xf:
			var ps paint
			dc := u("BeginPaint", h, ptr(&ps))
			drawDiagnostics(dc)
			u("EndPaint", h, ptr(&ps))
			return 0
		case 2:
			return 0
		}
	}
	switch msg {
	case 0x111:
		// EN_CHANGE on either endpoint field. Do not send a retained
		// password to a different host or port.
		if a>>16 == 0x300 && win.pass != 0 && (b == win.host || b == win.port) {
			setText(win.pass, "")
		}
		if a>>16 == 0 {
			win.click(int(a & 0xffff))
		}
		return 0
	case 0x138, 0x133:
		g("SetTextColor", a, rgb(ink))
		g("SetBkColor", a, rgb(paper))
		return g("GetStockObject", 0)
	case 0xf:
		var ps paint
		dc := u("BeginPaint", h, ptr(&ps))
		win.draw(dc)
		u("EndPaint", h, ptr(&ps))
		return 0
	case 0x14:
		return 1
	case uiMessage:
		win.drainEvents()
		return 0
	case 0x113: // WM_TIMER
		if a == eventTimer {
			win.drainEvents()
			return 0
		}
	case 0x10:
		if win.busy {
			popup("Operation in progress. Wait for the final status before closing.", 0x30)
			return 0
		}
		setText(win.pass, "")
	case 2:
		u("PostQuitMessage", 0)
		return 0
	}
	return u("DefWindowProcW", h, uintptr(msg), a, b)
}
func createWindow() error {
	u("SetProcessDPIAware")
	win.dpi = int(u("GetDpiForSystem"))
	if win.dpi == 0 {
		win.dpi = 96
	}
	if height := int(u("GetSystemMetrics", 1)); height > 0 && height*96 < win.dpi*680 {
		win.dpi = height * 96 / 680
	}
	win.instance = call(kernel, "GetModuleHandleW", 0)
	win.status = "Ready"
	win.color = muted
	name := str("CarPlayHUDWin")
	wc := windowClass{instance: win.instance, proc: syscall.NewCallback(wndproc), cursor: u("LoadCursorW", 0, 32512), name: name}
	wc.size = uint32(unsafe.Sizeof(wc))
	if u("RegisterClassExW", ptr(&wc)) == 0 {
		return fmt.Errorf("Window registration failed")
	}
	r := box(0, 0, 672, 578)
	const style = 0x02ca0000
	u("AdjustWindowRect", ptr(&r), style, 0)
	width, height := uintptr(r.right-r.left), uintptr(r.bottom-r.top)
	title := str("CarPlay HUD  |  BMW NBT Evo Installer")
	win.h = u("CreateWindowExW", 0, ptr(name), ptr(title), style, (u("GetSystemMetrics", 0)-width)/2, (u("GetSystemMetrics", 1)-height)/2, width, height, 0, 0, win.instance, 0)
	runtime.KeepAlive(name)
	runtime.KeepAlive(title)
	if win.h == 0 {
		return fmt.Errorf("Window creation failed")
	}
	dr := box(0, 0, 648, 246)
	const diagStyle = 0x02c80000
	u("AdjustWindowRect", ptr(&dr), diagStyle, 0)
	diagTitle := str("Additional diagnostics")
	win.diag = u("CreateWindowExW", 0, ptr(name), ptr(diagTitle), diagStyle, 0, 0, uintptr(dr.right-dr.left), uintptr(dr.bottom-dr.top), win.h, 0, win.instance, 0)
	runtime.KeepAlive(name)
	runtime.KeepAlive(diagTitle)
	if win.diag == 0 {
		return fmt.Errorf("Cannot create diagnostics window")
	}
	win.initControls()
	if u("SetTimer", win.h, eventTimer, 200, 0) == 0 {
		return fmt.Errorf("Cannot initialize the progress timer")
	}
	return nil
}
func main() {
	runtime.LockOSThread()
	var err error
	if win.folder, err = privateFolder(); err != nil {
		popup("Cannot create a private backup folder: "+err.Error(), 0x10)
		return
	}
	if err = createWindow(); err != nil {
		popup(err.Error(), 0x10)
		return
	}
	u("ShowWindow", win.h, 5)
	u("UpdateWindow", win.h)
	var msg message
	for int32(u("GetMessageW", ptr(&msg), 0, 0, 0)) > 0 {
		target := win.h
		if u("IsWindowVisible", win.diag) != 0 {
			target = win.diag
		}
		if u("IsDialogMessageW", target, ptr(&msg)) == 0 {
			u("TranslateMessage", ptr(&msg))
			u("DispatchMessageW", ptr(&msg))
		}
	}
}
