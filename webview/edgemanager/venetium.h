// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// venetium.h -- the WebView on Venetium's engine: our own control (the 46 slots XAML creates through
// CreateCoreWebViewControl) and our own engine object (the 59 slots of
// ICoreWebViewPrivate XAML gets from the control), over the engine's C
// boundary (engine/venetium_w10m/capi).
//
// One WebView per process runs on Venetium: the engine is one browser with
// one window. Further WebViews of the process go to EdgeHTML (the router).

#pragma once

#include <windows.h>
#include <unknwn.h>

struct VwHostedApp;

namespace vw_webview {

// Whether a Venetium WebView can be made in this process now: the engine
// loads, and no other WebView of the process has it.
bool Available();

// Whether an HTML app's web view (edgehtml.dll asks for it) may have Venetium:
// not when the app died twice in a row before a page came up in one
// (guard.h). Notes the attempt; the first page to complete takes it back.
bool HtmlHostAllowed();

// A control for XAML or for edgehtml.dll's x-ms-webview (the host's
// initialization block says which), as CreateCoreWebViewControl returns it. S_OK and a
// referenced control, or an error and nothing.
HRESULT CreateControl(REFIID riid, void** out);

// Whether the pages of the process's Venetium WebView are a site's own, which
// see what they see in the browser (venetium_w10m_webview_set_site_page), from
// the next document on. False when there is no engine that can be told.
bool SetSitePage(bool on, bool dark, int room_width, int room_height);

// The process is a hosted web app of webview/wwahost (hostedapp.h). False when
// the engine is not here or already runs.
bool SetHostedApp(const VwHostedApp* app);

}  // namespace vw_webview
