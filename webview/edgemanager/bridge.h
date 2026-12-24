// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// bridge.h -- the WebView's AddWebAllowedObject on Venetium: the app's
// Windows Runtime objects in a page's JavaScript, as EdgeHTML's Chakra
// projected them. EdgeHTML did that inside its
// script engine; V8 knows nothing of WinRT, so the page gets a script of
// ours (bridge_js.cc) that builds the objects and calls here, synchronously,
// through the engine (venetium_w10m_webview_events.bridge_call). This side
// reads the types from the .winmd files and calls their methods by their
// slots (winrt_meta.h); results of asynchronous operations and events go
// back to the page as messages (venetium_w10m_webview_bridge_post).

#pragma once

#include <windows.h>
#include <inspectable.h>

#include <stdint.h>

#include <string>

namespace vw_bridge {

// How a message reaches a page (the engine's venetium_w10m_webview_bridge_post).
void SetPost(void (*post)(int32_t realm, const char* message, uint32_t size));

// The XAML thread: the WebView's AddWebAllowedObject(name, object). The
// object is there for every document that starts from now on and may have
// it (an ms-local-stream:, ms-appx-web: or string page, or an https one the
// app's manifest lists among its content URIs).
void AddObject(const std::wstring& name, IInspectable* object);

// The engine's bridge_call (the renderer's thread).
void Call(int32_t realm,
          const char* request,
          uint32_t size,
          void (*answer)(void* context, const char* text, uint32_t size),
          void* context);

// Whether the web view is an HTML app's: then every page of it gets the
// functions of EdgeHTML's that Chromium has not (Extras), as the app's own
// pages (ms-local-stream:, ms-appx-web:) do everywhere.
void SetHtmlHost(bool html);

// The page's side, a function(host, realm) (bridge_js.cc), and what goes
// before it: setImmediate and its like, which the Microsoft account's pages
// talk to the phone through.
const char* Script();
const char* Extras();

}  // namespace vw_bridge
