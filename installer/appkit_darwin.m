// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// AppKit glue only. Rules live in Go (uistate.go, ui_darwin.go).
#import <Cocoa/Cocoa.h>
#include "appkit_darwin.h"

static NSColor *rgbc(unsigned v) {
  return [NSColor colorWithSRGBRed:((v >> 16) & 255) / 255.0 green:((v >> 8) & 255) / 255.0 blue:(v & 255) / 255.0 alpha:1];
}

static NSString *ns(const char *s) { return s ? ([NSString stringWithUTF8String:s] ?: @"") : @""; }

static void onMain(void (^b)(void)) {
  if ([NSThread isMainThread]) b(); else dispatch_sync(dispatch_get_main_queue(), b);
}

// Flipped so layout uses the same top-left coordinates as the Windows UI.
@interface HUDView : NSView
@end
@implementation HUDView
- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)r {
  [rgbc(0xeff4fa) setFill]; NSRectFill(self.bounds);
  [rgbc(0x102540) setFill]; NSRectFill(NSMakeRect(0, 0, 672, 86));
  [rgbc(0x409cff) setFill]; NSRectFill(NSMakeRect(0, 0, 6, 86));
  [[NSColor whiteColor] setFill]; NSRectFill(NSMakeRect(22, 101, 628, 194));
  [rgbc(0xb9cce1) setFill];
  for (NSValue *v in @[[NSValue valueWithRect:NSMakeRect(33, 159, 203, 32)], [NSValue valueWithRect:NSMakeRect(245, 159, 76, 32)], [NSValue valueWithRect:NSMakeRect(331, 159, 308, 32)]]) {
    [rgbc(0xb9cce1) setFill]; NSRectFill(v.rectValue);
    [[NSColor whiteColor] setFill]; NSRectFill(NSInsetRect(v.rectValue, 1, 1));
  }
}
@end

// Windows draws a track plus a fill that only exists above 0%; AppKit's bar
// shows a sliver at rest, so draw it directly.
@interface HUDProgress : NSView
@property (nonatomic) double value;
@property (nonatomic, strong) NSColor *fill;
@end
@implementation HUDProgress
- (void)drawRect:(NSRect)r {
  [rgbc(0xd3deed) setFill]; NSRectFill(self.bounds);
  if (self.value > 0) { [self.fill setFill]; NSRectFill(NSMakeRect(0, 0, NSWidth(self.bounds) * self.value / 100.0, NSHeight(self.bounds))); }
}
@end

@interface HUDController : NSObject <NSWindowDelegate, NSApplicationDelegate, NSTextFieldDelegate>
@end

static NSWindow *win;
static NSTextField *hostF, *portF, *statusL;
static NSSecureTextField *passF;
static HUDProgress *bar;
static NSTextView *logV;
static NSMutableDictionary<NSNumber *, NSButton *> *btns;
static HUDController *ctl;

static NSTextField *label(NSView *p, NSString *s, NSRect r, CGFloat size, NSFontWeight w, NSColor *c, NSTextAlignment al) {
  NSTextField *t = [NSTextField labelWithString:s];
  t.frame = r; t.font = [NSFont systemFontOfSize:size weight:w]; t.textColor = c; t.alignment = al;
  [p addSubview:t];
  return t;
}

static NSTextField *field(NSView *p, NSTextField *t, NSRect r) {
  t.frame = r; t.font = [NSFont systemFontOfSize:15]; t.bezeled = NO; t.drawsBackground = NO; t.focusRingType = NSFocusRingTypeNone;
  t.delegate = ctl;
  [p addSubview:t];
  return t;
}

static NSBackingStoreType const store = NSBackingStoreBuffered;

@implementation HUDController
- (void)click:(NSButton *)b { goClick((int)b.tag); }
- (void)controlTextDidChange:(NSNotification *)n {
  if (n.object == hostF || n.object == portF) goFieldsChanged((char *)hostF.stringValue.UTF8String, (char *)portF.stringValue.UTF8String);
}
- (BOOL)windowShouldClose:(NSWindow *)w { return goShouldQuit() == 1; }
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)a { return goShouldQuit() == 1 ? NSTerminateNow : NSTerminateCancel; }
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)a { return YES; }
@end

