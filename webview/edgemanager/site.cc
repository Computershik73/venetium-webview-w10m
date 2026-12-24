// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// site.cc -- see site.h. The interfaces, their slots and what each answers
// are those of 15254's EdgeManager.dll (its adapter's vtables) and of the
// calls edgehtml.dll's CWebViewElement makes.

#include "site.h"

#include <windows.h>
#include <dcomp.h>
#include <eventtoken.h>
#include <inspectable.h>
#include <roerrorapi.h>
#include <wrl/client.h>

#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <utility>
#include <vector>

#include "slots.h"
#include "trace.h"

namespace vw_site {
namespace {

using Microsoft::WRL::ComPtr;
using vw_trace::Line;

constexpr GUID kIidComponentSite = {0xF2A57AA9, 0x917A, 0x48D5, {0x8E, 0x22, 0x84, 0x1E, 0x6D, 0xAE, 0x34, 0x7A}};
constexpr GUID kIidView = {0xB66132C2, 0xCABE, 0x4DD6, {0x99, 0x36, 0xF3, 0x8C, 0xCF, 0xDA, 0x52, 0x88}};
constexpr GUID kIidFocus = {0xB00AE9E1, 0xED35, 0x4CF7, {0xA5, 0xE6, 0xAC, 0x79, 0x31, 0x03, 0xF5, 0x61}};
constexpr GUID kIidFocusRequest = {0x1F56B25C, 0x43B1, 0x4596, {0xAC, 0xA3, 0x5B, 0xBE, 0x38, 0x81, 0x4B, 0xD9}};
constexpr GUID kIidFocusArgs = {0xB357B2A5, 0x6263, 0x424C, {0x92, 0xA0, 0x00, 0x00, 0x96, 0x6A, 0xF0, 0x2F}};
constexpr GUID kIidWindowless = {0xE9842243, 0xDE3C, 0x455F, {0xBB, 0xF9, 0x3B, 0xB3, 0x4F, 0x1D, 0xF0, 0x01}};
constexpr GUID kIidFocusEvents = {0x03FB4737, 0x9F76, 0x4B1B, {0xA2, 0x88, 0xA4, 0xBE, 0x9C, 0xD1, 0x64, 0x9C}};
// The element's own site host, from the initialization block's host.
constexpr GUID kIidSiteHost = {0x6A7A1970, 0xF4D0, 0x42CE, {0xB7, 0x59, 0xBA, 0x93, 0x7B, 0x39, 0xF2, 0x2B}};
// An input source's window (slot 6).
constexpr GUID kIidInputWindow = {0xB8A2ACD7, 0xA0F0, 0x40EE, {0x8E, 0xE7, 0xC8, 0x2F, 0x59, 0xCC, 0x5C, 0xD4}};
// DirectComposition's private device interface (shared visuals: slots 27, 28)
// and the visual interface EdgeHTML asks of what it is given.
constexpr GUID kIidDevicePartner = {0xD14B6158, 0xC3FA, 0x4BCE, {0x9C, 0x1F, 0xB6, 0x1D, 0x86, 0x65, 0xEA, 0xB0}};
constexpr GUID kIidVisualPartner = {0x117E202D, 0xA859, 0x4C89, {0x87, 0x3B, 0xC2, 0xAA, 0x56, 0x67, 0x88, 0xE3}};
constexpr GUID kIidVisual2 = {0xE8DE1639, 0x4331, 0x4B26, {0xBC, 0x5F, 0x6A, 0x32, 0x1D, 0x34, 0x7A, 0x85}};
constexpr GUID kIidDevice1 = {0xC37EA93A, 0xE7AA, 0x450D, {0xB1, 0x6F, 0x97, 0x46, 0xCB, 0x04, 0x07, 0xF3}};
constexpr GUID kIidDevice2 = {0x75F6468D, 0x1B8E, 0x447C, {0x9B, 0xC6, 0x75, 0xFE, 0xA8, 0x0B, 0x5B, 0x25}};
constexpr GUID kIidTarget = {0xEACDD04C, 0x117E, 0x4E17, {0x88, 0xF4, 0xD1, 0xB1, 0x2B, 0x0E, 0x3D, 0x89}};

struct Rect {  // Windows.Foundation.Rect
  float x, y, width, height;
};

void LogUnknown(const char* what, REFIID iid) {
  wchar_t text[64] = {};
  StringFromGUID2(iid, text, 64);
  Line("site: %s: QI %ls: no", what, text);
}

// dcomp.dll's DCompositionCreateTargetForHandle: exported by number only.
HRESULT TargetForHandle(HANDLE handle, IUnknown** target) {
  using Fn = HRESULT(WINAPI*)(HANDLE, IUnknown**);
  static Fn fn = []() -> Fn {
    HMODULE dcomp = LoadLibraryExW(L"dcomp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return dcomp ? reinterpret_cast<Fn>(GetProcAddress(dcomp, MAKEINTRESOURCEA(1038))) : nullptr;
  }();
  return fn ? fn(handle, target) : HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
}

// --- small objects handed to EdgeHTML -----------------------------------------

// An IInspectable-based object of one interface with its own reference count.
// No virtual functions but the slots: the derived object's follow at 6.
class Small {
 public:
  Small(const GUID& iid, void (*destroy)(Small*)) : iid_(iid), destroy_(destroy) {}
  virtual HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) {
    if (!out) return E_POINTER;
    if (IsEqualGUID(iid, IID_IUnknown) || IsEqualGUID(iid, IID_IInspectable) || IsEqualGUID(iid, iid_)) {
      *out = this;
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  virtual ULONG STDMETHODCALLTYPE AddRef() { return InterlockedIncrement(&refs_); }
  virtual ULONG STDMETHODCALLTYPE Release() {
    ULONG n = InterlockedDecrement(&refs_);
    if (!n) destroy_(this);
    return n;
  }
  virtual HRESULT STDMETHODCALLTYPE GetIids(ULONG* count, IID** iids) {
    if (count) *count = 0;
    if (iids) *iids = nullptr;
    return S_OK;
  }
  virtual HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING* name) {
    if (name) *name = nullptr;
    return E_NOTIMPL;
  }
  virtual HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel* level) {
    if (level) *level = BaseTrust;
    return E_NOTIMPL;
  }

 private:
  volatile LONG refs_ = 1;
  const GUID iid_;
  void (*const destroy_)(Small*);
};

// What NavigateFocus takes: why the focus comes, and from where.
class FocusRequest : public Small {
 public:
  FocusRequest(int reason, Rect from)
      : Small(kIidFocusRequest, [](Small* s) { delete static_cast<FocusRequest*>(s); }), reason_(reason), from_(from) {}
  virtual HRESULT STDMETHODCALLTYPE GetReason(int* reason) {
    if (!reason) return E_POINTER;
    *reason = reason_;
    return S_OK;
  }
  virtual HRESULT STDMETHODCALLTYPE GetFrom(Rect* from) {
    if (!from) return E_POINTER;
    *from = from_;
    return S_OK;
  }

