// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// venetium.cc -- see venetium.h. What XAML calls and what it is called back
// with was taken from a trace of EdgeHTML's WebView on a phone (trace.cc);
// slots this does not know yet are logged and answered S_OK.

#include "venetium.h"

#include <oleauto.h>
#include <roapi.h>
#include <urlmon.h>
#include <winstring.h>
// winbase.h's GetCurrentTime() would rewrite XAML's Storyboard method.
#undef GetCurrentTime
#include <windows.foundation.h>
#include <windows.graphics.display.h>
#include <windows.storage.h>
#include <windows.system.userprofile.h>
#include <windows.ui.core.h>
#include <windows.ui.input.h>
#include <windows.ui.text.core.h>
#include <windows.ui.viewmanagement.h>
#include <windows.web.h>
#include <windows.web.http.h>
#include <windows.web.http.headers.h>
#include <robuffer.h>
#include <dcomp.h>
#include <windows.storage.streams.h>
#include <appmodel.h>
#include <windows.ui.xaml.controls.h>
#include <wrl/client.h>
#include <wrl/event.h>
#include <wrl/implements.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../engine/venetium_w10m/capi/venetium_w10m_capi.h"
#include "bridge.h"
#include "guard.h"
#include "hostedapp.h"
#include "site.h"
#include "slots.h"
#include "trace.h"

namespace vw_webview {
namespace {

using Microsoft::WRL::ComPtr;
using vw_trace::Line;
namespace WF = ABI::Windows::Foundation;
namespace Core = ABI::Windows::UI::Core;

constexpr GUID kIidControl = {0xAFC125B4, 0xF729, 0x4C01, {0xA5, 0x09, 0x36, 0x6A, 0x97, 0x30, 0xAB, 0x9D}};
constexpr GUID kIidCore = {0xF26091C4, 0x5805, 0x4CC0, {0xBC, 0xC9, 0x0F, 0x07, 0x8B, 0x86, 0x94, 0x9D}};

// --- small helpers ----------------------------------------------------------

std::string Utf8(const wchar_t* w, int length = -1) {
  if (!w) return std::string();
  int n = WideCharToMultiByte(CP_UTF8, 0, w, length, nullptr, 0, nullptr, nullptr);
  if (n <= 0) return std::string();
  std::string out(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, length, &out[0], n, nullptr, nullptr);
  if (length < 0 && !out.empty()) out.pop_back();
  return out;
}

std::wstring Wide(const char* utf8) {
  if (!utf8 || !*utf8) return std::wstring();
  int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
  if (n <= 0) return std::wstring();
  std::wstring out(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8, -1, &out[0], n);
  out.pop_back();
  return out;
}

std::string Bstr8(BSTR b) { return b ? Utf8(b, static_cast<int>(SysStringLen(b))) : std::string(); }

std::wstring DirectoryOf(const wchar_t* path) {
  std::wstring p(path);
  size_t slash = p.find_last_of(L"\\/");
  return slash == std::wstring::npos ? std::wstring() : p.substr(0, slash);
}

// An IUri for an event's details, or null for an empty URL.
IUri* MakeUri(const std::wstring& url) {
  if (url.empty()) return nullptr;
  using CreateUriFn = HRESULT(WINAPI*)(LPCWSTR, DWORD, DWORD_PTR, IUri**);
  static CreateUriFn create = []() -> CreateUriFn {
    HMODULE urlmon = LoadLibraryExW(L"urlmon.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return urlmon ? reinterpret_cast<CreateUriFn>(GetProcAddress(urlmon, "CreateUri")) : nullptr;
  }();
  IUri* uri = nullptr;
  if (create) create(url.c_str(), Uri_CREATE_ALLOW_RELATIVE, 0, &uri);
  return uri;
}

// --- the app's own pages: ms-appx-web:, ms-appx:, ms-appdata: ----------------------
// The engine has one scheme for what the app serves, ms-local-stream:. The
// app's own files are asked for under it too, the host saying what they are:
//   ms-appx-web:///a/b.html  <->  ms-local-stream://<package>.ms-appx-web/a/b.html
// LocalStreamWork reads them, and the host sees the addresses it knows.

constexpr const char* kOwnSchemes[] = {"ms-appx-web", "ms-appx", "ms-appdata"};
constexpr char kLocalStream[] = "ms-local-stream://";

std::string LowerAscii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
  }
  return s;
}

// The package's name, as EdgeHTML puts it in these addresses.
const std::string& PackageName() {
  static const std::string name = []() {
    wchar_t family[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1] = {};
    UINT32 length = ARRAYSIZE(family);
    if (GetCurrentPackageFamilyName(&length, family) != ERROR_SUCCESS) return std::string("app");
    std::string out = LowerAscii(Utf8(family));
    return out.substr(0, out.find('_'));
  }();
  return name;
}

// An address the host gave, for the engine.
std::string EngineUrl(const std::string& url) {
  const size_t colon = url.find(':');
  if (colon == std::string::npos || colon > 12) return url;
  const std::string scheme = LowerAscii(url.substr(0, colon));
  for (const char* own : kOwnSchemes) {
    if (scheme != own) continue;
    std::string rest = url.substr(colon + 1);
    std::string host;
    if (rest.rfind("//", 0) == 0) {
      const size_t slash = rest.find('/', 2);
      host = LowerAscii(rest.substr(2, slash == std::string::npos ? slash : slash - 2));
      rest = slash == std::string::npos ? "/" : rest.substr(slash);
    }
    if (rest.empty() || rest[0] != '/') rest = "/" + rest;
    return kLocalStream + (host.empty() ? PackageName() : host) + "." + own + rest;
  }
  return url;
}

// The other way: what the host is told.
bool OwnUrl(const std::string& url, std::string* scheme, std::string* package, std::string* rest) {
  if (url.rfind(kLocalStream, 0) != 0) return false;
  const size_t start = sizeof(kLocalStream) - 1;
  const size_t end = url.find_first_of("/?#", start);
  const std::string host = url.substr(start, end == std::string::npos ? end : end - start);
  for (const char* own : kOwnSchemes) {
    const std::string tail = std::string(".") + own;
    if (host.size() <= tail.size() || host.compare(host.size() - tail.size(), tail.size(), tail) != 0) continue;
    *scheme = own;
    *package = host.substr(0, host.size() - tail.size());
    *rest = end == std::string::npos ? "/" : url.substr(end);
    return true;
  }
  return false;
}

std::wstring HostUrl(const char* url) {
  std::string scheme, package, rest;
  if (!url || !OwnUrl(url, &scheme, &package, &rest)) return Wide(url);
  return Wide((scheme + "://" + package + rest).c_str());
}

// The app's own files named by their whole address in a page's text: by their
// address in the engine, or (|inside|: the text is such a file) by the path.
std::string OwnReferences(std::string text, bool inside) {
  for (const char* own : {"ms-appx-web", "ms-appx"}) {
    const std::string from = std::string(own) + ":///";
    const std::string to = inside ? "/" : kLocalStream + PackageName() + "." + own + "/";
    for (size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) {
      text.replace(at, from.size(), to);
    }
  }
  return text;
}

// A BSTR for an event: XAML reads the strings it is handed as BSTRs (their
// length before them), as EdgeHTML's are. Null for an empty one.
class Bstr {
 public:
  explicit Bstr(const std::wstring& s)
      : b_(s.empty() ? nullptr : SysAllocStringLen(s.data(), static_cast<UINT>(s.size()))) {}
  ~Bstr() { SysFreeString(b_); }
  BSTR get() const { return b_; }

 private:
  BSTR b_;
};

// --- the engine -------------------------------------------------------------

struct EngineApi {
  decltype(&venetium_w10m_run) run;
  decltype(&venetium_w10m_set_logger) set_logger;
  decltype(&venetium_w10m_set_event_sink) set_event_sink;
  decltype(&venetium_w10m_set_webview_sink) set_webview_sink;
  decltype(&venetium_w10m_set_target) set_target;
  decltype(&venetium_w10m_resize) resize;
  decltype(&venetium_w10m_set_screen) set_screen;
  decltype(&venetium_w10m_set_dpi) set_dpi;
  decltype(&venetium_w10m_set_scale) set_scale;
  decltype(&venetium_w10m_tab_navigate) tab_navigate;
  decltype(&venetium_w10m_tab_load_html) tab_load_html;
  decltype(&venetium_w10m_tab_invoke_script) tab_invoke_script;
  decltype(&venetium_w10m_tab_back) tab_back;
  decltype(&venetium_w10m_tab_forward) tab_forward;
  decltype(&venetium_w10m_tab_reload) tab_reload;
  decltype(&venetium_w10m_tab_stop) tab_stop;
  decltype(&venetium_w10m_input_touch) input_touch;
  // The keyboard's: optional (an engine without them gets touch only).
  decltype(&venetium_w10m_input_key) input_key;
  decltype(&venetium_w10m_input_text) input_text;
  decltype(&venetium_w10m_input_composition) input_composition;
  decltype(&venetium_w10m_text_input_state) text_input_state;
  decltype(&venetium_w10m_set_keyboard_inset) set_keyboard_inset;
  decltype(&venetium_w10m_webview_with_visual) webview_with_visual;
  decltype(&venetium_w10m_webview_resource_done) webview_resource_done;
  decltype(&venetium_w10m_webview_bridge_post) webview_bridge_post;
  decltype(&venetium_w10m_tab_navigate_request) tab_navigate_request;
  // NavigationStarting before each request and redirect, with its Cancel:
  // both or neither (an older engine only tells that a navigation starts).
  decltype(&venetium_w10m_set_webview_navigation_sink) set_navigation_sink;
  decltype(&venetium_w10m_webview_navigation_reply) navigation_reply;
  decltype(&venetium_w10m_webview_set_site_page) set_site_page;
};

EngineApi g_api = {};
HMODULE g_engine = nullptr;
bool g_engine_tried = false;
bool g_engine_started = false;
volatile LONG g_busy = 0;  // a Venetium WebView exists in the process
// The host of a hosted web app, when the process is one (hostedapp.h). Set
// before the engine starts.
const VwHostedApp* g_app = nullptr;

constexpr int32_t kTab = 1;  // the engine's first tab: the WebView's

// 15254's layouts, by pointer size.
// XAML's initialization block: the same fields on ARM32, pointers 4 bytes,
// the version (8 bytes) aligned. Windows.UI's control input object: its
// primary vtable (RVA), the focus-on-press flag and its window.
#if defined(_M_ARM64)
constexpr int kBlockWindow = 0x10, kBlockCoreWindow = 0x18, kBlockHost = 0x28, kBlockSink = 0x30, kBlockVersion = 0x50,
              kBlockWindowless = 0x58, kBlockFocusEvents = 0x68;
constexpr uint32_t kInputVtable = 0x14d30, kInputFocusOnPress = 0x3a4, kInputWindow = 0x398;
#elif defined(_M_ARM)
constexpr int kBlockWindow = 0x08, kBlockCoreWindow = 0x0c, kBlockHost = 0x14, kBlockSink = 0x18, kBlockVersion = 0x28,
              kBlockWindowless = 0x30, kBlockFocusEvents = 0x38;
constexpr uint32_t kInputVtable = 0x2cb0, kInputFocusOnPress = 0x258, kInputWindow = 0x250;
#else
#error "the WebView's layouts are known for ARM64 and ARM only"
#endif

// Windows.UI's ICoreInputInterop (the SDK's CoreWindow.h): an input source
// is given the visual its input comes over. EdgeHTML gives its control input
// its own visual this way; the system then sends the touches over that
// visual to the source's window.
MIDL_INTERFACE("40BFE3E3-B75A-4479-AC96-475365749BB8")
ICoreInputInteropVw : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE SetInputSource(IUnknown* value) = 0;
  virtual HRESULT STDMETHODCALLTYPE put_MessageHandled(boolean value) = 0;
};

// The app's IUriToStreamResolver of the last NavigateToLocalStreamUri.
SRWLOCK g_resolver_lock = SRWLOCK_INIT;
ComPtr<ABI::Windows::Web::IUriToStreamResolver> g_resolver;

// The WebView tab's history and title (the engine's tab_state, any thread).
volatile LONG g_can_back = 0;
volatile LONG g_can_forward = 0;
SRWLOCK g_title_lock = SRWLOCK_INIT;
std::wstring g_title;

class VwCore;
VwCore* g_core = nullptr;

// user32's focus calls: the phone has them in this API set, the PC in user32.
struct FocusFns {
  HWND(WINAPI* get)() = nullptr;
  HWND(WINAPI* set)(HWND) = nullptr;
};
const FocusFns& FocusFunctions() {
  static const FocusFns fns = []() {
    FocusFns f;
    HMODULE m = LoadLibraryExW(L"api-ms-win-rtcore-ntuser-window-l1-1-0.dll", nullptr, 0);
    if (!m) m = LoadLibraryExW(L"user32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) return f;
    f.get = reinterpret_cast<decltype(f.get)>(GetProcAddress(m, "GetFocus"));
    f.set = reinterpret_cast<decltype(f.set)>(GetProcAddress(m, "SetFocus"));
    return f;
  }();
  return fns;
}

void CALLBACK RequestWork(PTP_CALLBACK_INSTANCE, void* raw);  // XAML thread
ComPtr<Core::ICoreDispatcher> g_dispatcher;
ComPtr<Core::ICoreWindow> g_core_window;  // the app's, for the input source

template <typename T>
bool Resolve(T* fn, const char* name) {
  *fn = reinterpret_cast<T>(GetProcAddress(g_engine, name));
  if (!*fn) Line("venetium: the engine has no %s", name);
  return *fn != nullptr;
}

// Where the engine is: VW_WEBVIEW_ENGINE_DIR; else beside this DLL (an
// app's package carrying both); else the "Venetium" folder beside it (the
// system's copy: System32 or SysArm32 holds the router, and the engine with
// its resources and api-set forwarders lives in a folder of its own there).
std::wstring EngineDirectory() {
  wchar_t dir[MAX_PATH] = {};
  if (GetEnvironmentVariableW(L"VW_WEBVIEW_ENGINE_DIR", dir, MAX_PATH)) return dir;
  wchar_t self[MAX_PATH] = {};
  HMODULE module = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(&EngineDirectory), &module);
  GetModuleFileNameW(module, self, MAX_PATH);
  std::wstring beside = DirectoryOf(self);
  if (GetFileAttributesW((beside + L"\\venetium_engine.dll").c_str()) != INVALID_FILE_ATTRIBUTES) return beside;
  return beside + L"\\Venetium";
}