static void menus(void) {
  NSMenu *bar0 = [NSMenu new];
  NSMenuItem *appItem = [NSMenuItem new]; [bar0 addItem:appItem];
  NSMenu *app = [NSMenu new];
  [app addItemWithTitle:@"Quit CarPlay HUD Installer" action:@selector(terminate:) keyEquivalent:@"q"];
  appItem.submenu = app;
  NSMenuItem *editItem = [NSMenuItem new]; [bar0 addItem:editItem];
  NSMenu *edit = [[NSMenu alloc] initWithTitle:@"Edit"];
  [edit addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
  [edit addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
  [edit addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
  [edit addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
  editItem.submenu = edit;
  NSApp.mainMenu = bar0;
}

void ak_run(const char *version) {
  @autoreleasepool {
    NSApplication *app = [NSApplication sharedApplication];
    app.activationPolicy = NSApplicationActivationPolicyRegular;
    app.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
    ctl = [HUDController new];
    app.delegate = ctl;
    menus();

    win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 672, 578) styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable backing:store defer:NO];
    win.title = @"CarPlay HUD  |  BMW NBT Evo Installer";
    win.delegate = ctl;
    win.releasedWhenClosed = NO;
    HUDView *v = [[HUDView alloc] initWithFrame:NSMakeRect(0, 0, 672, 578)];
    win.contentView = v;

    NSColor *ink = rgbc(0x14263c), *muted = rgbc(0x51667d), *pale = rgbc(0xbdd3ed);
    NSFontWeight semi = NSFontWeightSemibold;
    label(v, @"CarPlay HUD", NSMakeRect(32, 11, 400, 38), 28, semi, NSColor.whiteColor, NSTextAlignmentLeft);
    label(v, @"BMW   /   NBT Evo     •     iDrive 6", NSMakeRect(34, 50, 410, 21), 13, semi, pale, NSTextAlignmentLeft);
    label(v, ns(version), NSMakeRect(432, 19, 206, 24), 15, semi, NSColor.whiteColor, NSTextAlignmentRight);
    label(v, @"macOS installer", NSMakeRect(432, 45, 206, 20), 13, semi, pale, NSTextAlignmentRight);
    label(v, @"Head unit", NSMakeRect(34, 107, 210, 26), 18, semi, ink, NSTextAlignmentLeft);
    label(v, @"SSH  /  root", NSMakeRect(440, 108, 198, 24), 13, semi, muted, NSTextAlignmentRight);
    label(v, @"IPv4 address", NSMakeRect(34, 135, 180, 22), 13, semi, muted, NSTextAlignmentLeft);
    label(v, @"Port", NSMakeRect(246, 135, 80, 22), 13, semi, muted, NSTextAlignmentLeft);
    label(v, @"SSH password", NSMakeRect(332, 135, 180, 22), 13, semi, muted, NSTextAlignmentLeft);
    hostF = (NSTextField *)field(v, [NSTextField new], NSMakeRect(38, 165, 195, 22)); hostF.stringValue = @"169.254.199.119";
    portF = (NSTextField *)field(v, [NSTextField new], NSMakeRect(250, 165, 68, 22)); portF.stringValue = @"22";
    passF = (NSSecureTextField *)field(v, [NSSecureTextField new], NSMakeRect(336, 165, 300, 22));
    passF.automaticTextCompletionEnabled = NO;
    passF.contentType = NSTextContentTypeOneTimeCode;  // not a login field: suppress Passwords AutoFill
    label(v, @"Park the car and keep power stable. Disconnect CarPlay before making changes.", NSMakeRect(34, 198, 605, 24), 13, semi, muted, NSTextAlignmentLeft);
    label(v, @"Activity", NSMakeRect(34, 305, 140, 32), 18, semi, ink, NSTextAlignmentLeft);
    statusL = label(v, @"Ready", NSMakeRect(196, 307, 442, 27), 15, semi, muted, NSTextAlignmentRight);

    bar = [[HUDProgress alloc] initWithFrame:NSMakeRect(34, 342, 604, 5)];
    bar.fill = rgbc(0x51667d);
    [v addSubview:bar];

    NSScrollView *sc = [[NSScrollView alloc] initWithFrame:NSMakeRect(34, 359, 604, 162)];
    sc.hasVerticalScroller = YES; sc.borderType = NSLineBorder;
    logV = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 590, 162)];
    logV.editable = NO; logV.font = [NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightRegular];
    logV.textColor = ink; logV.backgroundColor = NSColor.whiteColor; logV.verticallyResizable = YES;
    logV.autoresizingMask = NSViewWidthSizable;
    logV.string = @"Connect the ENET cable and enter your SSH password.\nStart with Check version. Use Test in RAM before installing.\n";
    sc.documentView = logV;
    [v addSubview:sc];

    btns = [NSMutableDictionary new];
    struct { int id; const char *cap; NSRect r; } defs[] = {
      {11, "Check version", {34, 237, 116, 43}}, {12, "Download logs", {156, 237, 116, 43}},
      {17, "Test in RAM", {278, 237, 116, 43}}, {13, "Install / Update", {400, 237, 116, 43}},
      {14, "Uninstall", {522, 237, 116, 43}}, {15, "Open folder", {522, 531, 116, 30}},
      {16, "Licenses", {32, 531, 75, 30}},
    };
    for (int i = 0; i < 7; i++) {
      NSButton *b = [NSButton buttonWithTitle:ns(defs[i].cap) target:ctl action:@selector(click:)];
      b.frame = defs[i].r; b.tag = defs[i].id; b.bezelStyle = NSBezelStyleRounded;
      [v addSubview:b];
      btns[@(defs[i].id)] = b;
    }
    label(v, @"Backups and logs stay on this computer.", NSMakeRect(120, 532, 394, 28), 13, semi, muted, NSTextAlignmentCenter);

    [win center];
    [win makeKeyAndOrderFront:nil];
    [win makeFirstResponder:passF];
    [app activateIgnoringOtherApps:YES];
    [app run];
  }
}