 private:
  const int reason_;
  const Rect from_;
};

// The arguments of "the web view took the focus".
class FocusArgs : public Small {
 public:
  explicit FocusArgs(bool value)
      : Small(kIidFocusArgs, [](Small* s) { delete static_cast<FocusArgs*>(s); }), value_(value) {}
  virtual HRESULT STDMETHODCALLTYPE GetValue(boolean* value) {
    if (!value) return E_POINTER;
    *value = value_ ? 1 : 0;
    return S_OK;
  }

 private:
  const bool value_;
};

// --- the adapter ----------------------------------------------------------------

class Site;

// One interface of the adapter; its IUnknown is the adapter's.
class Face {
 public:
  explicit Face(Site* site) : site_(site) {}
  virtual HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out);
  virtual ULONG STDMETHODCALLTYPE AddRef();
  virtual ULONG STDMETHODCALLTYPE Release();

 protected:
  Site* const site_;
};

class InspectableFace : public Face {
 public:
  using Face::Face;
  virtual HRESULT STDMETHODCALLTYPE GetIids(ULONG* count, IID** iids);
  virtual HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING* name) {
    if (name) *name = nullptr;
    return E_NOTIMPL;
  }
  virtual HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel* level) {
    if (level) *level = BaseTrust;
    return E_NOTIMPL;
  }
};