bool LoadEngine() {
  if (g_engine_tried) return g_engine != nullptr;
  g_engine_tried = true;
  std::wstring path = EngineDirectory() + L"\\venetium_engine.dll";
  g_engine = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!g_engine) {
    Line("venetium: %s does not load (error %lu)", Utf8(path.c_str()).c_str(), GetLastError());
    return false;
  }
  bool ok = Resolve(&g_api.run, "venetium_w10m_run") && Resolve(&g_api.set_logger, "venetium_w10m_set_logger") &&
            Resolve(&g_api.set_event_sink, "venetium_w10m_set_event_sink") &&
            Resolve(&g_api.set_webview_sink, "venetium_w10m_set_webview_sink") &&
            Resolve(&g_api.set_target, "venetium_w10m_set_target") && Resolve(&g_api.resize, "venetium_w10m_resize") &&
            Resolve(&g_api.set_screen, "venetium_w10m_set_screen") && Resolve(&g_api.set_dpi, "venetium_w10m_set_dpi") &&
            Resolve(&g_api.set_scale, "venetium_w10m_set_scale") &&
            Resolve(&g_api.tab_navigate, "venetium_w10m_tab_navigate") &&
            Resolve(&g_api.tab_load_html, "venetium_w10m_tab_load_html") &&
            Resolve(&g_api.tab_invoke_script, "venetium_w10m_tab_invoke_script") &&
            Resolve(&g_api.tab_back, "venetium_w10m_tab_back") && Resolve(&g_api.tab_forward, "venetium_w10m_tab_forward") &&
            Resolve(&g_api.tab_reload, "venetium_w10m_tab_reload") && Resolve(&g_api.tab_stop, "venetium_w10m_tab_stop") &&
            Resolve(&g_api.input_touch, "venetium_w10m_input_touch");
  if (!ok) {
    g_engine = nullptr;
    return false;
  }
  Resolve(&g_api.input_key, "venetium_w10m_input_key");
  Resolve(&g_api.input_text, "venetium_w10m_input_text");
  Resolve(&g_api.input_composition, "venetium_w10m_input_composition");
  Resolve(&g_api.text_input_state, "venetium_w10m_text_input_state");
  Resolve(&g_api.set_keyboard_inset, "venetium_w10m_set_keyboard_inset");
  Resolve(&g_api.webview_with_visual, "venetium_w10m_webview_with_visual");
  Resolve(&g_api.webview_resource_done, "venetium_w10m_webview_resource_done");
  Resolve(&g_api.webview_bridge_post, "venetium_w10m_webview_bridge_post");
  Resolve(&g_api.tab_navigate_request, "venetium_w10m_tab_navigate_request");
  if (!Resolve(&g_api.set_navigation_sink, "venetium_w10m_set_webview_navigation_sink") ||
      !Resolve(&g_api.navigation_reply, "venetium_w10m_webview_navigation_reply")) {
    g_api.set_navigation_sink = nullptr;
  }
  Resolve(&g_api.set_site_page, "venetium_w10m_webview_set_site_page");
  vw_bridge::SetPost(g_api.webview_bridge_post);
  Line("venetium: engine loaded from %s", Utf8(path.c_str()).c_str());
  return true;
}

// Runs |work| on the XAML thread the WebView lives on; false when it cannot.
bool PostToUi(std::function<void()> work) {
  if (!g_dispatcher) return false;
  auto task = std::make_shared<std::function<void()>>(std::move(work));
  ComPtr<WF::IAsyncAction> action;
  return SUCCEEDED(g_dispatcher->RunAsync(
      Core::CoreDispatcherPriority_Normal,
      Microsoft::WRL::Callback<Microsoft::WRL::Implements<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, Core::IDispatchedHandler,
          Microsoft::WRL::FtmBase>>([task]() -> HRESULT {
        (*task)();
        return S_OK;
      }).Get(),
      &action));
}

// A URL for the log, without its query and fragment: sign-in pages carry
// codes and tokens there, and people send this log to others.
std::string LogUrl(std::string url) {
  size_t end = url.find_first_of("?#");
  if (end != std::string::npos) url.replace(end + 1, std::string::npos, "...");
  return url;
}

// --- script results ---------------------------------------------------------

// What InvokeScriptAsync hands XAML: an IAsyncOperation<HSTRING> the engine's
// answer completes.
class ScriptOperation
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::WinRtClassicComMix>, WF::IAsyncOperation<HSTRING>,
          WF::IAsyncInfo, Microsoft::WRL::FtmBase> {
  InspectableClass(L"Venetium.WebView.ScriptOperation", BaseTrust)

 public:
  explicit ScriptOperation(unsigned id) : id_(id) {}

  STDMETHODIMP put_Completed(WF::IAsyncOperationCompletedHandler<HSTRING>* handler) override {
    AsyncStatus status;
    {
      Lock hold(this);
      completed_ = handler;
      status = status_;
    }
    if (handler && status != AsyncStatus::Started) handler->Invoke(this, status);
    return S_OK;
  }
  STDMETHODIMP get_Completed(WF::IAsyncOperationCompletedHandler<HSTRING>** handler) override {
    Lock hold(this);
    return completed_.CopyTo(handler);
  }
  STDMETHODIMP GetResults(HSTRING* results) override {
    Lock hold(this);
    if (status_ == AsyncStatus::Error) return error_;
    if (status_ != AsyncStatus::Completed) return E_ILLEGAL_METHOD_CALL;
    return WindowsCreateString(result_.c_str(), static_cast<UINT32>(result_.size()), results);
  }
  STDMETHODIMP get_Id(unsigned int* id) override {
    *id = id_;
    return S_OK;
  }
  STDMETHODIMP get_Status(AsyncStatus* status) override {
    Lock hold(this);
    *status = status_;
    return S_OK;
  }
  STDMETHODIMP get_ErrorCode(HRESULT* code) override {
    Lock hold(this);
    *code = status_ == AsyncStatus::Error ? error_ : S_OK;
    return S_OK;
  }
  STDMETHODIMP Cancel() override { return S_OK; }
  STDMETHODIMP Close() override { return S_OK; }

  // XAML thread.
  void Complete(bool ok, std::wstring text) {
    ComPtr<WF::IAsyncOperationCompletedHandler<HSTRING>> handler;
    AsyncStatus status;
    {
      Lock hold(this);
      if (status_ != AsyncStatus::Started) return;
      // A script error is what EdgeHTML reports too (SCRIPT_E_REPORTED).
      status_ = ok ? AsyncStatus::Completed : AsyncStatus::Error;
      error_ = ok ? S_OK : static_cast<HRESULT>(0x80020101);
      result_ = std::move(text);
      handler = completed_;
      status = status_;
    }
    if (handler) handler->Invoke(this, status);
  }

 private:
  struct Lock {
    explicit Lock(ScriptOperation* op) : op_(op) { AcquireSRWLockExclusive(&op_->lock_); }
    ~Lock() { ReleaseSRWLockExclusive(&op_->lock_); }
    ScriptOperation* op_;
  };
  SRWLOCK lock_ = SRWLOCK_INIT;
  const unsigned id_;
  AsyncStatus status_ = AsyncStatus::Started;
  HRESULT error_ = S_OK;
  std::wstring result_;
  ComPtr<WF::IAsyncOperationCompletedHandler<HSTRING>> completed_;
};

std::map<int32_t, ComPtr<ScriptOperation>> g_scripts;  // XAML thread
int32_t g_next_script = 1;

// --- the engine object: ICoreWebViewPrivate's 59 slots ------------------------

#define VW_UNKNOWN_SLOT(n)                                                                   \
  virtual HRESULT STDMETHODCALLTYPE S##n(void* a, void* b, void* c, void* d, void* e, void* f) { \
    return Unknown(n, a, b, c, d, e, f);                                                    \
  }

