// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// hostedapp.h -- what the router does for the host of hosted web apps
// (webview/wwahost): the app's window is one WebView, and the engine behind it
// is the app's own. The host takes the engine's events the router has no use
// for (dialogs, file choosers, full screen, windows), sees every navigation
// with its tab, and speaks with the pages' script itself. Everything else --
// size, touch, the keyboard, the picture -- stays the router's.
//
// VwSetHostedApp is an export of EdgeManager.dll, found by name. To be called
// before the process's first WebView is made; what it points to is kept.

#pragma once

#include <windows.h>

#include "../../engine/venetium_w10m/capi/venetium_w10m_capi.h"

struct VwHostedApp {
  uint32_t size;  // sizeof(VwHostedApp)
  // tab_state is called after the router's own. Engine threads.
  const venetium_w10m_events* events;
  // A request for a tab's main frame, before it is made; 0 stops it.
  int32_t (*navigation_starting)(int32_t tab, const char* url, int32_t redirect);
  void (*dom_content_loaded)(int32_t tab, const char* url);
  void (*navigation_completed)(int32_t tab, const char* url, int32_t success, int32_t status);
  // In place of the bridge to the app's WinRT objects (venetium_w10m_webview_events).
  void (*bridge_call)(int32_t realm, const char* request, uint32_t size,
                      void (*answer)(void* context, const char* text, uint32_t size), void* context);
};

using VwSetHostedAppFn = BOOL(STDAPICALLTYPE*)(const VwHostedApp* app);