HRESULT Unsupported(const char* what, int slot) {
  Line("site: %s slot %d is not supported", what, slot);
  return E_NOTIMPL;
}

// The arguments are left as they are: what a refused call's out parameters
// hold is the caller's.
#define VW_UNSUPPORTED(what, n) \
  virtual HRESULT STDMETHODCALLTYPE U##n() { return Unsupported(what, n); }

// {F2A57AA9}: IComponentSite.
class ComponentSiteFace : public InspectableFace {
 public:
  using InspectableFace::InspectableFace;
  virtual HRESULT STDMETHODCALLTYPE Close();                                          // 6
  VW_UNSUPPORTED("IComponentSite", 7)
  virtual HRESULT STDMETHODCALLTYPE ConnectVisual(IUnknown* device, IUnknown** out);  // 8
  virtual HRESULT STDMETHODCALLTYPE DisconnectVisual();                               // 9
  virtual HRESULT STDMETHODCALLTYPE GetComponent(IInspectable** out);                 // 10
  virtual HRESULT STDMETHODCALLTYPE GetId(GUID* id) {                                 // 11
    if (!id) return E_POINTER;
    *id = GUID{};
    return S_OK;
  }
  virtual HRESULT STDMETHODCALLTYPE AddEvent(IUnknown*, EventRegistrationToken* token) {  // 12
    if (!token) return E_POINTER;
    token->value = 0xFFFFFFFF;
    return S_OK;
  }
  virtual HRESULT STDMETHODCALLTYPE RemoveEvent(EventRegistrationToken) { return S_OK; }  // 13
  VW_UNSUPPORTED("IComponentSite", 14)
};

// {B66132C2}: the view's size, activity and focus.
class ViewFace : public InspectableFace {
 public:
  using InspectableFace::InspectableFace;
  VW_UNSUPPORTED("the view's", 6)
  VW_UNSUPPORTED("the view's", 7)
  VW_UNSUPPORTED("the view's", 8)
  virtual HRESULT STDMETHODCALLTYPE SetBounds(float x, float y, float width, float height);  // 9
  VW_UNSUPPORTED("the view's", 10)
  virtual HRESULT STDMETHODCALLTYPE SetActive(boolean active);  // 11
  VW_UNSUPPORTED("the view's", 12)
  VW_UNSUPPORTED("the view's", 13)
  VW_UNSUPPORTED("the view's", 14)
  VW_UNSUPPORTED("the view's", 15)
  VW_UNSUPPORTED("the view's", 16)
  VW_UNSUPPORTED("the view's", 17)
  VW_UNSUPPORTED("the view's", 18)
  VW_UNSUPPORTED("the view's", 19)
  VW_UNSUPPORTED("the view's", 20)
  VW_UNSUPPORTED("the view's", 21)
  VW_UNSUPPORTED("the view's", 22)
  VW_UNSUPPORTED("the view's", 23)
  virtual HRESULT STDMETHODCALLTYPE AddGotFocus(IUnknown* handler, EventRegistrationToken* token);  // 24
  virtual HRESULT STDMETHODCALLTYPE RemoveGotFocus(EventRegistrationToken token);                   // 25
  // Three more events, none of which we raise.
  virtual HRESULT STDMETHODCALLTYPE Add26(IUnknown*, EventRegistrationToken* token) { return Never(token); }
  virtual HRESULT STDMETHODCALLTYPE Remove27(EventRegistrationToken) { return S_OK; }
  virtual HRESULT STDMETHODCALLTYPE Add28(IUnknown*, EventRegistrationToken* token) { return Never(token); }
  virtual HRESULT STDMETHODCALLTYPE Remove29(EventRegistrationToken) { return S_OK; }
  virtual HRESULT STDMETHODCALLTYPE Add30(IUnknown*, EventRegistrationToken* token) { return Never(token); }
  virtual HRESULT STDMETHODCALLTYPE Remove31(EventRegistrationToken) { return S_OK; }