class VwCore {
 public:
  // IUnknown
  virtual HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) {
    if (IsEqualGUID(iid, IID_IUnknown) || IsEqualGUID(iid, kIidCore)) {
      *out = this;
      AddRef();
      return S_OK;
    }
    wchar_t text[64];
    StringFromGUID2(iid, text, 64);
    Line("core: QI %s: no", Utf8(text).c_str());
    *out = nullptr;
    return E_NOINTERFACE;
  }
  virtual ULONG STDMETHODCALLTYPE AddRef() { return InterlockedIncrement(&refs_); }
  virtual ULONG STDMETHODCALLTYPE Release() {
    ULONG n = InterlockedDecrement(&refs_);
    if (!n) delete this;
    return n;
  }
  // 3: get_DocumentUri (WWAHost's name).
  virtual HRESULT STDMETHODCALLTYPE S3(BSTR* uri) {
    Line("core: 3 get_DocumentUri -> %s", LogUrl(Utf8(url_.c_str())).c_str());
    if (!uri) return E_POINTER;
    *uri = SysAllocString(url_.c_str());
    return S_OK;
  }
  // 4, 5: CanGoBack, CanGoForward (XAML's CanGoBack before GoBack, slot 20,
  // in EdgeHTML's trace); 6: the document's title (out BSTR).
  virtual HRESULT STDMETHODCALLTYPE S4(BOOL* value, void*, void*, void*, void*, void*) {
    if (!value) return E_POINTER;
    *value = g_can_back ? TRUE : FALSE;
    return S_OK;
  }
  virtual HRESULT STDMETHODCALLTYPE S5(BOOL* value, void*, void*, void*, void*, void*) {
    if (!value) return E_POINTER;
    *value = g_can_forward ? TRUE : FALSE;
    return S_OK;
  }
  virtual HRESULT STDMETHODCALLTYPE S6(BSTR* title, void*, void*, void*, void*, void*) {
    if (!title) return E_POINTER;
    AcquireSRWLockShared(&g_title_lock);
    *title = SysAllocStringLen(g_title.data(), static_cast<UINT>(g_title.size()));
    ReleaseSRWLockShared(&g_title_lock);
    return S_OK;
  }
  VW_UNKNOWN_SLOT(7)
  VW_UNKNOWN_SLOT(8)
  // 9: a key message (a MSG) of an HTML host's, asked before the element
  // does anything with it: S_OK it is the page's, S_FALSE it is not.
  virtual HRESULT STDMETHODCALLTYPE S9(MSG* message, void* b, void* c, void* d, void* e, void* f) {
    if (!html_) return Unknown(9, message, b, c, d, e, f);
    return message && KeyMessage(*message) ? S_OK : S_FALSE;
  }
  // 10: the view's rectangle in XAML units (left, top, right, bottom), twice.
  virtual HRESULT STDMETHODCALLTYPE S10(const float* rect, const float* rect2, void*, void*, void*, void*) {
    if (!rect) return S_OK;
    const float width = rect[2] - rect[0];
    const float height = rect[3] - rect[1];
    Line("core: 10 bounds %.1f,%.1f %.1fx%.1f", rect[0], rect[1], width, height);
    if (html_) {
      HtmlSize(width, height);
      return S_OK;
    }
    width_ = width;
    height_ = height;
    Resize();
    return S_OK;
  }
  VW_UNKNOWN_SLOT(11)
  // 12: (active, CoreWindow).
  virtual HRESULT STDMETHODCALLTYPE S12(int active, IUnknown*, void*, void*, void*, void*) {
    Line("core: 12 active %d", active);
    return S_OK;
  }
  VW_UNKNOWN_SLOT(13)
  // 14: XAML's focus: 2 the WebView has it, 1 it went to another element.
  virtual HRESULT STDMETHODCALLTYPE S14(int value, void*, void*, void*, void*, void*) {
    Line("core: 14 focus (%d)", value);
    if (value == 1) {
      focused_ = false;
      // A touch inside the view reaches XAML too (it is the app window's),
      // and XAML moves its focus for it: the WebView, touched, takes it back.
      if (GetTickCount64() - pressed_at_ < 600) {
        PostToUi([]() {
          if (g_core) g_core->TakeFocus();
        });
        return S_OK;
      }
      StopTyping("XAML moved the focus away");
    } else if (value == 2) {
      focused_ = true;
    }
    return S_OK;
  }
  // 15: XAML's DirectComposition target for the picture.
  virtual HRESULT STDMETHODCALLTYPE S15(IUnknown* target, void*, void*, void*, void*, void*) {
    Line("core: 15 target %p, scale %.3f", target, scale_);
    ShowIn(target);
    if (target) {
      ProxyUpdate();
      AttachInputSource();
    }
    return S_OK;
  }
  // 16 (through the control's 12): a structure whose first float is the
  // rasterization scale (3.0 on the 950 XL), and its size (6).
  virtual HRESULT STDMETHODCALLTYPE S16(const float* state, int size, void*, void*, void*, void*) {
    if (html_) {
      HtmlMatrix(state, size);
      return S_OK;
    }
    if (state && state[0] >= 0.5f && state[0] <= 8.0f) {
      Line("core: 16 scale %.3f", state[0]);
      if (state[0] != scale_) {
        scale_ = state[0];
        if (g_engine_started) g_api.set_scale(scale_);
        Resize();
      }
    }
    return S_OK;
  }
  VW_UNKNOWN_SLOT(17)
  VW_UNKNOWN_SLOT(18)
  // 19: GoForward, by its place beside 20 (not seen called yet); 20: GoBack.
  virtual HRESULT STDMETHODCALLTYPE S19() {
    Line("core: 19 GoForward (assumed)");
    if (g_engine_started && g_api.tab_forward) g_api.tab_forward(kTab);
    return S_OK;
  }
  virtual HRESULT STDMETHODCALLTYPE S20() {
    Line("core: 20 GoBack");
    if (g_engine_started && g_api.tab_back) g_api.tab_back(kTab);
    return S_OK;
  }
  virtual HRESULT STDMETHODCALLTYPE S21() {
    Line("core: 21 Refresh");
    g_api.tab_reload(kTab);
    return S_OK;
  }
  virtual HRESULT STDMETHODCALLTYPE S22() {
    Line("core: 22 Stop");
    g_api.tab_stop(kTab);
    return S_OK;
  }
  // 23: Navigate.
  virtual HRESULT STDMETHODCALLTYPE S23(BSTR uri) {
    std::string url = Bstr8(uri);
    Line("core: 23 Navigate %s", LogUrl(url).c_str());
    blank_asked_ = url == "about:blank";
    g_api.tab_navigate(kTab, EngineUrl(url).c_str());
    return S_OK;
  }
  // 24: NavigateToString.
  virtual HRESULT STDMETHODCALLTYPE S24(BSTR html) {
    std::string text = Bstr8(html);
    Line("core: 24 NavigateToString (%u bytes)", static_cast<unsigned>(text.size()));
    blank_asked_ = false;
    g_api.tab_load_html(kTab, OwnReferences(std::move(text), false).c_str());
    return S_OK;
  }
  // 25: NavigateToLocalStreamUri(uri, the app's IUriToStreamResolver): the
  // page and everything it asks for under ms-local-stream: come from the
  // resolver (LocalStream below).
  virtual HRESULT STDMETHODCALLTYPE S25(BSTR uri, IUnknown* resolver, void*, void*, void*, void*) {
    std::string url = Bstr8(uri);
    ComPtr<ABI::Windows::Web::IUriToStreamResolver> app;
    HRESULT hr = resolver ? resolver->QueryInterface(IID_PPV_ARGS(&app)) : E_POINTER;
    Line("core: 25 NavigateToLocalStreamUri %s, resolver %p (0x%08lx)", url.c_str(), resolver, hr);
    if (FAILED(hr)) return hr;
    AcquireSRWLockExclusive(&g_resolver_lock);
    g_resolver = app;
    ReleaseSRWLockExclusive(&g_resolver_lock);
    blank_asked_ = false;
    g_api.tab_navigate(kTab, url.c_str());
    return S_OK;
  }
  // 26: NavigateWithHttpRequestMessage(HttpRequestMessage): its method,
  // headers and body are read on a pool thread (the body is asynchronous),
  // then the engine navigates with them (NavigateRequest below).
  virtual HRESULT STDMETHODCALLTYPE S26(IUnknown* message, void*, void*, void*, void*, void*) {
    Line("core: 26 NavigateWithHttpRequestMessage %p", message);
    if (!message) return E_POINTER;
    blank_asked_ = false;
    return NavigateRequest(message);
  }
  VW_UNKNOWN_SLOT(27)
  // 28: InvokeScriptAsync(name, count, args, IID of IAsyncOperation<HSTRING>, out).
  virtual HRESULT STDMETHODCALLTYPE S28(BSTR name, int count, BSTR* args, REFIID riid, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    const int32_t request = g_next_script++;
    auto op = Microsoft::WRL::Make<ScriptOperation>(static_cast<unsigned>(request));
    if (!op) return E_OUTOFMEMORY;
    HRESULT hr = op.CopyTo(riid, out);
    if (FAILED(hr)) {
      Line("core: 28 InvokeScriptAsync: the operation is not what XAML asks for (0x%08lx)", hr);
      return hr;
    }
    std::string function = Bstr8(name);
    std::vector<std::string> list;
    std::vector<const char*> pointers;
    for (int i = 0; args && i < count; ++i) list.push_back(Bstr8(args[i]));
    for (const std::string& s : list) pointers.push_back(s.c_str());
    Line("core: 28 InvokeScriptAsync %s, %d argument(s), request %d", function.c_str(), count, request);
    g_scripts[request] = op;
    g_api.tab_invoke_script(kTab, request, function.c_str(), pointers.empty() ? nullptr : pointers.data(),
                            static_cast<int32_t>(pointers.size()));
    return S_OK;
  }
  VW_UNKNOWN_SLOT(29)
  VW_UNKNOWN_SLOT(30)
  VW_UNKNOWN_SLOT(31)
  // 32: BuildLocalStreamUri(content identifier, relative path, out URI): as
  // EdgeHTML makes it, ms-local-stream://<package family>_<the identifier's
  // UTF-8 in hex>/<path>. XAML makes a Uri of it; null was E_POINTER, which
  // not every app catches.
  virtual HRESULT STDMETHODCALLTYPE S32(BSTR content, BSTR path, BSTR* out, void*, void*, void*) {
    if (!out) return E_POINTER;
    *out = nullptr;
    wchar_t family[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1] = {};
    UINT32 length = ARRAYSIZE(family);
    if (GetCurrentPackageFamilyName(&length, family) != ERROR_SUCCESS) family[0] = 0;
    std::string id = Bstr8(content);
    static const char kHex[] = "0123456789abcdef";
    std::wstring uri = L"ms-local-stream://";
    uri += family;
    uri += L"_";
    for (unsigned char c : id) {
      uri += static_cast<wchar_t>(kHex[c >> 4]);
      uri += static_cast<wchar_t>(kHex[c & 15]);
    }
    std::wstring relative = path ? std::wstring(path, SysStringLen(path)) : std::wstring();
    if (relative.empty() || relative[0] != L'/') uri += L"/";
    uri += relative;
    *out = SysAllocStringLen(uri.data(), static_cast<UINT>(uri.size()));
    Line("core: 32 BuildLocalStreamUri -> %s", Utf8(uri.c_str()).c_str());
    return *out ? S_OK : E_OUTOFMEMORY;
  }
  VW_UNKNOWN_SLOT(33)
  VW_UNKNOWN_SLOT(34)
  VW_UNKNOWN_SLOT(35)
  // 36 (through the control's 32): 0 shown, 2 hidden.
  virtual HRESULT STDMETHODCALLTYPE S36(int state, IUnknown*, void*, void*, void*, void*) {
    Line("core: 36 visibility %d", state);
    visible_ = state == 0;
    return S_OK;
  }
  VW_UNKNOWN_SLOT(37)
  VW_UNKNOWN_SLOT(38)
  VW_UNKNOWN_SLOT(39)
  VW_UNKNOWN_SLOT(40)
  VW_UNKNOWN_SLOT(41)
  VW_UNKNOWN_SLOT(42)
  // 43: AddWebAllowedObject(name, object): the object for the page's
  // script (bridge.cc).
  virtual HRESULT STDMETHODCALLTYPE S43(BSTR name, IUnknown* object, void*, void*, void*, void*) {
    ComPtr<IInspectable> inspectable;
    HRESULT hr = object ? object->QueryInterface(IID_PPV_ARGS(&inspectable)) : E_POINTER;
    if (FAILED(hr)) {
      Line("core: 43 AddWebAllowedObject %s: not a Windows Runtime object (0x%08lx)", Bstr8(name).c_str(), hr);
      return hr;
    }
    vw_bridge::AddObject(name ? std::wstring(name, SysStringLen(name)) : std::wstring(), inspectable.Get());
    return S_OK;
  }
  VW_UNKNOWN_SLOT(44)
  VW_UNKNOWN_SLOT(45)
  VW_UNKNOWN_SLOT(46)
  VW_UNKNOWN_SLOT(47)
  VW_UNKNOWN_SLOT(48)
  VW_UNKNOWN_SLOT(49)
  VW_UNKNOWN_SLOT(50)
  VW_UNKNOWN_SLOT(51)
  VW_UNKNOWN_SLOT(52)
  VW_UNKNOWN_SLOT(53)
  VW_UNKNOWN_SLOT(54)
  VW_UNKNOWN_SLOT(55)
  VW_UNKNOWN_SLOT(56)
  VW_UNKNOWN_SLOT(57)
  // 58: asked while XAML handles focus; EdgeHTML answered 1.
  virtual HRESULT STDMETHODCALLTYPE S58(int* state, void*, void*, void*, void*, void*) {
    Line("core: 58 -> 1");
    if (state) *state = 1;
    return S_OK;
  }

  // --- not slots --------------------------------------------------------------
  VwCore() = default;

  // NavigateWithHttpRequestMessage's message, read on a pool thread.
  HRESULT NavigateRequest(IUnknown* message) {
    message->AddRef();
    if (!TrySubmitThreadpoolCallback(&RequestWork, message, nullptr)) {
      message->Release();
      return HRESULT_FROM_WIN32(GetLastError());
    }
    return S_OK;
  }

  // The control's Initialize: XAML's initialization block.
  HRESULT Initialize(uint8_t* block) {
    auto field = [block](int offset) { return *reinterpret_cast<IUnknown**>(block + offset); };
    host_ = field(kBlockHost);
    sink_ = field(kBlockSink);
    windowless_ = field(kBlockWindowless);
    focus_events_ = field(kBlockFocusEvents);
    hwnd_ = *reinterpret_cast<HWND*>(block + kBlockWindow);
    vw_trace::NoteWindow(hwnd_, "host");
    Line("core: Initialize: window %p, host %p, sink %p, windowless host %p, version %llx", hwnd_, host_.Get(),
         sink_.Get(), windowless_.Get(), *reinterpret_cast<unsigned long long*>(block + kBlockVersion));
    if (!windowless_) {
      // Not XAML: the x-ms-webview element of an HTML app (site.h).
      const vw_site::Client client = {
          this,
          [](void* core, float width, float height) { static_cast<VwCore*>(core)->HtmlSize(width, height); },
          [](void* core, bool active) { static_cast<VwCore*>(core)->S12(active, nullptr, nullptr, nullptr, nullptr, nullptr); },
          [](void* core) { static_cast<VwCore*>(core)->S14(2, nullptr, nullptr, nullptr, nullptr, nullptr); },
          [](void* core, IUnknown* target) {
            static_cast<VwCore*>(core)->S15(target, nullptr, nullptr, nullptr, nullptr, nullptr);
          }};
      site_ = vw_site::Create(host_.Get(), client);
      if (site_) {
        html_ = true;
        windowless_ = site_->windowless();
        focus_events_ = site_->focus_events();
        html_window_ = *reinterpret_cast<HWND*>(block + kBlockCoreWindow);
        Line("core: the host is an HTML app's web view element");
      }
      vw_bridge::SetHtmlHost(html_);
    }
    if (windowless_) {
      // What EdgeHTML does while XAML waits in Initialize: the view's
      // rectangle, the input context, then "no picture yet" (OnProxyUpdate 0,
      // between the host's lock and unlock).
      float view[4] = {};
      CallSlot(windowless_.Get(), 4, static_cast<void*>(view));
      Line("core: view rectangle %.1f,%.1f,%.1f,%.1f", view[0], view[1], view[2], view[3]);
      StartInput();
      float state[16] = {1.0f, 0, 1.0f, 0};
      CallSlot(windowless_.Get(), 8, static_cast<void*>(nullptr), static_cast<void*>(nullptr));
      HRESULT hr = CallSlot(windowless_.Get(), 3, 0, static_cast<void*>(state));
      CallSlot(windowless_.Get(), 9);
      Line("core: OnProxyUpdate(0) = 0x%08lx", hr);
    }
    if (!html_) StartWindowPointers();
    StartKeyboard();
    return S_OK;
  }

  void Uninitialize() {
    Line("core: Uninitialize");
    StopWindowPointers();
    StopKeyboard();
    sink_.Reset();
    host_.Reset();
    windowless_.Reset();
    focus_events_.Reset();
    if (site_) {
      ShowIn(nullptr);
      site_->Detach();
      HtmlPassed();
    }
  }

  // The control's 45: the site an HTML host connects to.
  HRESULT Component(REFIID iid, void** out) {
    if (site_) return site_->QueryComponent(iid, out);
    if (out) *out = nullptr;
    return E_NOINTERFACE;
  }

  void set_scale(float scale) { scale_ = scale; }

  // Engine events, on the XAML thread.
  // The engine's first tab starts at about:blank, which EdgeHTML never
  // reports: about:blank's events are passed on only when XAML asked for it.
  bool Quiet(const char* what, const std::wstring& url) {
    if (url != L"about:blank" || blank_asked_) return false;
    Line("event: %s of the engine's own about:blank: not passed on", what);
    return true;
  }

  // Whether the app lets it go on. |redirect|: a redirect of a navigation
  // already announced, which EdgeHTML announces again too.
  bool NavigationStarting(const std::wstring& url, bool redirect = false) {
    if (Quiet("NavigationStarting", url)) return true;
    if (!sink_) {
      url_ = url;
      return true;
    }
    struct {
      IUri* uri;
      uint64_t rest[7];
    } details = {MakeUri(url), {}};
    struct {
      BOOL cancel;
      uint32_t pad;
      uint64_t rest[7];
    } cancel = {};
    HRESULT hr = CallSlot(sink_.Get(), 3, static_cast<void*>(this), &details, &cancel);
    Line("event: NavigationStarting%s %s = 0x%08lx, cancel %d", redirect ? " (redirect)" : "",
         LogUrl(Utf8(url.c_str())).c_str(), hr, cancel.cancel);
    if (details.uri) details.uri->Release();
    // The page stays where it is after a cancel, and so does its address.
    if (!cancel.cancel) url_ = url;
    return !cancel.cancel;
  }
  void ContentLoading(const std::wstring& url) {
    if (Quiet("ContentLoading", url) || !sink_) return;
    Bstr u(url);
    HRESULT hr = CallSlot(sink_.Get(), 7, static_cast<void*>(this), u.get(), 0u);
    Line("event: ContentLoading = 0x%08lx", hr);
  }
  void DomContentLoaded(const std::wstring& url) {
    if (Quiet("DOMContentLoaded", url) || !sink_) return;
    Bstr u(url);
    HRESULT hr = CallSlot(sink_.Get(), 5, static_cast<void*>(this), u.get(), 0u);
    Line("event: DOMContentLoaded = 0x%08lx", hr);
  }
  void NavigationCompleted(const std::wstring& url, bool success, int32_t status) {
    if (Quiet("NavigationCompleted", url) || !sink_) return;
    // EdgeHTML's: the URI, success, then 0x12 after a success.
    struct {
      IUri* uri;
      uint32_t success;
      uint32_t status;
      uint64_t rest[6];
    } details = {MakeUri(url), success ? 1u : 0u, success ? 0x12u : 0u, {}};
    vw_trace::LogWindows("at NavigationCompleted");
    if (html_) HtmlPassed();
    HRESULT hr = CallSlot(sink_.Get(), 9, static_cast<void*>(this), &details, 0u);
    Line("event: NavigationCompleted success %d (engine status %d) = 0x%08lx", success ? 1 : 0, status, hr);
    if (details.uri) details.uri->Release();
  }
  void ScriptNotify(const std::wstring& url, const std::wstring& value) {
    if (Quiet("ScriptNotify", url) || !sink_) return;
    Bstr u(url);
    // An empty value is still a string.
    BSTR v = SysAllocStringLen(value.data(), static_cast<UINT>(value.size()));
    HRESULT hr = CallSlot(sink_.Get(), 11, static_cast<void*>(this), u.get(), v);
    SysFreeString(v);
    Line("event: ScriptNotify = 0x%08lx", hr);
  }

  // Any thread: a new picture is in XAML's target (EdgeHTML's OnProxyUpdate,
  // between the host's lock and unlock).
  void ProxyUpdate() {
    if (!windowless_) return;
    uint64_t state[8] = {};
    CallSlot(windowless_.Get(), 8, static_cast<void*>(nullptr), static_cast<void*>(nullptr));
    CallSlot(windowless_.Get(), 3, 1, static_cast<void*>(state));
    CallSlot(windowless_.Get(), 9);
  }

 private:
  ~VwCore() {
    if (site_) site_->Release();
  }

  // Which DirectComposition target the engine's picture is in. The engine
  // takes one and keeps to it; a later one (the next web view of the process,
  // or the element connected anew) gets the engine's visual moved to it. Null:
  // the picture is nowhere.
  static void ShowIn(IUnknown* raw) {
    static ComPtr<IDCompositionTarget> current;
    static bool given = false;
    ComPtr<IDCompositionTarget> target;
    if (raw && FAILED(raw->QueryInterface(IID_PPV_ARGS(&target)))) {
      Line("core: the target is not DirectComposition's");
      return;
    }
    if (target == current) return;
    if (!given || !g_api.webview_with_visual) {
      if (!target || !g_api.set_target || !g_core) return;
      g_api.set_target(target.Get(), g_core->scale_);
      given = true;
      current = target;
      return;
    }
    struct Move {
      IDCompositionTarget* from;
      IDCompositionTarget* to;
    } move = {current.Get(), target.Get()};
    HRESULT hr = g_api.webview_with_visual(
        [](void* visual, void* context) -> int32_t {
          const Move* move = static_cast<const Move*>(context);
          if (move->from) move->from->SetRoot(nullptr);
          return move->to ? move->to->SetRoot(static_cast<IDCompositionVisual*>(visual)) : S_OK;
        },
        &move);
    Line("core: the picture %s: 0x%08lx", target ? "moves to another target" : "leaves its target", hr);
    if (hr == E_PENDING && target) g_api.set_target(target.Get(), g_core ? g_core->scale_ : 1.0f);
    current = target;
  }

  // --- the element of an HTML app -----------------------------------------------
  // It gives its size, and a matrix from its own units to the window's pixels.
  // Neither says what the units are: CSS pixels, or the screen's when the page
  // around it is laid out in them. The engine works in the first (its own scale
  // is the display's), and what it paints is made larger by the rest.
  void HtmlMatrix(const float* m, int size) {
    if (!m) return;
    if (size >= 6) {
      Line("core: 16 the element's matrix %.3f %.3f %.3f %.3f %.1f %.1f", m[0], m[1], m[2], m[3], m[4], m[5]);
    } else {
      Line("core: 16 %.3f (%d)", m[0], size);
    }
    if (m[0] < 0.05f || m[0] > 20.0f || m[0] == matrix_scale_) return;
    matrix_scale_ = m[0];
    HtmlLayout();
  }

  void HtmlSize(float width, float height) {
    Line("core: the element is %.1fx%.1f", width, height);
    element_w_ = width;
    element_h_ = height;
    HtmlLayout();
  }

  void HtmlLayout() {
    if (element_w_ <= 0 || element_h_ <= 0) return;
    WF::Rect window = {};
    if (g_core_window) g_core_window->get_Bounds(&window);
    bool screen_pixels = true;
    if (scale_ <= 1.0f || window.Width <= 0) {
      screen_pixels = false;
    } else if (element_w_ > window.Width + 1 || element_h_ > window.Height + 1) {
      screen_pixels = true;
    } else if (matrix_scale_ > 1 + (scale_ - 1) / 2) {
      screen_pixels = false;
    } else if (element_w_ >= window.Width - 1) {
      screen_pixels = false;
    }
    const float by = screen_pixels ? scale_ : 1.0f;
    width_ = element_w_ / by;
    height_ = element_h_ / by;
    Line("core: the element's units are %s (window %.1fx%.1f, scale %.3f, matrix %.3f): %.1fx%.1f to the engine",
         screen_pixels ? "the screen's pixels" : "CSS pixels", window.Width, window.Height, scale_, matrix_scale_,
         width_, height_);
    if (site_) site_->SetVisualScale(by);
    Resize();
    FollowPane();
  }

  // Where the element is in the window, in the window's units.
  void HtmlPlace() {
    float rect[4] = {0, 0, element_w_, element_h_};
    if (!site_ || !site_->ToWindow(rect)) return;
    view_[0] = rect[0] / scale_;
    view_[1] = rect[1] / scale_;
    view_[2] = (rect[0] + rect[2]) / scale_;
    view_[3] = (rect[1] + rect[3]) / scale_;
  }

  // A key message of the element's: for a hardware keyboard, and for the
  // on-screen one's Back and Enter when the system sends them to the element's
  // window and not the app's.
  bool KeyMessage(const MSG& message) {
    if (html_keys_logged_ < 20) {
      ++html_keys_logged_;
      Line("core: 9 key message 0x%x to %p%s", message.message, message.hwnd, typing_ ? " (typing)" : "");
    }
    if (!typing_) return false;
    if (message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN) {
      return KeyDownOnce(static_cast<int32_t>(message.wParam));
    }
    if (message.message == WM_CHAR && message.wParam >= 0x20 && message.wParam != 0x7f && !composing_) {
      SendText(std::wstring(1, static_cast<wchar_t>(message.wParam)));
      return true;
    }
    return false;
  }

  // The same key comes as the app window's event and as the element's message.
  bool KeyDownOnce(int32_t code) {
    const ULONGLONG now = GetTickCount64();
    if (html_ && code == last_key_ && now - last_key_at_ < 15) return last_key_ours_;
    last_key_ = code;
    last_key_at_ = now;
    last_key_ours_ = KeyDown(code);
    return last_key_ours_;
  }

  void HtmlPassed();

  // A slot not done yet. ieproxy.dll's marshaling says which have out
  // parameters: those get zero or null, not what
  // the caller's stack held; an interface asked for is refused.
  HRESULT Unknown(int slot, void* a, void* b, void* c, void* d, void* e, void* f) {
    Line("core: slot %d not known yet (%p, %p, %p, %p, %p, %p)", slot, a, b, c, d, e, f);
    auto zero = [](void* p, size_t bytes) {
      if (p) memset(p, 0, bytes);
    };
    switch (slot) {
      case 13: case 30: case 37:  // (iid, out interface)
        zero(b, sizeof(void*));
        return E_NOTIMPL;
      case 29:  // (IUnknown, iid, out interface)
        zero(c, sizeof(void*));
        return E_NOTIMPL;
      case 42:  // (long, out pointer)
        zero(b, sizeof(void*));
        return E_NOTIMPL;
      case 39:  // (out long, out float)
        zero(a, sizeof(LONG));
        zero(b, sizeof(float));
        return S_OK;
      case 47: case 53:  // (out long)
        zero(a, sizeof(LONG));
        return S_OK;
      default:
        return S_OK;
    }
  }

  void Resize() {
    if (!g_engine_started || width_ <= 0 || height_ <= 0) return;
    const int32_t w = static_cast<int32_t>(width_ * scale_ + 0.5f);
    const int32_t h = static_cast<int32_t>(height_ * scale_ + 0.5f);
    Line("core: engine size %dx%d px", w, h);
    g_api.resize(w, h);
  }

  volatile LONG refs_ = 1;
  // An HTML host's: the site it has instead of a windowless host, its app
  // window, and the element's size and matrix as it gives them.
  vw_site::Adapter* site_ = nullptr;
  bool html_ = false;
  bool html_passed_ = false;
  HWND html_window_ = nullptr;
  float element_w_ = 0;
  float element_h_ = 0;
  float matrix_scale_ = 0;
  int html_keys_logged_ = 0;
  int32_t last_key_ = 0;
  ULONGLONG last_key_at_ = 0;
  bool last_key_ours_ = false;
  ComPtr<IUnknown> host_;
  ComPtr<IUnknown> sink_;
  ComPtr<IUnknown> windowless_;
  HWND hwnd_ = nullptr;
  float scale_ = 1.0f;
  float width_ = 0;
  float height_ = 0;
  std::wstring url_;
  bool blank_asked_ = false;
  bool visible_ = true;
  ComPtr<IUnknown> focus_events_;
  bool focused_ = false;
  float view_[4] = {};
  ULONGLONG pressed_at_ = 0;
  // The keyboard (StartKeyboard): the text services' edit context, the
  // on-screen keyboard, and what the context holds (text_; its first
  // committed_ characters are in the page, the rest is a composition).
  ComPtr<ABI::Windows::UI::Text::Core::ICoreTextEditContext> edit_;
  ComPtr<ABI::Windows::UI::ViewManagement::IInputPane> pane_;
  EventRegistrationToken key_token_ = {};
  bool keyboard_started_ = false;
  bool typing_ = false;
  bool composing_ = false;
  std::wstring text_;
  size_t committed_ = 0;
  ABI::Windows::UI::Text::Core::CoreTextRange selection_ = {};
  ULONGLONG composition_ended_at_ = 0;
  uint32_t last_serial_ = 0;
  int32_t kind_ = -1;
  int text_logged_ = 0;
  // The app window's pointers (StartWindowPointers): the registrations, and
  // the pointers that went down inside the view, followed until they lift.
  bool window_pointers_ = false;
  EventRegistrationToken window_tokens_[4] = {};
  uint32_t tracked_[10] = {};
  int tracked_count_ = 0;
  float origin_x_ = 0;
  float origin_y_ = 0;
  int window_logged_ = 0;
  HANDLE input_ready_ = nullptr;
  // XAML's input source and its thread's dispatcher (RunInput).
  ComPtr<IUnknown> input_source_;
  ComPtr<Core::ICoreDispatcher> input_dispatcher_;
  HANDLE target_ready_ = CreateEventExW(nullptr, nullptr, CREATE_EVENT_MANUAL_RESET, EVENT_ALL_ACCESS);
  int source_logged_ = 0;

 public:
  // --- input: XAML's windowless input context ------------------------------
  // EdgeHTML asks XAML's IWebPlatformWindowlessHost (slot 5) for an input
  // context from a thread of its own, with an input source it made there
  // (Windows.UI's CreateControlInputEx): XAML takes the source's window for
  // the WebView. The thread pumps the source's dispatcher; its pointers go to
  // the engine as touches, once the source has the engine's visual
  // (ICoreInputInterop::SetInputSource, RunInput).
  // The keys go through the app window's text services (StartKeyboard).
  void StartInput() {
    if (!windowless_) return;
    input_ready_ = CreateEventExW(nullptr, nullptr, CREATE_EVENT_MANUAL_RESET, EVENT_ALL_ACCESS);
    AddRef();
    HANDLE thread = CreateThread(nullptr, 0, &VwCore::InputThread, this, 0, nullptr);
    if (!thread) {
      Release();
      return;
    }
    CloseHandle(thread);
    // XAML's Initialize waits, as it does for EdgeHTML's.
    if (WaitForSingleObjectEx(input_ready_, 2000, FALSE) != WAIT_OBJECT_0) {
      Line("input: the context was not made in time");
    }
  }

  float scale() const { return scale_; }

  // XAML handed over its target (slot 15): the input thread may give the
  // engine's visual to the input source now (RunInput).
  void AttachInputSource() {
    if (target_ready_) SetEvent(target_ready_);
  }

  // --- input, the fallback: the app window's pointers ---------------------------
  // Should the input source not get its visual (RunInput), the touches over
  // the view stay with the app's CoreWindow. So the CoreWindow's pointers, on
  // XAML's thread, are watched: one that goes down inside the view goes to
  // the engine as a touch, in the view's pixels, until it lifts. Nothing is
  // marked handled: XAML sees them as before. With the visual given, the
  // touches over the view go to the source and never come here.
  void StartWindowPointers() {
    if (!g_core_window || window_pointers_ || !g_api.input_touch) return;
    using Handler = WF::ITypedEventHandler<Core::CoreWindow*, Core::PointerEventArgs*>;
    auto on = [this](int32_t state) {
      return Microsoft::WRL::Callback<Handler>([this, state](Core::ICoreWindow*, Core::IPointerEventArgs* args) {
        WindowPointer(state, args);
        return S_OK;
      });
    };
    AddRef();
    g_core_window->add_PointerPressed(on(0).Get(), &window_tokens_[0]);
    g_core_window->add_PointerMoved(on(1).Get(), &window_tokens_[1]);
    g_core_window->add_PointerReleased(on(2).Get(), &window_tokens_[2]);
    g_core_window->add_PointerCaptureLost(on(3).Get(), &window_tokens_[3]);
    window_pointers_ = true;
    Line("input: the app window's pointers inside the view go to the engine");
  }

  void StopWindowPointers() {
    if (!window_pointers_) return;
    window_pointers_ = false;
    g_core_window->remove_PointerPressed(window_tokens_[0]);
    g_core_window->remove_PointerMoved(window_tokens_[1]);
    g_core_window->remove_PointerReleased(window_tokens_[2]);
    g_core_window->remove_PointerCaptureLost(window_tokens_[3]);
    Release();
  }

  // --- the keyboard ------------------------------------------------------------
  // EdgeHTML's keys go to its input window, focused; ours is not, so
  // the keyboard is done on XAML's thread as the Venetium app does it, with
  // the text services' own edit context in place of its hidden TextBox (we
  // own no XAML element here): the engine says when the user tapped a field
  // (venetium_w10m_text_input_state), the edit context then takes the focus
  // and the on-screen keyboard comes up; what the keyboard types lands in the
  // context and goes to the engine as text, a composition, or Back for what
  // it takes away. Keys that make no text come from the app window's KeyDown.

  // The WebView takes XAML's focus, as EdgeHTML does when its page is
  // touched (ICoreWebViewFocusEvents slot 3); XAML answers with slot 14 (2).
  void TakeFocus() {
    // An HTML host does not say when the focus leaves the element.
    if ((focused_ && !html_) || !focus_events_) return;
    focused_ = true;
    HRESULT hr = CallSlot(focus_events_.Get(), 3, 1, 0);
    Line("input: focus taken (0x%08lx)", hr);
  }

  void StartKeyboard() {
    namespace TC = ABI::Windows::UI::Text::Core;
    namespace VM = ABI::Windows::UI::ViewManagement;
    using Microsoft::WRL::Callback;
    using Microsoft::WRL::Wrappers::HStringReference;
    if (keyboard_started_ || !g_core_window || !g_api.text_input_state || !g_api.input_text) return;
    ComPtr<TC::ICoreTextServicesManagerStatics> statics;
    ComPtr<TC::ICoreTextServicesManager> manager;
    if (FAILED(RoGetActivationFactory(HStringReference(RuntimeClass_Windows_UI_Text_Core_CoreTextServicesManager).Get(),
                                      IID_PPV_ARGS(&statics))) ||
        FAILED(statics->GetForCurrentView(&manager)) || FAILED(manager->CreateEditContext(&edit_))) {
      Line("input: no edit context: no keyboard");
      return;
    }
    keyboard_started_ = true;
    AddRef();
    edit_->put_InputPaneDisplayPolicy(TC::CoreTextInputPaneDisplayPolicy_Manual);
    EventRegistrationToken token;
    using Ctx = TC::CoreTextEditContext;
    edit_->add_TextRequested(Callback<WF::ITypedEventHandler<Ctx*, TC::CoreTextTextRequestedEventArgs*>>(
        [this](TC::ICoreTextEditContext*, TC::ICoreTextTextRequestedEventArgs* args) {
          ComPtr<TC::ICoreTextTextRequest> request;
          TC::CoreTextRange range = {};
          if (FAILED(args->get_Request(&request)) || FAILED(request->get_Range(&range))) return S_OK;
          const size_t start = Clamp(range.StartCaretPosition, text_.size());
          const size_t end = Clamp(range.EndCaretPosition, text_.size());
          std::wstring part = end > start ? text_.substr(start, end - start) : std::wstring();
          request->put_Text(HStringReference(part.c_str(), static_cast<UINT32>(part.size())).Get());
          return S_OK;
        }).Get(), &token);
    edit_->add_SelectionRequested(Callback<WF::ITypedEventHandler<Ctx*, TC::CoreTextSelectionRequestedEventArgs*>>(
        [this](TC::ICoreTextEditContext*, TC::ICoreTextSelectionRequestedEventArgs* args) {
          ComPtr<TC::ICoreTextSelectionRequest> request;
          if (SUCCEEDED(args->get_Request(&request))) {
            const INT32 size = static_cast<INT32>(text_.size());
            TC::CoreTextRange selection = selection_;
            selection.StartCaretPosition = std::min(std::max(selection.StartCaretPosition, 0), size);
            selection.EndCaretPosition = std::min(std::max(selection.EndCaretPosition, selection.StartCaretPosition), size);
            request->put_Selection(selection);
          }
          return S_OK;
        }).Get(), &token);
    edit_->add_LayoutRequested(Callback<WF::ITypedEventHandler<Ctx*, TC::CoreTextLayoutRequestedEventArgs*>>(
        [this](TC::ICoreTextEditContext*, TC::ICoreTextLayoutRequestedEventArgs* args) {
          ComPtr<TC::ICoreTextLayoutRequest> request;
          ComPtr<TC::ICoreTextLayoutBounds> bounds;
          if (FAILED(args->get_Request(&request)) || FAILED(request->get_LayoutBounds(&bounds))) return S_OK;
          WF::Rect window = {};
          g_core_window->get_Bounds(&window);
          WF::Rect view = {window.X + view_[0], window.Y + view_[1], width_, height_};
          bounds->put_ControlBounds(view);
          bounds->put_TextBounds(view);
          return S_OK;
        }).Get(), &token);
    edit_->add_TextUpdating(Callback<WF::ITypedEventHandler<Ctx*, TC::CoreTextTextUpdatingEventArgs*>>(
        [this](TC::ICoreTextEditContext*, TC::ICoreTextTextUpdatingEventArgs* args) {
          TC::CoreTextRange range = {};
          Microsoft::WRL::Wrappers::HString text;
          args->get_Range(&range);
          args->get_Text(text.GetAddressOf());
          UINT32 length = 0;
          const wchar_t* raw = WindowsGetStringRawBuffer(text.Get(), &length);
          TextUpdating(range.StartCaretPosition, range.EndCaretPosition, std::wstring(raw ? raw : L"", length));
          args->get_NewSelection(&selection_);
          args->put_Result(TC::CoreTextTextUpdatingResult_Succeeded);
          return S_OK;
        }).Get(), &token);
    edit_->add_SelectionUpdating(Callback<WF::ITypedEventHandler<Ctx*, TC::CoreTextSelectionUpdatingEventArgs*>>(
        [this](TC::ICoreTextEditContext*, TC::ICoreTextSelectionUpdatingEventArgs* args) {
          args->get_Selection(&selection_);
          return S_OK;
        }).Get(), &token);
    edit_->add_FormatUpdating(Callback<WF::ITypedEventHandler<Ctx*, TC::CoreTextFormatUpdatingEventArgs*>>(
        [](TC::ICoreTextEditContext*, TC::ICoreTextFormatUpdatingEventArgs*) { return S_OK; }).Get(), &token);
    edit_->add_CompositionStarted(Callback<WF::ITypedEventHandler<Ctx*, TC::CoreTextCompositionStartedEventArgs*>>(
        [this](TC::ICoreTextEditContext*, TC::ICoreTextCompositionStartedEventArgs*) {
          composing_ = true;
          return S_OK;
        }).Get(), &token);
    edit_->add_CompositionCompleted(Callback<WF::ITypedEventHandler<Ctx*, TC::CoreTextCompositionCompletedEventArgs*>>(
        [this](TC::ICoreTextEditContext*, TC::ICoreTextCompositionCompletedEventArgs*) {
          composing_ = false;
          composition_ended_at_ = GetTickCount64();
          CommitRest();
          return S_OK;
        }).Get(), &token);
    edit_->add_FocusRemoved(Callback<WF::ITypedEventHandler<Ctx*, IInspectable*>>(
        [this](TC::ICoreTextEditContext*, IInspectable*) {
          Line("input: the text services took the focus away");
          typing_ = false;
          composing_ = false;
          if (g_api.set_keyboard_inset) g_api.set_keyboard_inset(0);
          return S_OK;
        }).Get(), &token);

    // Keys that make no text.
    g_core_window->add_KeyDown(Callback<WF::ITypedEventHandler<Core::CoreWindow*, Core::KeyEventArgs*>>(
        [this](Core::ICoreWindow*, Core::IKeyEventArgs* args) {
          ABI::Windows::System::VirtualKey key = ABI::Windows::System::VirtualKey_None;
          args->get_VirtualKey(&key);
          if (KeyDownOnce(static_cast<int32_t>(key))) {
            ComPtr<Core::ICoreWindowEventArgs> handled;
            if (SUCCEEDED(args->QueryInterface(IID_PPV_ARGS(&handled)))) handled->put_Handled(TRUE);
          }
          return S_OK;
        }).Get(), &key_token_);

    // The on-screen keyboard covers the bottom of the screen: the engine is
    // told how much of the view, and insets the page (as in the Venetium
    // app); XAML is told not to move the app for it.
    ComPtr<VM::IInputPaneStatics> pane_statics;
    if (SUCCEEDED(RoGetActivationFactory(HStringReference(RuntimeClass_Windows_UI_ViewManagement_InputPane).Get(),
                                         IID_PPV_ARGS(&pane_statics))) &&
        SUCCEEDED(pane_statics->GetForCurrentView(&pane_))) {
      using PaneHandler = WF::ITypedEventHandler<VM::InputPane*, VM::InputPaneVisibilityEventArgs*>;
      pane_->add_Showing(Callback<PaneHandler>([this](VM::IInputPane*, VM::IInputPaneVisibilityEventArgs* args) {
        if (!typing_) return S_OK;
        WF::Rect occluded = {};
        args->get_OccludedRect(&occluded);
        args->put_EnsuredFocusedElementInView(TRUE);
        ReportKeyboard(occluded);
        return S_OK;
      }).Get(), &token);
      pane_->add_Hiding(Callback<PaneHandler>([this](VM::IInputPane*, VM::IInputPaneVisibilityEventArgs* args) {
        if (typing_) args->put_EnsuredFocusedElementInView(TRUE);
        ReportKeyboard(WF::Rect{0, 0, 0, 0});
        return S_OK;
      }).Get(), &token);
    }
    StartFieldWatch();
    Line("input: keyboard ready (edit context, on-screen keyboard%s)", pane_ ? "" : " missing");
  }

  void StopKeyboard() {
    if (!keyboard_started_) return;
    keyboard_started_ = false;
    StopTyping("the WebView goes");
    g_core_window->remove_KeyDown(key_token_);
    edit_.Reset();
    pane_.Reset();
    Release();
  }

  static size_t Clamp(INT32 value, size_t size) {
    return value < 0 ? 0 : static_cast<size_t>(value) > size ? size : static_cast<size_t>(value);
  }

  void SendKey(int32_t vkey, uint32_t modifiers) {
    if (!g_api.input_key) return;
    g_api.input_key(vkey, 1, modifiers);
    g_api.input_key(vkey, 0, modifiers);
  }

  void SendText(const std::wstring& text) {
    // A line break the keyboard types is Enter to the page.
    size_t from = 0;
    for (size_t i = 0; i <= text.size(); ++i) {
      if (i < text.size() && text[i] != L'\r' && text[i] != L'\n') continue;
      if (i > from) {
        g_api.input_text(reinterpret_cast<const uint16_t*>(text.c_str() + from), static_cast<int32_t>(i - from));
      }
      if (i < text.size()) {
        if (!(text[i] == L'\n' && i > 0 && text[i - 1] == L'\r')) SendKey(13, 0);
      }
      from = i + 1;
    }
  }

  // The keyboard replaced [start, end) of the context's text with |text|.
  void TextUpdating(INT32 start_in, INT32 end_in, const std::wstring& text) {
    const size_t start = Clamp(start_in, text_.size());
    const size_t end = std::max(start, Clamp(end_in, text_.size()));
    if (text_logged_ < 40) {
      ++text_logged_;
      Line("input: text [%zu,%zu) of %zu <- %zu chars%s", start, end, text_.size(), text.size(),
           composing_ ? " (composing)" : "");
    }
    if (!typing_) {
      text_.replace(start, end - start, text);
      committed_ = text_.size();
      return;
    }
    // What the page has from |start| on goes, by Back: the change, and the
    // committed text after it, typed again.
    if (start < committed_) {
      for (size_t i = start; i < committed_; ++i) SendKey(8, 0);
    }
    text_.replace(start, end - start, text);
    if (composing_) {
      // The composition is everything from the change on (what was
      // committed after it included: it went by Back above).
      committed_ = std::min(committed_, start);
      std::wstring composition = text_.substr(committed_);
      if (g_api.input_composition) {
        g_api.input_composition(reinterpret_cast<const uint16_t*>(composition.c_str()),
                                static_cast<int32_t>(composition.size()));
      }
    } else {
      SendText(text_.substr(std::min(start, committed_)));
      committed_ = text_.size();
    }
  }

  // A composition ended: what it left is committed.
  void CommitRest() {
    if (!typing_) return;
    std::wstring rest = committed_ < text_.size() ? text_.substr(committed_) : std::wstring();
    if (!rest.empty()) {
      SendText(rest);
    } else if (g_api.input_composition) {
      g_api.input_composition(nullptr, 0);
    }
    committed_ = text_.size();
  }

  // The context's text emptied by us (the page's caret or text changed in a
  // way it cannot follow), and the text services told.
  void ResetText() {
    namespace TC = ABI::Windows::UI::Text::Core;
    const INT32 old = static_cast<INT32>(text_.size());
    text_.clear();
    committed_ = 0;
    selection_ = TC::CoreTextRange{0, 0};
    if (old && edit_) edit_->NotifyTextChanged(TC::CoreTextRange{0, old}, 0, selection_);
  }

  // The keyboard's Back. The text services leave it to the control: the
  // last character goes from the context (and the services are told) and
  // from the page.
  void Back() {
    namespace TC = ABI::Windows::UI::Text::Core;
    const size_t old = text_.size();
    if (old) {
      size_t cut = 1;
      if (old >= 2 && IS_LOW_SURROGATE(text_[old - 1]) && IS_HIGH_SURROGATE(text_[old - 2])) cut = 2;
      text_.resize(old - cut);
      committed_ = std::min(committed_, text_.size());
      const INT32 now = static_cast<INT32>(text_.size());
      selection_ = TC::CoreTextRange{now, now};
      edit_->NotifyTextChanged(TC::CoreTextRange{now, static_cast<INT32>(old)}, 0, selection_);
    }
    SendKey(8, 0);
  }

  bool KeyDown(int32_t code) {
    // An input method's composition takes its own keys (Back, Enter, the
    // arrows), and so do the ones that end it, arriving just after.
    if (!typing_ || composing_) return false;
    if ((code == 8 || code == 13) && GetTickCount64() - composition_ended_at_ < 150) return true;
    auto held = [](ABI::Windows::System::VirtualKey key) {
      Core::CoreVirtualKeyStates state = Core::CoreVirtualKeyStates_None;
      g_core_window->GetKeyState(key, &state);
      return (state & Core::CoreVirtualKeyStates_Down) != 0;
    };
    uint32_t modifiers = 0;
    if (held(ABI::Windows::System::VirtualKey_Shift)) modifiers |= 1;
    if (held(ABI::Windows::System::VirtualKey_Control)) modifiers |= 2;
    if (held(ABI::Windows::System::VirtualKey_Menu)) modifiers |= 4;
    if (text_logged_ < 40 && (code == 8 || code == 9 || code == 13 || (code >= 27 && code <= 46))) {
      ++text_logged_;
      Line("input: key %d (context %zu chars)", code, text_.size());
    }
    if (code == 8) {
      Back();
      return true;
    }
    // Shortcuts (Ctrl+A, C, V, X, Z...) and the keys that move the caret or
    // change the text around it: to the page as keys, and the context starts
    // again from empty, as the page's caret is no longer where it ends.
    const bool shortcut = (modifiers & 6) && ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9'));
    switch (code) {
      case 9: case 13: case 27: case 33: case 34: case 35: case 36:
      case 37: case 38: case 39: case 40: case 46:
        break;
      default:
        if (!shortcut) return false;
    }
    SendKey(code, modifiers);
    ResetText();
    return true;
  }

  void ReportKeyboard(WF::Rect occluded) {
    if (!g_api.set_keyboard_inset) return;
    if (html_) HtmlPlace();
    int32_t pixels = 0;
    if (occluded.Height > 0 && typing_) {
      WF::Rect window = {};
      g_core_window->get_Bounds(&window);
      const float bottom = window.Y + view_[1] + height_;
      const float covered = bottom - occluded.Y;
      if (covered > 0) pixels = static_cast<int32_t>(covered * scale_ + 0.5f);
    }
    Line("input: the keyboard covers %d px of the view", pixels);
    g_api.set_keyboard_inset(pixels);
  }

  // What the keyboard covers, again: the view changed under it.
  void FollowPane() {
    if (!pane_ || !typing_) return;
    WF::Rect occluded = {};
    pane_->get_OccludedRect(&occluded);
    if (occluded.Height > 0) ReportKeyboard(occluded);
  }

  // The edit context takes the focus and the on-screen keyboard is asked for.
  // In an HTML app the element's own window may have the focus, and the text
  // services type into the app's: that one gets it then.
  bool ShowKeyboard() {
    edit_->NotifyFocusEnter();
    boolean shown = FALSE;
    ComPtr<ABI::Windows::UI::ViewManagement::IInputPane2> pane2;
    if (!pane_ || FAILED(pane_.As(&pane2))) return false;
    pane2->TryShow(&shown);
    if (!html_ || !html_window_) return shown != FALSE;
    const FocusFns& focus = FocusFunctions();
    const HWND has = focus.get ? focus.get() : nullptr;
    if (shown && has == html_window_) return true;
    Line("input: the focus is in %p, the app's window is %p", has, html_window_);
    if (!focus.set || has == html_window_) return shown != FALSE;
    edit_->NotifyFocusLeave();
    focus.set(html_window_);
    edit_->NotifyFocusEnter();
    pane2->TryShow(&shown);
    Line("input: the app's window has the focus now (%p): keyboard %s", focus.get ? focus.get() : nullptr,
         shown ? "shown" : "refused");
    return shown != FALSE;
  }

  void SetInputScope(int32_t kind) {
    namespace TC = ABI::Windows::UI::Text::Core;
    if (kind == kind_) return;
    kind_ = kind;
    TC::CoreTextInputScope scope = TC::CoreTextInputScope_Default;
    switch (kind) {
      case 2: scope = TC::CoreTextInputScope_Password; break;
      case 3: scope = TC::CoreTextInputScope_Search; break;
      case 4: scope = TC::CoreTextInputScope_EmailAddress; break;
      case 5: scope = TC::CoreTextInputScope_Number; break;
      case 6: scope = TC::CoreTextInputScope_TelephoneNumber; break;
      case 7: scope = TC::CoreTextInputScope_Url; break;
      default: break;
    }
    edit_->put_InputScope(scope);
  }

  // The engine's field state changed (StartFieldWatch).
  void FollowTextInput(uint32_t state) {
    namespace TC = ABI::Windows::UI::Text::Core;
    if (!keyboard_started_) return;
    const int32_t kind = static_cast<int32_t>(state & 0x7f);
    const bool wanted = kind && (state & 0x80);
    const uint32_t serial = state >> 8;
    Line("input: field state: kind %d, keyboard %s, request %u%s", kind, wanted ? "wanted" : "not wanted", serial,
         typing_ ? " (typing)" : "");
    if (wanted && serial != last_serial_) {
      last_serial_ = serial;
      // A new field, or the same one tapped again (its caret moved): the
      // context starts empty. The same kind of field keeps the context's
      // focus and the keyboard as they are; another kind gets them anew, for
      // its keyboard layout.
      ResetText();
      if (typing_ && kind == kind_ && !composing_) {
        TakeFocus();
        Line("input: field %d tapped again: the context starts over", kind);
        return;
      }
      if (typing_) edit_->NotifyFocusLeave();
      composing_ = false;
      kind_ = -1;
      SetInputScope(kind);
      typing_ = true;
      TakeFocus();
      const bool shown = ShowKeyboard();
      Line("input: field %d tapped: typing, keyboard %s", kind, shown ? "shown" : "refused");
      if (pane_) {
        WF::Rect occluded = {};
        pane_->get_OccludedRect(&occluded);
        if (occluded.Height > 0) ReportKeyboard(occluded);
      }
    } else if (!wanted && typing_) {
      StopTyping("the page's field lost the focus");
    } else if (typing_ && kind && kind != kind_) {
      // Another kind of field took the focus with the keyboard up (the page
      // asks for no keyboard then: it is up already). The keyboard reads the
      // layout when the context takes the focus: so the context lets it go,
      // gets the new kind, and takes it again.
      ResetText();
      composing_ = false;
      edit_->NotifyFocusLeave();
      SetInputScope(kind);
      const bool shown = ShowKeyboard();
      Line("input: field %d now: the keyboard takes its layout (%s)", kind, shown ? "shown" : "refused");
    }
  }

  void StopTyping(const char* why) {
    if (!typing_) return;
    typing_ = false;
    composing_ = false;
    Line("input: typing ends: %s", why);
    if (edit_) edit_->NotifyFocusLeave();
    ComPtr<ABI::Windows::UI::ViewManagement::IInputPane2> pane2;
    boolean hidden = FALSE;
    if (pane_ && SUCCEEDED(pane_.As(&pane2))) pane2->TryHide(&hidden);
    if (g_api.set_keyboard_inset) g_api.set_keyboard_inset(0);
  }

  // The engine's field state is looked at ten times a second (the Venetium
  // app looks at every frame); a change goes to the XAML thread.
  static void StartFieldWatch() {
    static volatile LONG started = 0;
    if (InterlockedExchange(&started, 1)) return;
    HANDLE thread = CreateThread(nullptr, 0, [](void*) -> DWORD {
      uint32_t last = 0;
      for (;;) {
        Sleep(100);
        const uint32_t state = g_api.text_input_state();
        if (state == last) continue;
        last = state;
        PostToUi([state]() {
          if (g_core) g_core->FollowTextInput(state);
        });
      }
    }, nullptr, 0, nullptr);
    if (thread) CloseHandle(thread);
  }

  int Tracked(uint32_t id) const {
    for (int i = 0; i < tracked_count_; ++i) {
      if (tracked_[i] == id) return i;
    }
    return -1;
  }

  void WindowPointer(int32_t state, Core::IPointerEventArgs* args) {
    ComPtr<ABI::Windows::UI::Input::IPointerPoint> point;
    if (FAILED(args->get_CurrentPoint(&point)) || !point) return;
    UINT32 id = 0;
    WF::Point at = {};
    point->get_PointerId(&id);
    point->get_Position(&at);
    int index = Tracked(id);
    if (state == 0) {
      if (!visible_ || width_ <= 0 || height_ <= 0) return;
      // The view's place in the window, from XAML (left, top, right,
      // bottom); while XAML has none, the window's corner.
      float view[4] = {};
      if (html_) {
        HtmlPlace();
        memcpy(view, view_, sizeof(view));
      } else if (windowless_) {
        CallSlot(windowless_.Get(), 4, static_cast<void*>(view));
      }
      const float left = view[2] > view[0] ? view[0] : 0;
      const float top = view[3] > view[1] ? view[1] : 0;
      const bool inside = at.X >= left && at.Y >= top && at.X < left + width_ && at.Y < top + height_;
      if (window_logged_ < 6) {
        ++window_logged_;
        Line("input: window pointer %u down at %.1f,%.1f; view %.1f,%.1f,%.1f,%.1f, size %.1fx%.1f: %s", id, at.X,
             at.Y, view[0], view[1], view[2], view[3], width_, height_, inside ? "the engine's" : "not ours");
      }
      if (!inside) return;
      origin_x_ = left;
      origin_y_ = top;
      view_[0] = view[0];
      view_[1] = view[1];
      view_[2] = view[2];
      view_[3] = view[3];
      pressed_at_ = GetTickCount64();
      TakeFocus();
      if (index < 0 && tracked_count_ < static_cast<int>(ARRAYSIZE(tracked_))) {
        index = tracked_count_++;
        tracked_[index] = id;
      }
    } else if (index < 0) {
      return;
    }
    const int32_t x = static_cast<int32_t>((at.X - origin_x_) * scale_ + 0.5f);
    const int32_t y = static_cast<int32_t>((at.Y - origin_y_) * scale_ + 0.5f);
    g_api.input_touch(static_cast<int32_t>(id), state, x, y, 0);
    if (state >= 2 && index >= 0) {
      tracked_[index] = tracked_[--tracked_count_];
      if (window_logged_ < 12) {
        ++window_logged_;
        Line("input: window pointer %u %s at %d,%d px", id, state == 2 ? "up" : "lost", x, y);
      }
    }
  }

 private:
  static DWORD WINAPI InputThread(void* param) {
    VwCore* core = static_cast<VwCore*>(param);
    RoInitialize(RO_INIT_MULTITHREADED);
    core->RunInput();
    core->Release();
    return 0;
  }

  // Windows.UI focuses a control input's window on every press (15254: the
  // object's field kInputFocusOnPress, 1 for CreateControlInputEx's kind,
  // then SetFocus(kInputWindow) in its window procedure). EdgeHTML wants that: its keys
  // come to that window. Ours come through the app window's text services
  // (StartKeyboard), which want the CoreWindow focused: so the field is set
  // to 0, if this is the build it is known for.
  static void KeepFocusOnPress(IUnknown* source, HWND window) {
    uint8_t* object = reinterpret_cast<uint8_t*>(source);
    HMODULE ui = GetModuleHandleW(L"Windows.UI.dll");
    if (ui && *reinterpret_cast<void**>(object) == reinterpret_cast<uint8_t*>(ui) + kInputVtable &&
        *reinterpret_cast<int32_t*>(object + kInputFocusOnPress) == 1 &&
        *reinterpret_cast<HWND*>(object + kInputWindow) == window) {
      *reinterpret_cast<int32_t*>(object + kInputFocusOnPress) = 0;
      Line("input: the input window no longer takes the focus on a press");
    } else {
      Line("input: not the Windows.UI the input window's focus is known for (vtable RVA %llx, +%x = %d, +%x = %p): "
           "it takes the focus on a press",
           ui ? static_cast<unsigned long long>(*reinterpret_cast<uint8_t**>(object) - reinterpret_cast<uint8_t*>(ui)) : 0ull,
           kInputFocusOnPress, *reinterpret_cast<int32_t*>(object + kInputFocusOnPress), kInputWindow,
           *reinterpret_cast<void**>(object + kInputWindow));
    }
  }

  void RunInput() {
    // The source is made here, on this thread, for the app's CoreWindow
    // (Windows.UI's CreateControlInputEx, as EdgeHTML does): made without a
    // window, as XAML would, it needs the thread's own CoreWindow, which a
    // thread of ours has not (E_UNEXPECTED).
    using CreateFn = HRESULT(WINAPI*)(IUnknown*, REFIID, void**);
    ComPtr<IUnknown> made;
    HMODULE ui = GetModuleHandleW(L"Windows.UI.dll");
    auto create = ui ? reinterpret_cast<CreateFn>(GetProcAddress(ui, "CreateControlInputEx")) : nullptr;
    HRESULT made_hr = create && g_core_window ? create(g_core_window.Get(), IID_PPV_ARGS(&made)) : E_NOTIMPL;
    Line("input: CreateControlInputEx = 0x%08lx, %p", made_hr, made.Get());
    struct {
      IUnknown* source;
      HWND window;
      uint64_t rest[10];
    } context = {};
    context.source = made.Get();
    HRESULT hr = CallSlot(windowless_.Get(), 5, 1, static_cast<void*>(&context));
    Line("input: XAML's CreateInputContext = 0x%08lx, source %p, window %p", hr, context.source, context.window);
    vw_trace::NoteWindow(context.window, "input");
    SetEvent(input_ready_);
    if (FAILED(hr) || !context.source) return;
    KeepFocusOnPress(context.source, context.window);
    ComPtr<IUnknown> source(context.source);
    ComPtr<Core::ICoreInputSourceBase> base;
    ComPtr<Core::ICorePointerInputSource> pointers;
    ComPtr<Core::ICoreDispatcher> dispatcher;
    if (FAILED(source.As(&base)) || FAILED(base->get_Dispatcher(&dispatcher)) || !dispatcher ||
        FAILED(source.As(&pointers))) {
      Line("input: the context's source has no dispatcher or pointers");
      return;
    }
    input_source_ = source;
    input_dispatcher_ = dispatcher;
    using Handler = WF::ITypedEventHandler<IInspectable*, Core::PointerEventArgs*>;
    auto on = [this](int32_t state) {
      return Microsoft::WRL::Callback<Handler>([this, state](IInspectable*, Core::IPointerEventArgs* args) -> HRESULT {
        ComPtr<ABI::Windows::UI::Input::IPointerPoint> point;
        if (FAILED(args->get_CurrentPoint(&point)) || !point) return S_OK;
        UINT32 id = 0;
        WF::Point at = {};
        point->get_PointerId(&id);
        point->get_Position(&at);
        const int32_t x = static_cast<int32_t>(at.X * scale_ + 0.5f);
        const int32_t y = static_cast<int32_t>(at.Y * scale_ + 0.5f);
        if (state != 1 && source_logged_ < 12) {
          ++source_logged_;
          Line("input: source pointer %u %s at %.1f,%.1f (%d,%d px)", id,
               state == 0 ? "down" : state == 2 ? "up" : "cancel", at.X, at.Y, x, y);
        }
        g_api.input_touch(static_cast<int32_t>(id), state, x, y, 0);
        if (state == 0) {
          // The WebView, touched, takes XAML's focus (on XAML's thread).
          PostToUi([]() {
            if (g_core) g_core->TakeFocus();
          });
        }
        ComPtr<Core::ICoreWindowEventArgs> handled;
        if (SUCCEEDED(args->QueryInterface(IID_PPV_ARGS(&handled)))) handled->put_Handled(TRUE);
        return S_OK;
      });
    };
    EventRegistrationToken token;
    pointers->add_PointerPressed(on(0).Get(), &token);
    pointers->add_PointerMoved(on(1).Get(), &token);
    pointers->add_PointerReleased(on(2).Get(), &token);
    pointers->add_PointerCaptureLost(on(3).Get(), &token);
    Line("input: pointers from XAML's input source go to the engine");
    // The engine's visual, root of XAML's target, becomes the input source's
    // (ICoreInputInterop::SetInputSource) on this thread, as EdgeHTML does
    // it: the system then sends the touches over the picture to the source's
    // window, and they come to the pointer events above. Until XAML hands the
    // target over, this thread's events are seen to meanwhile.
    while (WaitForSingleObjectEx(target_ready_, 15, FALSE) == WAIT_TIMEOUT) {
      dispatcher->ProcessEvents(Core::CoreProcessEventsOption_ProcessAllIfPresent);
    }
    ComPtr<ICoreInputInteropVw> interop;
    HRESULT attached = source.As(&interop);
    if (SUCCEEDED(attached) && g_api.webview_with_visual) {
      attached = g_api.webview_with_visual(
          [](void* visual, void* context) -> int32_t {
            return static_cast<ICoreInputInteropVw*>(context)->SetInputSource(static_cast<IUnknown*>(visual));
          },
          interop.Get());
    }
    Line("input: the engine's visual is the input source's: 0x%08lx", attached);
    if (FAILED(attached) && html_) {
      PostToUi([]() {
        if (g_core) g_core->StartWindowPointers();
      });
    }
    dispatcher->ProcessEvents(Core::CoreProcessEventsOption_ProcessUntilQuit);
    Line("input: the source's dispatcher has quit");
  }
};

