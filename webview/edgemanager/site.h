// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// site.h -- what stands between EdgeHTML's x-ms-webview element and our
// engine object. XAML hands its WebView a
// windowless host and takes a DirectComposition target back; the element
// of an HTML app (WWAHost: the phone's Microsoft account wizard is one) knows
// neither. It asks the control for an IComponentSite, connects a visual of
// its own device to it, and tells it the size and the focus. Microsoft's
// EdgeManager has an adapter for that (componentsiteadapter.cpp); this is ours:
// the element's site on one side, XAML's two host interfaces on the other, so
// that venetium.cc drives both kinds of host the same way.

#pragma once

#include <windows.h>
#include <unknwn.h>

namespace vw_site {

// The engine object behind the site. Called on the thread the element calls
// on, never under the site's lock.
struct Client {
  void* context;
  void (*size)(void* context, float width, float height);  // as the element says it
  void (*active)(void* context, bool active);
  void (*focus)(void* context);
  // The target the picture goes to, an IDCompositionTarget; null: it is gone.
  void (*target)(void* context, IUnknown* target);
};

class Adapter {
 public:
  virtual void AddRef() = 0;
  virtual void Release() = 0;
  // XAML's IWebPlatformWindowlessHost and ICoreWebViewFocusEvents, as
  // venetium.cc calls them. Not referenced: they live as long as the adapter.
  virtual IUnknown* windowless() = 0;
  virtual IUnknown* focus_events() = 0;
  // The element's IComponentSite ({F2A57AA9-...}), or E_NOINTERFACE.
  virtual HRESULT QueryComponent(REFIID iid, void** out) = 0;
  // How much larger than the engine's own units the element shows the picture.
  virtual void SetVisualScale(float scale) = 0;
  // A rectangle (left, top, width, height) of the element in the window's
  // pixels; the matrix is the element's. The element's thread only.
  virtual bool ToWindow(float rect[4]) = 0;
  // The engine object goes: no calls to the client from here on.
  virtual void Detach() = 0;

 protected:
  ~Adapter() = default;
};

// An adapter for the host of the control's initialization block, or null when
// it is not EdgeHTML's element. One reference.
Adapter* Create(IUnknown* host, const Client& client);

}  // namespace vw_site