 private:
  static HRESULT Never(EventRegistrationToken* token) {
    if (!token) return E_POINTER;
    token->value = 1;
    return S_OK;
  }
};

// {B00AE9E1}: the keyboard's focus coming into the view, and leaving it.
class FocusFace : public InspectableFace {
 public:
  using InspectableFace::InspectableFace;
  virtual HRESULT STDMETHODCALLTYPE CreateRequest(int reason, Rect from, IInspectable** out);  // 6
  virtual HRESULT STDMETHODCALLTYPE NavigateFocus(IInspectable* request);                      // 7
  // 8, 9: "the page gives the focus back": never raised by us.
  virtual HRESULT STDMETHODCALLTYPE AddTakeFocus(IUnknown* handler, EventRegistrationToken* token) {
    if (!handler) return E_INVALIDARG;
    if (!token) return E_POINTER;
    token->value = 1;
    return S_OK;
  }
  virtual HRESULT STDMETHODCALLTYPE RemoveTakeFocus(EventRegistrationToken) { return S_OK; }
  VW_UNSUPPORTED("the focus's", 10)
};

#undef VW_UNSUPPORTED

// {E9842243}: XAML's IWebPlatformWindowlessHost, for venetium.cc.
class WindowlessFace : public Face {
 public:
  using Face::Face;
  virtual HRESULT STDMETHODCALLTYPE OnProxyUpdate(int state, void* details);     // 3
  virtual HRESULT STDMETHODCALLTYPE GetViewRect(float* rect) {                   // 4
    if (!rect) return E_POINTER;
    for (int i = 0; i < 4; ++i) rect[i] = 0;
    return S_OK;
  }
  virtual HRESULT STDMETHODCALLTYPE CreateInputContext(int flag, void* context);  // 5
  virtual HRESULT STDMETHODCALLTYPE GetCoreWebView(void* out);                    // 6
  virtual HRESULT STDMETHODCALLTYPE S7();                                         // 7
  virtual HRESULT STDMETHODCALLTYPE Lock(void*, void*);                           // 8
  virtual HRESULT STDMETHODCALLTYPE Unlock();                                     // 9
};

// {03FB4737}: ICoreWebViewFocusEvents, for venetium.cc.
class FocusEventsFace : public Face {
 public:
  using Face::Face;
  virtual HRESULT STDMETHODCALLTYPE GotFocus(int value, int);  // 3
  virtual HRESULT STDMETHODCALLTYPE TakeFocus(void*, void*) {  // 4: we never do
    return S_OK;
  }
};

class Site final : public Adapter {
 public:
  Site(IUnknown* host, const Client& client)
      : identity_(this), component_(this), view_(this), focus_(this), windowless_(this), focus_events_(this),
        host_(host), client_(client) {
    InitializeCriticalSectionEx(&update_lock_, 0, 0);
  }

  // Adapter
  void AddRef() override { InterlockedIncrement(&refs_); }
  void Release() override { Unref(); }
  IUnknown* windowless() override { return reinterpret_cast<IUnknown*>(&windowless_); }
  IUnknown* focus_events() override { return reinterpret_cast<IUnknown*>(&focus_events_); }
  HRESULT QueryComponent(REFIID iid, void** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (!IsEqualGUID(iid, kIidComponentSite)) {
      LogUnknown("QueryComponent", iid);
      return E_NOINTERFACE;
    }
    return Query(iid, out);
  }
  void SetVisualScale(float scale) override {
    bool shown = false;
    {
      Exclusive hold(&lock_);
      if (scale == scale_) return;
      scale_ = scale;
      if (visual_) {
        ApplyScale();
        HRESULT hr = CommitDevice();
        Line("site: the picture is shown %.3f times as large (commit 0x%08lx)", scale, hr);
        shown = true;
      }
    }
    if (shown) Changed();
  }
  bool ToWindow(float rect[4]) override {
    ComPtr<IUnknown> host = Host();
    return host && SUCCEEDED(CallSlot(host.Get(), 7, rect, 4u, 0));
  }
  void Detach() override {
    ComPtr<IUnknown> host;
    std::vector<Handler> handlers;
    ComPtr<IUnknown> device, outer;
    ComPtr<IDCompositionVisual> visual;
    {
      Exclusive hold(&lock_);
      client_ = {};
      host.Swap(host_);
      handlers.swap(handlers_);
      device.Swap(device_);
      outer.Swap(outer_);
      visual.Swap(visual_);
    }
  }