#undef VW_UNKNOWN_SLOT

// --- the control: 46 slots, as Microsoft's EdgeManager lays them out ---------

#define VW_FORWARD(k, m)                                                                     \
  virtual HRESULT STDMETHODCALLTYPE C##k(void* a, void* b, void* c, void* d, void* e, void* f) { \
    return CallSlot(core_, m, a, b, c, d, e, f);                                            \
  }

class VwControl {
 public:
  virtual HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) {
    if (IsEqualGUID(iid, IID_IUnknown) || IsEqualGUID(iid, kIidControl)) {
      *out = this;
      AddRef();
      return S_OK;
    }
    wchar_t text[64];
    StringFromGUID2(iid, text, 64);
    Line("control: QI %s: no", Utf8(text).c_str());
    *out = nullptr;
    return E_NOINTERFACE;
  }
  virtual ULONG STDMETHODCALLTYPE AddRef() { return InterlockedIncrement(&refs_); }
  virtual ULONG STDMETHODCALLTYPE Release() {
    ULONG n = InterlockedDecrement(&refs_);
    if (!n) delete this;
    return n;
  }
  VW_FORWARD(3, 3)
  VW_FORWARD(4, 4)
  VW_FORWARD(5, 5)
  VW_FORWARD(6, 6)
  virtual HRESULT STDMETHODCALLTYPE C7(uint8_t* block) {
    Line("control: 7 Initialize");
    return core_->Initialize(block);
  }
  virtual HRESULT STDMETHODCALLTYPE C8() {
    Line("control: 8 Uninitialize");
    core_->Uninitialize();
    return S_OK;
  }
  VW_FORWARD(9, 9)
  VW_FORWARD(10, 11)
  VW_FORWARD(11, 13)
  VW_FORWARD(12, 16)
  VW_FORWARD(13, 17)
  VW_FORWARD(14, 18)
  VW_FORWARD(15, 19)
  VW_FORWARD(16, 20)
  VW_FORWARD(17, 21)
  VW_FORWARD(18, 22)
  VW_FORWARD(19, 23)
  VW_FORWARD(20, 24)
  VW_FORWARD(21, 25)
  VW_FORWARD(22, 26)
  VW_FORWARD(23, 27)
  VW_FORWARD(24, 28)
  VW_FORWARD(25, 29)
  VW_FORWARD(26, 30)
  VW_FORWARD(27, 31)
  VW_FORWARD(28, 32)
  VW_FORWARD(29, 33)
  VW_FORWARD(30, 34)
  VW_FORWARD(31, 35)
  VW_FORWARD(32, 36)
  VW_FORWARD(33, 37)
  VW_FORWARD(34, 38)
  VW_FORWARD(35, 39)
  VW_FORWARD(36, 40)
  VW_FORWARD(37, 41)
  VW_FORWARD(38, 42)
  VW_FORWARD(39, 43)
  VW_FORWARD(40, 44)
  VW_FORWARD(41, 45)
  VW_FORWARD(42, 46)
  VW_FORWARD(43, 47)
  virtual HRESULT STDMETHODCALLTYPE C44(void** out) {
    Line("control: 44 GetCoreWebView");
    if (!out) return E_POINTER;
    core_->AddRef();
    *out = core_;
    return S_OK;
  }
  virtual HRESULT STDMETHODCALLTYPE C45(REFIID iid, void** out) {
    HRESULT hr = core_->Component(iid, out);
    Line("control: 45 QueryComponent = 0x%08lx", hr);
    return hr;
  }

  explicit VwControl(VwCore* core) : core_(core) {}

 private:
  ~VwControl() {
    if (g_core == core_) {
      g_core = nullptr;
      InterlockedExchange(&g_busy, 0);
    }
    core_->Release();
  }

  volatile LONG refs_ = 1;
  VwCore* core_;
};

