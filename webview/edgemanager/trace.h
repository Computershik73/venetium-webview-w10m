// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// trace.h -- a logging proxy for the private interfaces between XAML's
// WebView, EdgeManager and the engine, so that one run
// of an app on the phone shows every call in both directions: the slot, the
// arguments (strings read where they are strings), what came back.
//
// A proxy is { vtable of thunks, the real object, what interface it is }. The
// thunks (thunks_arm64.asm) call vw_trace_call before and vw_trace_return
// after forwarding to the real object. Interfaces handed out through a
// proxied QueryInterface, the engine interface XAML gets from the control,
// and the host interfaces in the control's initialization block are proxied
// too; others are logged and passed through.

#pragma once

#include <windows.h>
#include <unknwn.h>

namespace vw_trace {

// Opens the log (once). |dir| may be null: then VW_WEBVIEW_TRACE_DIR, else the
// app's LocalFolder. Returns false when there is nowhere to write.
bool Open(const wchar_t* dir);
bool IsOpen();

// One line: milliseconds since the log opened, thread id, the text.
void Line(const char* format, ...);

// A proxy for |real| as |iid|, or |real| itself when |iid| is not one the
// trace knows. Takes no reference: the proxy forwards AddRef/Release.
IUnknown* Wrap(IUnknown* real, REFIID iid);

// Whether the input is traced too (VW_WEBVIEW_TRACE_INPUT=1): the windows'
// messages (their procedures subclassed), Windows.UI's input sinks, dcomp's
// private visual calls and EdgeHTML's CreateControlInputEx, by patching
// those modules' tables (ARM64 offsets). Off by default.
bool InputTracing();

// A window's place: its rectangle on screen, client size, parent, whether
// it is visible, its styles. And the windows the trace has seen so far (the
// WebView's host window and its input window), all of them; with input
// tracing, their messages too.
void LogWindow(HWND window, const char* what);
void NoteWindow(HWND window, const char* what);
void LogWindows(const char* when);

// Logs who makes composition input sinks and who gives visuals objects
// through dcomp's private interface (ARM64 only; see trace.cc).
void HookInputSinks();

}  // namespace vw_trace