  // The faces' IUnknown.
  HRESULT Query(REFIID iid, void** out) {
    if (!out) return E_POINTER;
    void* found = nullptr;
    if (IsEqualGUID(iid, IID_IUnknown) || IsEqualGUID(iid, IID_IInspectable)) {
      found = &identity_;
    } else if (IsEqualGUID(iid, kIidComponentSite)) {
      found = &component_;
    } else if (IsEqualGUID(iid, kIidView)) {
      found = &view_;
    } else if (IsEqualGUID(iid, kIidFocus)) {
      found = &focus_;
    } else if (IsEqualGUID(iid, kIidWindowless)) {
      found = &windowless_;
    } else if (IsEqualGUID(iid, kIidFocusEvents)) {
      found = &focus_events_;
    }
    *out = found;
    if (!found) {
      LogUnknown("the adapter", iid);
      return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
  }
  ULONG Ref() { return InterlockedIncrement(&refs_); }
  ULONG Unref() {
    ULONG n = InterlockedDecrement(&refs_);
    if (!n) delete this;
    return n;
  }

  // The element shows the engine's picture as a visual of its own device: a
  // shared one, whose content comes through a target made of its handle (as
  // Microsoft's adapter does it). What it gets is a visual of ours around it,
  // which it may place and clip as it likes; the inner one carries the scale.
  HRESULT Connect(IUnknown* device, IUnknown** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (!device) return E_INVALIDARG;
    ComPtr<IUnknown> target;
    Client client = {};
    {
      Exclusive hold(&lock_);
      if (closed_) return RO_E_CLOSED;
      if (outer_) {
        Line("site: ConnectVisual again: the same visual");
        return outer_.CopyTo(out);
      }
      ComPtr<IUnknown> partner;
      HRESULT hr = device->QueryInterface(kIidDevicePartner, reinterpret_cast<void**>(partner.GetAddressOf()));
      if (FAILED(hr)) {
        Line("site: ConnectVisual: the device makes no shared visuals (0x%08lx)", hr);
        return hr;
      }
      ComPtr<IUnknown> shared;
      HANDLE handle = nullptr;
      hr = CallSlot(partner.Get(), 27, &kIidVisual2, reinterpret_cast<void**>(shared.GetAddressOf()));
      if (SUCCEEDED(hr) && !shared) hr = E_POINTER;
      if (SUCCEEDED(hr)) hr = CallSlot(partner.Get(), 28, shared.Get(), &handle);
      ComPtr<IUnknown> made;
      if (SUCCEEDED(hr)) hr = TargetForHandle(handle, made.GetAddressOf());
      if (handle) CloseHandle(handle);
      if (SUCCEEDED(hr)) hr = made ? made->QueryInterface(kIidTarget, reinterpret_cast<void**>(target.GetAddressOf()))
                                   : E_POINTER;
      ComPtr<IDCompositionVisual> visual;
      if (SUCCEEDED(hr)) hr = shared.As(&visual);
      if (FAILED(hr)) {
        Line("site: ConnectVisual: no shared visual with a target (0x%08lx)", hr);
        return hr;
      }
      device_ = device;
      visual_ = visual;
      outer_ = Around(device, visual.Get());
      const bool around = outer_ != nullptr;
      if (!around) hr = shared.CopyTo(kIidVisualPartner, reinterpret_cast<void**>(outer_.GetAddressOf()));
      if (FAILED(hr)) {
        Line("site: ConnectVisual: the visual is not one EdgeHTML takes (0x%08lx)", hr);
        device_.Reset();
        visual_.Reset();
        return hr;
      }
      ApplyScale();
      outer_.CopyTo(out);
      client = client_;
      Line("site: ConnectVisual: a shared visual%s, scale %.3f", around ? " in one of ours" : "", scale_);
    }
    if (client.target) client.target(client.context, target.Get());
    return S_OK;
  }

  void Disconnect() {
    ComPtr<IUnknown> device, outer;
    ComPtr<IDCompositionVisual> visual;
    Client client = {};
    {
      Exclusive hold(&lock_);
      if (!outer_) return;
      device.Swap(device_);
      outer.Swap(outer_);
      visual.Swap(visual_);
      client = client_;
    }
    Line("site: DisconnectVisual");
    if (client.target) client.target(client.context, nullptr);
  }

  void Close() {
    Line("site: Close");
    Disconnect();
    Exclusive hold(&lock_);
    closed_ = true;
  }

  Client client() {
    Shared hold(&lock_);
    return client_;
  }

  // Any thread: the picture changed. The element posts itself a repaint.
  void Changed() {
    Shared hold(&lock_);
    if (closed_ || !outer_ || !host_) return;
    CallSlot(host_.Get(), 3);
  }

  void SetInputWindow(HWND window) {
    Shared hold(&lock_);
    if (host_) CallSlot(host_.Get(), 6, window);
  }

  ComPtr<IUnknown> Host() {
    Shared hold(&lock_);
    return host_;
  }

  HRESULT AddGotFocus(IUnknown* handler, EventRegistrationToken* token) {
    if (!token) return E_POINTER;
    token->value = 0;
    if (!handler) return E_INVALIDARG;
    Exclusive hold(&lock_);
    token->value = ++last_token_;
    handlers_.push_back({token->value, handler});
    return S_OK;
  }
  HRESULT RemoveGotFocus(EventRegistrationToken token) {
    ComPtr<IUnknown> gone;
    Exclusive hold(&lock_);
    auto it = std::find_if(handlers_.begin(), handlers_.end(), [&](const Handler& h) { return h.token == token.value; });
    if (it != handlers_.end()) {
      gone = it->handler;
      handlers_.erase(it);
    }
    return S_OK;
  }
  HRESULT RaiseGotFocus(bool value) {
    std::vector<Handler> handlers;
    {
      Shared hold(&lock_);
      handlers = handlers_;
    }
    if (handlers.empty()) return S_OK;
    ComPtr<IUnknown> args;
    args.Attach(reinterpret_cast<IUnknown*>(new FocusArgs(value)));
    for (const Handler& h : handlers) {
      HRESULT hr = CallSlot(h.handler.Get(), 3, static_cast<void*>(&view_), args.Get());
      if (FAILED(hr)) Line("site: the element's focus handler: 0x%08lx", hr);
    }
    return S_OK;
  }

  void LockUpdates() { EnterCriticalSection(&update_lock_); }
  void UnlockUpdates() { LeaveCriticalSection(&update_lock_); }

 private:
  struct Handler {
    int64_t token;
    ComPtr<IUnknown> handler;
  };
  struct Exclusive {
    explicit Exclusive(SRWLOCK* lock) : lock_(lock) { AcquireSRWLockExclusive(lock_); }
    ~Exclusive() { ReleaseSRWLockExclusive(lock_); }
    SRWLOCK* lock_;
  };
  struct Shared {
    explicit Shared(SRWLOCK* lock) : lock_(lock) { AcquireSRWLockShared(lock_); }
    ~Shared() { ReleaseSRWLockShared(lock_); }
    SRWLOCK* lock_;
  };

  ~Site() { DeleteCriticalSection(&update_lock_); }

  // A visual of |device| with |inner| in it, as EdgeHTML asks for it; null
  // when the device makes none such. The first interface is asked for first:
  // the phone's dcomp.dll (15254 ARM32) answers IID_IDCompositionDevice2 with
  // the first one's table, where slot 6 is CreateTargetForHwnd and not
  // CreateVisual, and a call through the second one ends the process.
  static ComPtr<IUnknown> Around(IUnknown* device, IDCompositionVisual* inner) {
    ComPtr<IUnknown> out;
    ComPtr<IDCompositionVisual> visual;
    ComPtr<IDCompositionDevice> device1;
    ComPtr<IDCompositionDevice2> device2;
    HRESULT hr = E_NOINTERFACE;
    if (SUCCEEDED(device->QueryInterface(kIidDevice1, reinterpret_cast<void**>(device1.GetAddressOf())))) {
      hr = device1->CreateVisual(&visual);
    } else if (SUCCEEDED(device->QueryInterface(kIidDevice2, reinterpret_cast<void**>(device2.GetAddressOf())))) {
      ComPtr<IDCompositionVisual2> visual2;
      hr = device2->CreateVisual(&visual2);
      visual = visual2;
    }
    if (SUCCEEDED(hr) && visual) hr = visual.CopyTo(kIidVisualPartner, reinterpret_cast<void**>(out.GetAddressOf()));
    if (SUCCEEDED(hr) && visual) hr = visual->AddVisual(inner, FALSE, nullptr);
    if (FAILED(hr) || !visual) {
      Line("site: no visual around the shared one (0x%08lx): it goes to the element itself", hr);
      out.Reset();
    }
    return out;
  }

  // Under |lock_|.
  void ApplyScale() {
    D2D_MATRIX_3X2_F m = {};
    m._11 = m._22 = scale_;
    HRESULT hr = visual_->SetTransform(m);
    if (FAILED(hr)) Line("site: the visual's scale: 0x%08lx", hr);
  }
  HRESULT CommitDevice() {
    ComPtr<IDCompositionDevice> device1;
    ComPtr<IDCompositionDevice2> device2;
    if (SUCCEEDED(device_->QueryInterface(kIidDevice1, reinterpret_cast<void**>(device1.GetAddressOf())))) {
      return device1->Commit();
    }
    if (SUCCEEDED(device_->QueryInterface(kIidDevice2, reinterpret_cast<void**>(device2.GetAddressOf())))) {
      return device2->Commit();
    }
    return E_NOINTERFACE;
  }

  volatile LONG refs_ = 1;
  InspectableFace identity_;
  ComponentSiteFace component_;
  ViewFace view_;
  FocusFace focus_;
  WindowlessFace windowless_;
  FocusEventsFace focus_events_;

  SRWLOCK lock_ = SRWLOCK_INIT;  // the members below
  ComPtr<IUnknown> host_;
  Client client_;
  bool closed_ = false;
  float scale_ = 1.0f;
  ComPtr<IUnknown> device_;
  ComPtr<IDCompositionVisual> visual_;  // the shared one
  ComPtr<IUnknown> outer_;              // what the element has
  std::vector<Handler> handlers_;
  int64_t last_token_ = 0;

  CRITICAL_SECTION update_lock_;
};

HRESULT Face::QueryInterface(REFIID iid, void** out) { return site_->Query(iid, out); }
ULONG Face::AddRef() { return site_->Ref(); }
ULONG Face::Release() { return site_->Unref(); }

HRESULT InspectableFace::GetIids(ULONG* count, IID** iids) {
  static const GUID kAll[] = {kIidComponentSite, kIidView, kIidFocus, kIidWindowless, kIidFocusEvents};
  if (!count || !iids) return E_POINTER;
  *count = 0;
  *iids = static_cast<IID*>(CoTaskMemAlloc(sizeof(kAll)));
  if (!*iids) return E_OUTOFMEMORY;
  memcpy(*iids, kAll, sizeof(kAll));
  *count = ARRAYSIZE(kAll);
  return S_OK;
}

HRESULT ComponentSiteFace::Close() {
  site_->Close();
  return S_OK;
}
HRESULT ComponentSiteFace::ConnectVisual(IUnknown* device, IUnknown** out) { return site_->Connect(device, out); }
HRESULT ComponentSiteFace::DisconnectVisual() {
  site_->Disconnect();
  return S_OK;
}
HRESULT ComponentSiteFace::GetComponent(IInspectable** out) {
  return site_->Query(IID_IInspectable, reinterpret_cast<void**>(out));
}

HRESULT ViewFace::SetBounds(float x, float y, float width, float height) {
  Client client = site_->client();
  if (x != 0 || y != 0) Line("site: the view's place is %.1f,%.1f", x, y);
  if (client.size) client.size(client.context, width, height);
  return S_OK;
}
HRESULT ViewFace::SetActive(boolean active) {
  Client client = site_->client();
  if (client.active) client.active(client.context, active != 0);
  return S_OK;
}
HRESULT ViewFace::AddGotFocus(IUnknown* handler, EventRegistrationToken* token) {
  return site_->AddGotFocus(handler, token);
}
HRESULT ViewFace::RemoveGotFocus(EventRegistrationToken token) { return site_->RemoveGotFocus(token); }

HRESULT FocusFace::CreateRequest(int reason, Rect from, IInspectable** out) {
  if (!out) return E_POINTER;
  *out = reinterpret_cast<IInspectable*>(new FocusRequest(reason, from));
  return S_OK;
}
HRESULT FocusFace::NavigateFocus(IInspectable* request) {
  int reason = -1;
  if (!request) return E_INVALIDARG;
  ComPtr<IUnknown> ours;
  if (SUCCEEDED(request->QueryInterface(kIidFocusRequest, reinterpret_cast<void**>(ours.GetAddressOf())))) {
    CallSlot(ours.Get(), 6, &reason);
  }
  Line("site: the focus comes to the view (reason %d)", reason);
  Client client = site_->client();
  if (client.focus) client.focus(client.context);
  return S_OK;
}

HRESULT WindowlessFace::OnProxyUpdate(int, void*) {
  site_->Changed();
  return S_OK;
}
HRESULT WindowlessFace::CreateInputContext(int flag, void* raw) {
  struct InputContext {
    IUnknown* source;
    HWND window;
  };
  InputContext* context = static_cast<InputContext*>(raw);
  if (!context || !context->source) return E_INVALIDARG;
  ComPtr<IUnknown> input;
  HRESULT hr = context->source->QueryInterface(kIidInputWindow, reinterpret_cast<void**>(input.GetAddressOf()));
  if (SUCCEEDED(hr)) hr = CallSlot(input.Get(), 6, &context->window);
  if (FAILED(hr)) {
    Line("site: the input source has no window (0x%08lx)", hr);
    return hr;
  }
  if (flag) site_->SetInputWindow(context->window);
  return S_OK;
}
HRESULT WindowlessFace::GetCoreWebView(void* out) {
  ComPtr<IUnknown> host = site_->Host();
  return host ? CallSlot(host.Get(), 4, out) : E_FAIL;
}
HRESULT WindowlessFace::S7() {
  ComPtr<IUnknown> host = site_->Host();
  return host ? CallSlot(host.Get(), 5) : E_FAIL;
}
HRESULT WindowlessFace::Lock(void*, void*) {
  site_->LockUpdates();
  return S_OK;
}
HRESULT WindowlessFace::Unlock() {
  site_->UnlockUpdates();
  return S_OK;
}

HRESULT FocusEventsFace::GotFocus(int value, int) { return site_->RaiseGotFocus(value != 0); }

}  // namespace

Adapter* Create(IUnknown* host, const Client& client) {
  if (!host) return nullptr;
  ComPtr<IUnknown> site_host;
  HRESULT hr = host->QueryInterface(kIidSiteHost, reinterpret_cast<void**>(site_host.GetAddressOf()));
  if (FAILED(hr) || !site_host) {
    Line("site: the host is not EdgeHTML's web view element (0x%08lx)", hr);
    return nullptr;
  }
  return new Site(site_host.Get(), client);
}

}  // namespace vw_site