#undef VW_FORWARD

// --- engine events: engine threads -> the XAML thread --------------------------

void EngineLog(const char* line) { Line("engine: %s", line); }

template <typename F>
void OnUi(F f) {
  PostToUi([f]() {
    if (g_core) f(g_core);
  });
}

void EvNavigationStarting(int32_t, const char* url) {
  std::wstring u = HostUrl(url);
  OnUi([u](VwCore* core) { core->NavigationStarting(u); });
}
// The engine holds this request until the reply, so there is one in every
// case: without a WebView, or a thread to ask on, it goes on.
void EvNavigationAsk(int32_t tab, int32_t request, const char* url, int32_t redirect) {
  if (g_app && g_app->navigation_starting && !g_app->navigation_starting(tab, url, redirect)) {
    g_api.navigation_reply(request, 0);
    return;
  }
  std::wstring u = HostUrl(url);
  bool posted = PostToUi([u, request, redirect]() {
    bool allow = !g_core || g_core->NavigationStarting(u, redirect != 0);
    g_api.navigation_reply(request, allow ? 1 : 0);
  });
  if (!posted) g_api.navigation_reply(request, 1);
}
void EvContentLoading(int32_t, const char* url) {
  std::wstring u = HostUrl(url);
  OnUi([u](VwCore* core) { core->ContentLoading(u); });
}
void EvDomContentLoaded(int32_t tab, const char* url) {
  if (g_app && g_app->dom_content_loaded) g_app->dom_content_loaded(tab, url);
  std::wstring u = HostUrl(url);
  OnUi([u](VwCore* core) { core->DomContentLoaded(u); });
}
void EvNavigationCompleted(int32_t tab, const char* url, int32_t success, int32_t status) {
  if (g_app && g_app->navigation_completed) g_app->navigation_completed(tab, url, success, status);
  std::wstring u = HostUrl(url);
  OnUi([u, success, status](VwCore* core) { core->NavigationCompleted(u, success != 0, status); });
}
void EvScriptNotify(int32_t, const char* url, const char* value) {
  std::wstring u = HostUrl(url), v = Wide(value);
  OnUi([u, v](VwCore* core) { core->ScriptNotify(u, v); });
}
void EvScriptResult(int32_t request, int32_t ok, const char* result) {
  std::wstring r = Wide(result);
  Line("engine: script %d -> %s %s", request, ok ? "ok" : "error", result ? result : "");
  PostToUi([request, ok, r]() {
    auto it = g_scripts.find(request);
    if (it == g_scripts.end()) return;
    ComPtr<ScriptOperation> op = it->second;
    g_scripts.erase(it);
    op->Complete(ok != 0, r);
  });
}
void EvTargetChanged() {
  VwCore* core = g_core;
  if (core) core->ProxyUpdate();
}

