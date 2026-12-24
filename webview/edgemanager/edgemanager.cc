// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// edgemanager.cc -- our EdgeManager.dll.
//
// Windows.UI.Xaml.dll loads "EdgeManager.dll" by its bare name and calls
// CreateCoreWebViewControl(IID {AFC125B4-...}, &control) for every WebView;
// edgehtml.dll does the same for nested web views. This DLL takes that
// place, either inside one app's package (found before System32) or as
// System32's EdgeManager.dll with Microsoft's beside it as EdgeManagerMs.dll.
//
// A router: the process's first WebView gets Venetium (venetium.cc) when its
// engine is here, be it XAML's or the x-ms-webview of an HTML app (the
// phone's Microsoft account wizard among them; site.cc); the others, every
// WebView when the engine is not here, and those of a caller we do not know
// get Microsoft's EdgeManager -- with logging proxies (trace.cc) on the
// interfaces between XAML and EdgeHTML while tracing.

#include <windows.h>
#include <activation.h>
#include <intrin.h>
#include <roapi.h>
#include <winstring.h>
#include <wchar.h>

#include "hostedapp.h"
#include "trace.h"
#include "venetium.h"

namespace {

HMODULE g_self = nullptr;
HMODULE g_microsoft = nullptr;
INIT_ONCE g_load_once = INIT_ONCE_STATIC_INIT;

using CreateControlFn = HRESULT(STDAPICALLTYPE*)(REFIID, void**);
using GetFactoryFn = HRESULT(STDAPICALLTYPE*)(HSTRING, IActivationFactory**);

bool DirectoryOf(const wchar_t* path, wchar_t* out, size_t cap) {
  size_t last = 0;
  size_t i = 0;
  for (; path[i]; ++i) {
    if (path[i] == L'\\' || path[i] == L'/') last = i + 1;
  }
  if (!last || last >= cap) return false;
  wmemcpy(out, path, last);
  out[last] = 0;
  return true;
}

// Microsoft's EdgeManager: EdgeManagerMs.dll beside this DLL when we are the
// system's copy, else the system's EdgeManager.dll (System32, which WOW64
// turns into SysArm32 for an ARM32 app).
BOOL CALLBACK LoadMicrosoft(PINIT_ONCE, PVOID, PVOID*) {
  wchar_t self[MAX_PATH] = {};
  wchar_t dir[MAX_PATH] = {};
  wchar_t path[MAX_PATH + 32] = {};
  if (GetModuleFileNameW(g_self, self, MAX_PATH) && DirectoryOf(self, dir, MAX_PATH)) {
    wcscpy_s(path, dir);
    wcscat_s(path, L"EdgeManagerMs.dll");
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) {
      g_microsoft = LoadLibraryExW(path, nullptr, 0);
    }
  }
  if (!g_microsoft) {
    wchar_t root[MAX_PATH] = {};
    if (!GetEnvironmentVariableW(L"SystemRoot", root, MAX_PATH)) {
      wcscpy_s(root, L"C:\\Windows");
    }
    wcscpy_s(path, root);
    wcscat_s(path, L"\\System32\\EdgeManager.dll");
    g_microsoft = LoadLibraryExW(path, nullptr, 0);
    if (g_microsoft == g_self) {
      FreeLibrary(g_microsoft);
      g_microsoft = nullptr;
    }
  }
  vw_trace::Line("router: Microsoft's EdgeManager %s (error %lu)",
                 g_microsoft ? "loaded" : "NOT loaded",
                 g_microsoft ? 0 : GetLastError());
  return TRUE;
}

HMODULE Microsoft() {
  InitOnceExecuteOnce(&g_load_once, LoadMicrosoft, nullptr, nullptr);
  return g_microsoft;
}

// Whether |address|, where the call came from, is in the module |name|.
// venetium.cc speaks to the hosts it knows only.
bool IsIn(const void* address, const wchar_t* name) {
  HMODULE caller = nullptr;
  HMODULE module = GetModuleHandleW(name);
  return module &&
         GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<const wchar_t*>(address), &caller) &&
         caller == module;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    g_self = instance;
    DisableThreadLibraryCalls(instance);
  }
  return TRUE;
}

extern "C" HRESULT STDAPICALLTYPE CreateCoreWebViewControl(REFIID riid, void** out) {
  vw_trace::Open(nullptr);
  vw_trace::HookInputSinks();
  const bool xaml = IsIn(_ReturnAddress(), L"Windows.UI.Xaml.dll");
  const bool html = !xaml && IsIn(_ReturnAddress(), L"edgehtml.dll");
  vw_trace::Line("router: CreateCoreWebViewControl for %s",
                 xaml ? "XAML" : html ? "an HTML app" : "another host");
  // Venetium, unless the host is neither, VW_WEBVIEW_ENGINE=edge asks for
  // EdgeHTML, the engine is not beside us, another WebView of the process has
  // it, or it did this HTML app no good.
  wchar_t engine[16] = {};
  GetEnvironmentVariableW(L"VW_WEBVIEW_ENGINE", engine, 16);
  if ((xaml || html) && _wcsicmp(engine, L"edge") != 0 && vw_webview::Available() &&
      (xaml || vw_webview::HtmlHostAllowed())) {
    HRESULT hr = vw_webview::CreateControl(riid, out);
    vw_trace::Line("router: Venetium's control = 0x%08lx", hr);
    if (SUCCEEDED(hr)) return hr;
  }
  HMODULE ms = Microsoft();
  auto create = ms ? reinterpret_cast<CreateControlFn>(
                         GetProcAddress(ms, "CreateCoreWebViewControl"))
                   : nullptr;
  if (!create) {
    if (out) *out = nullptr;
    return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
  }
  HRESULT hr = create(riid, out);
  vw_trace::Line("router: Microsoft's CreateCoreWebViewControl = 0x%08lx", hr);
  if (SUCCEEDED(hr) && out && *out && vw_trace::IsOpen()) {
    *out = vw_trace::Wrap(static_cast<IUnknown*>(*out), riid);
  }
  return hr;
}

// For our Wabapis.dll (webview/webauth), which shows sites' own sign-in pages
// and listens to none of them. Found by name.
extern "C" BOOL STDAPICALLTYPE VwSetSitePage(BOOL on, BOOL dark, int room_width, int room_height) {
  return vw_webview::SetSitePage(on != FALSE, dark != FALSE, room_width, room_height);
}

// For the host of hosted web apps (hostedapp.h). Found by name.
extern "C" BOOL STDAPICALLTYPE VwSetHostedApp(const VwHostedApp* app) {
  vw_trace::Open(nullptr);
  return vw_webview::SetHostedApp(app);
}

extern "C" HRESULT STDAPICALLTYPE DllGetActivationFactory(HSTRING id,
                                                          IActivationFactory** factory) {
  HMODULE ms = Microsoft();
  auto get = ms ? reinterpret_cast<GetFactoryFn>(
                      GetProcAddress(ms, "DllGetActivationFactory"))
                : nullptr;
  if (!get) {
    if (factory) *factory = nullptr;
    return CLASS_E_CLASSNOTAVAILABLE;
  }
  return get(id, factory);
}
