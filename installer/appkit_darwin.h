// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef APPKIT_DARWIN_H
#define APPKIT_DARWIN_H

// Native shell for the macOS installer. All UI work happens on the main
// thread. Functions marked "any thread" hop to it themselves.

// Called by the shell, implemented in Go (ui_darwin.go). Main thread.
void goClick(int id);
void goFieldsChanged(char *host, char *port);
void goEvent(int level, char *msg);
int goShouldQuit(void);
// The caller frees the caption with free().
char *goButtonCaption(int id);
int goControlEnabled(int id, int busy);

// Build the window and run NSApp. Blocks until the app quits. Main thread.
void ak_run(const char *version);
// Queue a worker event for goEvent on the main queue. Any thread.
void ak_post(int level, const char *msg);
// Update status, progress, controls, diagnostics visibility and log. Main thread.
void ak_apply(const char *status, int tone, int progress, int busy, int diagnostics, const char *append, int resetLog);
void ak_clear_password(void);
void ak_focus_password(void);
// Copies of the field contents; caller frees each with free(). Main thread.
void ak_fields(char **host, char **port, char **pass);
// Modal Yes/No sheet, default button is No. Returns 1 for Yes. Any thread.
int ak_confirm(const char *msg);
// OK-only alert. kind: 0 info, 1 warning, 2 critical. Any thread.
void ak_alert(const char *msg, int kind);

#endif