void EvTabState(int32_t tab, const char* url, const char* title, float progress, int32_t loading, int32_t can_back,
                int32_t can_forward, int32_t secure) {
  if (g_app && g_app->events && g_app->events->tab_state) {
    g_app->events->tab_state(tab, url, title, progress, loading, can_back, can_forward, secure);
  }
  if (tab != kTab) return;
  InterlockedExchange(&g_can_back, can_back ? 1 : 0);
  InterlockedExchange(&g_can_forward, can_forward ? 1 : 0);
  std::wstring t = Wide(title ? title : "");
  AcquireSRWLockExclusive(&g_title_lock);
  g_title = t;
  ReleaseSRWLockExclusive(&g_title_lock);
}

// --- ms-local-stream: the app's resolver ----------------------------------------
// The engine asks (its UI thread) for an ms-local-stream: URL of a page
// that NavigateToLocalStreamUri opened. The app's IUriToStreamResolver is
// asked on a pool thread -- it is the app's code, asynchronous, and may take
// its time -- and what its stream holds goes back to the engine.

// A MIME type by the path's extension; a path without one is a page.
const char* MimeFor(const std::string& url) {
  std::string path = url.substr(0, url.find_first_of("?#"));
  size_t slash = path.find_last_of('/');
  size_t dot = path.find_last_of('.');
  if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return "text/html";
  std::string ext = path.substr(dot + 1);
  for (char& c : ext) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
  static const struct {
    const char* ext;
    const char* mime;
  } kTypes[] = {
      {"html", "text/html"}, {"htm", "text/html"}, {"js", "text/javascript"}, {"mjs", "text/javascript"},
      {"css", "text/css"}, {"json", "application/json"}, {"xml", "text/xml"}, {"txt", "text/plain"},
      {"svg", "image/svg+xml"}, {"png", "image/png"}, {"jpg", "image/jpeg"}, {"jpeg", "image/jpeg"},
      {"gif", "image/gif"}, {"webp", "image/webp"}, {"bmp", "image/bmp"}, {"ico", "image/x-icon"},
      {"woff", "font/woff"}, {"woff2", "font/woff2"}, {"ttf", "font/ttf"}, {"otf", "font/otf"},
      {"mp4", "video/mp4"}, {"mp3", "audio/mpeg"}, {"wasm", "application/wasm"},
  };
  for (const auto& type : kTypes) {
    if (ext == type.ext) return type.mime;
  }
  return "";
}