void ak_post(int level, const char *msg) {
  char *copy = strdup(msg ? msg : "");
  dispatch_async(dispatch_get_main_queue(), ^{ goEvent(level, copy); free(copy); });
}

void ak_apply(const char *status, int tone, int progress, int busy, const char *append, int resetLog) {
  static unsigned const colors[] = {0x51667d, 0x075ec3, 0x06745a, 0xb43128};
  statusL.stringValue = ns(status);
  statusL.textColor = rgbc(colors[tone & 3]);
  bar.value = progress; bar.fill = rgbc(colors[tone & 3]); bar.needsDisplay = YES;
  for (NSNumber *k in btns) {
    int id = k.intValue;
    btns[k].enabled = !busy || id == 15 || id == 16;
  }
  if (resetLog) logV.string = @"";
  if (append && *append) {
    [logV.textStorage appendAttributedString:[[NSAttributedString alloc] initWithString:ns(append) attributes:@{NSFontAttributeName: logV.font, NSForegroundColorAttributeName: rgbc(0x14263c)}]];
    [logV scrollRangeToVisible:NSMakeRange(logV.string.length, 0)];
  }
}

void ak_clear_password(void) { onMain(^{ passF.stringValue = @""; }); }
void ak_focus_password(void) { onMain(^{ [win makeFirstResponder:passF]; }); }

void ak_fields(char **host, char **port, char **pass) {
  onMain(^{
    *host = strdup(hostF.stringValue.UTF8String);
    *port = strdup(portF.stringValue.UTF8String);
    *pass = strdup(passF.stringValue.UTF8String);
  });
}

static NSAlert *makeAlert(const char *msg) {
  [NSApplication sharedApplication];
  NSAlert *a = [NSAlert new];
  a.messageText = @"CarPlay HUD   |   NBT Evo";
  a.informativeText = ns(msg);
  return a;
}

int ak_confirm(const char *msg) {
  __block int yes = 0;
  onMain(^{
    NSAlert *a = makeAlert(msg);
    a.alertStyle = NSAlertStyleWarning;
    [a addButtonWithTitle:@"No"];   // first button is the default: refuse
    [a addButtonWithTitle:@"Yes"];
    yes = [a runModal] == NSAlertSecondButtonReturn;
  });
  return yes;
}

void ak_alert(const char *msg, int kind) {
  onMain(^{
    NSAlert *a = makeAlert(msg);
    a.alertStyle = kind == 2 ? NSAlertStyleCritical : kind == 1 ? NSAlertStyleWarning : NSAlertStyleInformational;
    [a addButtonWithTitle:@"OK"];
    [a runModal];
  });
}