// Waits on this (pool) thread for an asynchronous operation of the app's.
template <typename TResult, typename TOperation>
HRESULT Await(TOperation* operation) {
  using Handler = WF::IAsyncOperationCompletedHandler<TResult>;
  HANDLE done = CreateEventExW(nullptr, nullptr, CREATE_EVENT_MANUAL_RESET, EVENT_ALL_ACCESS);
  if (!done) return HRESULT_FROM_WIN32(GetLastError());
  auto handler = Microsoft::WRL::Callback<Microsoft::WRL::Implements<
      Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, Handler, Microsoft::WRL::FtmBase>>(
      [done](auto*, auto) {
        SetEvent(done);
        return S_OK;
      });
  HRESULT hr = operation->put_Completed(handler.Get());
  if (SUCCEEDED(hr) && WaitForSingleObjectEx(done, 30000, FALSE) != WAIT_OBJECT_0) {
    hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
  }
  CloseHandle(done);
  if (FAILED(hr)) return hr;
  ComPtr<WF::IAsyncInfo> info;
  if (FAILED(operation->QueryInterface(IID_PPV_ARGS(&info)))) return E_NOINTERFACE;
  ABI::Windows::Foundation::AsyncStatus status = ABI::Windows::Foundation::AsyncStatus::Started;
  info->get_Status(&status);
  if (status == ABI::Windows::Foundation::AsyncStatus::Completed) return S_OK;
  HRESULT error = E_FAIL;
  info->get_ErrorCode(&error);
  return FAILED(error) ? error : E_ABORT;
}

HRESULT MakeRuntimeUri(const std::wstring& text, WF::IUriRuntimeClass** uri) {
  using Microsoft::WRL::Wrappers::HStringReference;
  ComPtr<WF::IUriRuntimeClassFactory> uris;
  HRESULT hr = RoGetActivationFactory(HStringReference(RuntimeClass_Windows_Foundation_Uri).Get(), IID_PPV_ARGS(&uris));
  if (FAILED(hr)) return hr;
  return uris->CreateUri(HStringReference(text.c_str(), static_cast<UINT32>(text.size())).Get(), uri);
}

// A file of the app's own (OwnUrl): ms-appx-web: and ms-appx: are both its
// package, through the resource system (a name stands for the variant for the
// screen and the language), ms-appdata: its data folders.
HRESULT OpenOwnFile(const std::string& scheme, const std::string& package, const std::string& rest,
                    ABI::Windows::Storage::Streams::IInputStream** out) {
  namespace WS = ABI::Windows::Storage;
  using Microsoft::WRL::Wrappers::HStringReference;
  const bool data = scheme == "ms-appdata";
  std::string text = data ? "ms-appdata://" : "ms-appx://";
  if (!data && package != PackageName()) text += package;
  text += rest.substr(0, rest.find_first_of("?#"));
  ComPtr<WF::IUriRuntimeClass> uri;
  HRESULT hr = MakeRuntimeUri(Wide(text.c_str()), &uri);
  if (FAILED(hr)) return hr;
  ComPtr<WS::IStorageFileStatics> files;
  hr = RoGetActivationFactory(HStringReference(RuntimeClass_Windows_Storage_StorageFile).Get(), IID_PPV_ARGS(&files));
  if (FAILED(hr)) return hr;
  ComPtr<WF::IAsyncOperation<WS::StorageFile*>> found;
  hr = files->GetFileFromApplicationUriAsync(uri.Get(), &found);
  if (SUCCEEDED(hr)) hr = Await<WS::StorageFile*>(found.Get());
  ComPtr<WS::IStorageFile> file;
  if (SUCCEEDED(hr)) hr = found->GetResults(&file);
  if (FAILED(hr) || !file) return FAILED(hr) ? hr : E_POINTER;
  ComPtr<WF::IAsyncOperation<WS::Streams::IRandomAccessStream*>> opened;
  hr = file->OpenAsync(WS::FileAccessMode_Read, &opened);
  if (SUCCEEDED(hr)) hr = Await<WS::Streams::IRandomAccessStream*>(opened.Get());
  ComPtr<WS::Streams::IRandomAccessStream> stream;
  if (SUCCEEDED(hr)) hr = opened->GetResults(&stream);
  if (FAILED(hr) || !stream) return FAILED(hr) ? hr : E_POINTER;
  return stream->GetInputStreamAt(0, out);
}

struct LocalStreamJob {
  int32_t request;
  std::string url;
};
volatile LONG g_local_stream_logged = 0;

void CALLBACK LocalStreamWork(PTP_CALLBACK_INSTANCE, void* raw) {
  namespace Streams = ABI::Windows::Storage::Streams;
  using Microsoft::WRL::Wrappers::HStringReference;
  std::unique_ptr<LocalStreamJob> job(static_cast<LocalStreamJob*>(raw));
  HRESULT init = RoInitialize(RO_INIT_MULTITHREADED);
  std::string bytes;
  HRESULT hr = S_OK;
  ComPtr<ABI::Windows::Web::IUriToStreamResolver> resolver;
  AcquireSRWLockShared(&g_resolver_lock);
  resolver = g_resolver;
  ReleaseSRWLockShared(&g_resolver_lock);
  std::string scheme, package, rest;
  const bool own = OwnUrl(job->url, &scheme, &package, &rest);
  do {
    ComPtr<Streams::IInputStream> stream;
    if (own) {
      hr = OpenOwnFile(scheme, package, rest, &stream);
      if (FAILED(hr)) break;
    } else if (!resolver) {
      hr = E_NOT_VALID_STATE;
      break;
    } else {
      ComPtr<WF::IUriRuntimeClass> uri;
      hr = MakeRuntimeUri(Wide(job->url.c_str()), &uri);
      if (FAILED(hr)) break;
      ComPtr<WF::IAsyncOperation<Streams::IInputStream*>> asked;
      hr = resolver->UriToStreamAsync(uri.Get(), &asked);
      if (FAILED(hr)) break;
      hr = Await<Streams::IInputStream*>(asked.Get());
      if (FAILED(hr)) break;
      hr = asked->GetResults(&stream);
      if (FAILED(hr) || !stream) {
        hr = FAILED(hr) ? hr : E_POINTER;
        break;
      }
    }
    ComPtr<Streams::IDataReaderFactory> readers;
    hr = RoGetActivationFactory(HStringReference(RuntimeClass_Windows_Storage_Streams_DataReader).Get(),
                                IID_PPV_ARGS(&readers));
    if (FAILED(hr)) break;
    ComPtr<Streams::IDataReader> reader;
    hr = readers->CreateDataReader(stream.Get(), &reader);
    if (FAILED(hr)) break;
    for (;;) {
      ComPtr<WF::IAsyncOperation<UINT32>> load;
      hr = reader->LoadAsync(64 * 1024, &load);
      if (FAILED(hr)) break;
      hr = Await<UINT32>(load.Get());
      if (FAILED(hr)) break;
      UINT32 count = 0;
      load->GetResults(&count);
      if (!count) break;
      size_t old = bytes.size();
      bytes.resize(old + count);
      hr = reader->ReadBytes(count, reinterpret_cast<BYTE*>(&bytes[old]));
      if (FAILED(hr)) break;
    }
  } while (false);
  const int32_t status = SUCCEEDED(hr) ? 200 : 404;
  const char* mime = MimeFor(job->url);
  if (own && (!strcmp(mime, "text/html") || !strcmp(mime, "text/css"))) bytes = OwnReferences(std::move(bytes), true);
  if (InterlockedIncrement(&g_local_stream_logged) <= 60) {
    Line("local stream %d %s: %d, %u bytes (0x%08lx)", job->request, job->url.c_str(), status,
         static_cast<unsigned>(bytes.size()), hr);
  }
  if (g_api.webview_resource_done) {
    g_api.webview_resource_done(job->request, status, mime, bytes.data(),
                                static_cast<uint32_t>(bytes.size()));
  }
  if (SUCCEEDED(init)) RoUninitialize();
}

void EvResourceRequested(int32_t request, const char* url) {
  auto* job = new LocalStreamJob{request, url ? url : ""};
  if (!TrySubmitThreadpoolCallback(&LocalStreamWork, job, nullptr)) {
    delete job;
    if (g_api.webview_resource_done) g_api.webview_resource_done(request, 503, "", nullptr, 0);
  }
}

// --- NavigateWithHttpRequestMessage ---------------------------------------------------

template <typename TOperation, typename THandler>
HRESULT AwaitWithProgress(TOperation* operation) {
  HANDLE done = CreateEventExW(nullptr, nullptr, CREATE_EVENT_MANUAL_RESET, EVENT_ALL_ACCESS);
  if (!done) return HRESULT_FROM_WIN32(GetLastError());
  auto handler = Microsoft::WRL::Callback<Microsoft::WRL::Implements<
      Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, THandler, Microsoft::WRL::FtmBase>>(
      [done](auto*, auto) {
        SetEvent(done);
        return S_OK;
      });
  HRESULT hr = operation->put_Completed(handler.Get());
  if (SUCCEEDED(hr) && WaitForSingleObjectEx(done, 30000, FALSE) != WAIT_OBJECT_0) {
    hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
  }
  CloseHandle(done);
  if (FAILED(hr)) return hr;
  ComPtr<WF::IAsyncInfo> info;
  if (FAILED(operation->QueryInterface(IID_PPV_ARGS(&info)))) return E_NOINTERFACE;
  WF::AsyncStatus status = WF::AsyncStatus::Started;
  info->get_Status(&status);
  if (status == WF::AsyncStatus::Completed) return S_OK;
  HRESULT error = E_FAIL;
  info->get_ErrorCode(&error);
  return FAILED(error) ? error : E_ABORT;
}

// "Name: value" lines of a header collection.
void AppendHeaders(IUnknown* collection, std::string* out) {
  ComPtr<__FIIterable_1___FIKeyValuePair_2_HSTRING_HSTRING> pairs;
  if (!collection || FAILED(collection->QueryInterface(IID_PPV_ARGS(&pairs)))) return;
  ComPtr<__FIIterator_1___FIKeyValuePair_2_HSTRING_HSTRING> it;
  if (FAILED(pairs->First(&it))) return;
  boolean has = 0;
  it->get_HasCurrent(&has);
  while (has) {
    ComPtr<__FIKeyValuePair_2_HSTRING_HSTRING> pair;
    if (SUCCEEDED(it->get_Current(&pair))) {
      HSTRING key = nullptr, value = nullptr;
      pair->get_Key(&key);
      pair->get_Value(&value);
      UINT32 kn = 0, vn = 0;
      const wchar_t* k = WindowsGetStringRawBuffer(key, &kn);
      const wchar_t* v = WindowsGetStringRawBuffer(value, &vn);
      *out += Utf8(k, static_cast<int>(kn)) + ": " + Utf8(v, static_cast<int>(vn)) + "\r\n";
      WindowsDeleteString(key);
      WindowsDeleteString(value);
    }
    if (FAILED(it->MoveNext(&has))) break;
  }
}

void CALLBACK RequestWork(PTP_CALLBACK_INSTANCE, void* raw) {
  namespace Http = ABI::Windows::Web::Http;
  ComPtr<IUnknown> message;
  message.Attach(static_cast<IUnknown*>(raw));
  HRESULT init = RoInitialize(RO_INIT_MULTITHREADED);
  std::string url, method = "GET", headers, body;
  HRESULT hr = S_OK;
  do {
    ComPtr<Http::IHttpRequestMessage> request;
    hr = message.As(&request);
    if (FAILED(hr)) break;
    ComPtr<Http::IHttpMethod> verb;
    if (SUCCEEDED(request->get_Method(&verb)) && verb) {
      HSTRING m = nullptr;
      verb->get_Method(&m);
      UINT32 n = 0;
      const wchar_t* w = WindowsGetStringRawBuffer(m, &n);
      if (n) method = Utf8(w, static_cast<int>(n));
      WindowsDeleteString(m);
    }
    ComPtr<WF::IUriRuntimeClass> uri;
    hr = request->get_RequestUri(&uri);
    if (FAILED(hr) || !uri) {
      hr = FAILED(hr) ? hr : E_POINTER;
      break;
    }
    HSTRING absolute = nullptr;
    uri->get_AbsoluteUri(&absolute);
    UINT32 n = 0;
    const wchar_t* w = WindowsGetStringRawBuffer(absolute, &n);
    url = Utf8(w, static_cast<int>(n));
    WindowsDeleteString(absolute);
    ComPtr<Http::Headers::IHttpRequestHeaderCollection> request_headers;
    if (SUCCEEDED(request->get_Headers(&request_headers))) AppendHeaders(request_headers.Get(), &headers);
    ComPtr<Http::IHttpContent> content;
    if (SUCCEEDED(request->get_Content(&content)) && content) {
      ComPtr<Http::Headers::IHttpContentHeaderCollection> content_headers;
      if (SUCCEEDED(content->get_Headers(&content_headers))) AppendHeaders(content_headers.Get(), &headers);
      ComPtr<__FIAsyncOperationWithProgress_2_Windows__CStorage__CStreams__CIBuffer_UINT64> read;
      if (SUCCEEDED(content->ReadAsBufferAsync(&read)) &&
          SUCCEEDED((AwaitWithProgress<__FIAsyncOperationWithProgress_2_Windows__CStorage__CStreams__CIBuffer_UINT64,
                                       __FIAsyncOperationWithProgressCompletedHandler_2_Windows__CStorage__CStreams__CIBuffer_UINT64>(
              read.Get())))) {
        ComPtr<ABI::Windows::Storage::Streams::IBuffer> buffer;
        if (SUCCEEDED(read->GetResults(&buffer)) && buffer) {
          UINT32 length = 0;
          buffer->get_Length(&length);
          ComPtr<::Windows::Storage::Streams::IBufferByteAccess> bytes;
          byte* data = nullptr;
          if (length && SUCCEEDED(buffer.As(&bytes)) && SUCCEEDED(bytes->Buffer(&data)) && data) {
            body.assign(reinterpret_cast<const char*>(data), length);
          }
        }
      }
    }
  } while (false);
  Line("request: %s %s, %u header bytes, %u body bytes (0x%08lx)", method.c_str(), LogUrl(url).c_str(),
       static_cast<unsigned>(headers.size()), static_cast<unsigned>(body.size()), hr);
  if (SUCCEEDED(hr) && !url.empty()) {
    if (g_api.tab_navigate_request) {
      g_api.tab_navigate_request(kTab, url.c_str(), method.c_str(), headers.c_str(), body.data(),
                                 static_cast<uint32_t>(body.size()));
    } else {
      g_api.tab_navigate(kTab, url.c_str());
    }
  }
  if (SUCCEEDED(init)) RoUninitialize();
}

// The bridge's calls from the page (the engine's renderer thread).
void EvBridgeCall(int32_t realm, const char* request, uint32_t size,
                  void (*answer)(void* context, const char* text, uint32_t size), void* context) {
  if (g_app && g_app->bridge_call) {
    g_app->bridge_call(realm, request, size, answer, context);
    return;
  }
  vw_bridge::Call(realm, request, size, answer, context);
}

const venetium_w10m_webview_events kWebViewEvents = {
    &EvNavigationStarting, &EvContentLoading, &EvDomContentLoaded, &EvNavigationCompleted,
    &EvScriptNotify,       &EvScriptResult,   &EvTargetChanged,     &EvResourceRequested,
    &EvBridgeCall,
};

// --- starting the engine ------------------------------------------------------

struct Display {
  double scale = 1.0;
  int32_t dpi = 0;
  int32_t screen_w = 0;
  int32_t screen_h = 0;
  float window_w = 0;
  float window_h = 0;
};

// XAML thread: the display and the window, as the shell's EngineHost tells
// the engine.
Display ReadDisplay() {
  Display d;
  namespace GD = ABI::Windows::Graphics::Display;
  ComPtr<GD::IDisplayInformationStatics> statics;
  if (SUCCEEDED(RoGetActivationFactory(
          Microsoft::WRL::Wrappers::HStringReference(RuntimeClass_Windows_Graphics_Display_DisplayInformation).Get(),
          IID_PPV_ARGS(&statics)))) {
    ComPtr<GD::IDisplayInformation> info;
    if (SUCCEEDED(statics->GetForCurrentView(&info)) && info) {
      FLOAT raw_dpi = 0;
      info->get_RawDpiX(&raw_dpi);
      d.dpi = static_cast<int32_t>(raw_dpi);
      ComPtr<GD::IDisplayInformation2> info2;
      if (SUCCEEDED(info.As(&info2))) info2->get_RawPixelsPerViewPixel(&d.scale);
      ComPtr<GD::IDisplayInformation4> info4;
      if (SUCCEEDED(info.As(&info4))) {
        UINT32 w = 0, h = 0;
        info4->get_ScreenWidthInRawPixels(&w);
        info4->get_ScreenHeightInRawPixels(&h);
        d.screen_w = static_cast<int32_t>(w);
        d.screen_h = static_cast<int32_t>(h);
      }
    }
  }
  ComPtr<Core::ICoreWindowStatic> window_statics;
  if (SUCCEEDED(RoGetActivationFactory(
          Microsoft::WRL::Wrappers::HStringReference(RuntimeClass_Windows_UI_Core_CoreWindow).Get(),
          IID_PPV_ARGS(&window_statics)))) {
    ComPtr<Core::ICoreWindow> window;
    if (SUCCEEDED(window_statics->GetForCurrentThread(&window)) && window) {
      ABI::Windows::Foundation::Rect bounds = {};
      window->get_Bounds(&bounds);
      d.window_w = bounds.Width;
      d.window_h = bounds.Height;
      window->get_Dispatcher(&g_dispatcher);
      g_core_window = window;
    }
  }
  if (d.scale <= 0) d.scale = 1.0;
  return d;
}

bool StorageFolders(std::wstring* local_cache, std::wstring* temp) {
  namespace WS = ABI::Windows::Storage;
  ComPtr<WS::IApplicationDataStatics> statics;
  if (FAILED(RoGetActivationFactory(
          Microsoft::WRL::Wrappers::HStringReference(RuntimeClass_Windows_Storage_ApplicationData).Get(),
          IID_PPV_ARGS(&statics)))) {
    return false;
  }
  ComPtr<WS::IApplicationData> data;
  if (FAILED(statics->get_Current(&data)) || !data) return false;
  auto path_of = [](WS::IStorageFolder* folder) {
    std::wstring out;
    ComPtr<WS::IStorageItem> item;
    HSTRING path = nullptr;
    if (folder && SUCCEEDED(folder->QueryInterface(IID_PPV_ARGS(&item))) && SUCCEEDED(item->get_Path(&path))) {
      UINT32 n = 0;
      const wchar_t* raw = WindowsGetStringRawBuffer(path, &n);
      out.assign(raw, n);
      WindowsDeleteString(path);
    }
    return out;
  };
  ComPtr<WS::IStorageFolder> folder;
  ComPtr<WS::IApplicationData2> data2;
  if (SUCCEEDED(data.As(&data2)) && SUCCEEDED(data2->get_LocalCacheFolder(&folder))) {
    *local_cache = path_of(folder.Get());
  }
  if (local_cache->empty() && SUCCEEDED(data->get_LocalFolder(&folder))) *local_cache = path_of(folder.Get());
  ComPtr<WS::IStorageFolder> temp_folder;
  if (SUCCEEDED(data->get_TemporaryFolder(&temp_folder))) *temp = path_of(temp_folder.Get());
  return !local_cache->empty();
}

// Whether V8 may use its JIT in this app; where it may not, the WebView
// runs without it.
bool JitAllowed() {
  void* page = VirtualAllocFromApp(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  if (!page) return false;
  ULONG old = 0;
  BOOL ok = VirtualProtectFromApp(page, 4096, PAGE_EXECUTE_READ, &old);
  VirtualFree(page, 0, MEM_RELEASE);
  return ok != FALSE;
}

// The phone's languages in the user's order, "ru,en-GB". What Win32 gives an
// app are the app's own.
std::string UserLanguages() {
  using Microsoft::WRL::Wrappers::HString;
  using Microsoft::WRL::Wrappers::HStringReference;
  ComPtr<ABI::Windows::System::UserProfile::IGlobalizationPreferencesStatics> user;
  ComPtr<ABI::Windows::Foundation::Collections::IVectorView<HSTRING>> list;
  unsigned count = 0;
  HRESULT hr = RoGetActivationFactory(
      HStringReference(RuntimeClass_Windows_System_UserProfile_GlobalizationPreferences).Get(), IID_PPV_ARGS(&user));
  if (SUCCEEDED(hr)) hr = user->get_Languages(&list);
  if (SUCCEEDED(hr)) hr = list->get_Size(&count);
  std::string all;
  for (unsigned i = 0; SUCCEEDED(hr) && i < count; ++i) {
    HString name;
    hr = list->GetAt(i, name.GetAddressOf());
    if (FAILED(hr)) break;
    UINT32 length = 0;
    const wchar_t* text = name.GetRawBuffer(&length);
    std::string one;
    // Part of a command line: a language name and nothing else.
    for (UINT32 k = 0; k < length; ++k) {
      const wchar_t c = text[k];
      if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'-') {
        one += static_cast<char>(c);
      }
    }
    if (one.empty() || one.size() != length) continue;
    if (!all.empty()) all += ",";
    all += one;
  }
  if (all.empty()) Line("venetium: the user's languages are not to be had: 0x%08x", static_cast<unsigned>(hr));
  return all;
}

struct RunArgs {
  std::wstring install, profile, cache, temp;
  std::string switches;
  venetium_w10m_config config;
};

DWORD WINAPI EngineThread(void* param) {
  RunArgs* args = static_cast<RunArgs*>(param);
  Line("venetium: engine thread runs venetium_w10m_run");
  int32_t rc = g_api.run(&args->config);
  Line("venetium: venetium_w10m_run returned %d", rc);
  return 0;
}

// The attempts of an HTML app's web view (guard.h).
const std::wstring& HtmlGuardFile() {
  static const std::wstring file = []() {
    std::wstring cache, temp;
    if (!StorageFolders(&cache, &temp)) return std::wstring();
    CreateDirectoryW((cache + L"\\Venetium").c_str(), nullptr);
    return cache + L"\\Venetium\\html-host.txt";
  }();
  return file;
}

void VwCore::HtmlPassed() {
  if (html_passed_) return;
  html_passed_ = true;
  vw_guard::Passed(HtmlGuardFile());
}

// XAML thread, once per process.
bool StartEngine(VwCore* core) {
  if (g_engine_started) return true;
  Display d = ReadDisplay();
  core->set_scale(static_cast<float>(d.scale));
  static RunArgs args;
  std::wstring local_cache;
  if (!StorageFolders(&local_cache, &args.temp)) {
    Line("venetium: the app has no folders to give the engine");
    return false;
  }
  args.install = EngineDirectory();
  args.profile = local_cache + L"\\Venetium\\Profile";
  args.cache = local_cache + L"\\Venetium\\Cache";
  args.switches = "--vw-webview --vw-ui=shell";
  const std::string languages = UserLanguages();
  if (!languages.empty()) args.switches += " --vw-languages=" + languages;
  char extra[512] = {};
  if (GetEnvironmentVariableA("VW_WEBVIEW_SWITCHES", extra, sizeof(extra))) {
    args.switches += " ";
    args.switches += extra;
  }
  const bool jit = JitAllowed();
  venetium_w10m_config& c = args.config;
  c.install_dir = args.install.c_str();
  c.profile_dir = args.profile.c_str();
  c.cache_dir = args.cache.c_str();
  c.temp_dir = args.temp.empty() ? nullptr : args.temp.c_str();
  c.width = static_cast<int32_t>(d.window_w * d.scale + 0.5);
  c.height = static_cast<int32_t>(d.window_h * d.scale + 0.5);
  c.scale = d.scale;
  c.jit = jit ? 1 : 0;
  c.switches = args.switches.c_str();
  c.initial_url = "about:blank";

  g_api.set_logger(&EngineLog);
  g_api.set_webview_sink(&kWebViewEvents);
  if (g_api.set_navigation_sink) g_api.set_navigation_sink(&EvNavigationAsk);
  // The engine's own events: only the tab's state (history, title) is used,
  // unless the process is a hosted web app, whose host takes the rest.
  static venetium_w10m_events events = {};
  if (g_app && g_app->events) events = *g_app->events;
  events.tab_state = &EvTabState;
  g_api.set_event_sink(&events);
  if (d.screen_w > 0 && d.screen_h > 0) g_api.set_screen(d.screen_w, d.screen_h);
  if (d.dpi > 0) g_api.set_dpi(d.dpi);
  g_api.set_scale(d.scale);
  Line("venetium: starting the engine: %dx%d px at %.3f, dpi %d, screen %dx%d, jit %d, switches %s", c.width, c.height,
       d.scale, d.dpi, d.screen_w, d.screen_h, c.jit, c.switches);
  HANDLE thread = CreateThread(nullptr, 8 * 1024 * 1024, &EngineThread, &args, STACK_SIZE_PARAM_IS_A_RESERVATION,
                               nullptr);
  if (!thread) {
    Line("venetium: no engine thread (error %lu)", GetLastError());
    return false;
  }
  CloseHandle(thread);
  g_engine_started = true;
  return true;
}

}  // namespace

bool Available() {
  if (g_busy) return false;
  return LoadEngine();
}

bool HtmlHostAllowed() {
  const std::wstring& file = HtmlGuardFile();
  if (file.empty()) return false;
  if (vw_guard::Enter(file)) return true;
  Line("venetium: this app ended twice before a page came up in its web view: it gets EdgeHTML for now");
  return false;
}

bool SetSitePage(bool on, bool dark, int room_width, int room_height) {
  if (!g_engine || !g_api.set_site_page) return false;
  g_api.set_site_page(on ? 1 : 0, dark ? 1 : 0, room_width, room_height);
  Line("venetium: a site's own page: %s, dark %d, window %dx%d px", on ? "yes" : "no", dark, room_width,
       room_height);
  return true;
}

bool SetHostedApp(const VwHostedApp* app) {
  if (!app || app->size != sizeof(VwHostedApp) || g_engine_started || !Available()) {
    Line("venetium: a hosted web app cannot have the engine (%s)",
         !app || app->size != sizeof(VwHostedApp) ? "another version's host" : g_engine_started ? "it runs" : "none");
    return false;
  }
  g_app = app;
  Line("venetium: the process is a hosted web app");
  return true;
}

HRESULT CreateControl(REFIID riid, void** out) {
  if (!out) return E_POINTER;
  *out = nullptr;
  if (!IsEqualGUID(riid, kIidControl)) return E_NOINTERFACE;
  if (InterlockedCompareExchange(&g_busy, 1, 0) != 0) return E_FAIL;
  VwCore* core = new VwCore();
  if (!StartEngine(core)) {
    core->Release();
    InterlockedExchange(&g_busy, 0);
    return E_FAIL;
  }
  g_core = core;
  *out = new VwControl(core);
  Line("venetium: control made");
  return S_OK;
}

}  // namespace vw_webview
