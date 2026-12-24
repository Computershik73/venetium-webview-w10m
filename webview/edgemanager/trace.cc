// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// trace.cc -- see trace.h.

#include "trace.h"

#include <roapi.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <windows.storage.h>
#include <winstring.h>

// The proxies' thunks (thunks_arm64.asm) are ARM64 only: on ARM32 the trace
// logs lines and windows, and Wrap hands back what it is given.
#if defined(_M_ARM64)
#define VW_TRACE_PROXIES 1
#else
#define VW_TRACE_PROXIES 0
#endif

#if VW_TRACE_PROXIES
extern "C" {
#define VW_T(n) void vw_thunk_##n();
#define VW_T10(d)                                                        \
  VW_T(d##0) VW_T(d##1) VW_T(d##2) VW_T(d##3) VW_T(d##4) VW_T(d##5)     \
      VW_T(d##6) VW_T(d##7) VW_T(d##8) VW_T(d##9)
VW_T(0) VW_T(1) VW_T(2) VW_T(3) VW_T(4) VW_T(5) VW_T(6) VW_T(7) VW_T(8) VW_T(9)
VW_T10(1) VW_T10(2) VW_T10(3) VW_T10(4) VW_T10(5) VW_T10(6) VW_T10(7)
#undef VW_T
#undef VW_T10
}
#endif

namespace vw_trace {
namespace {

#if VW_TRACE_PROXIES
#define VW_P(n) reinterpret_cast<void*>(&vw_thunk_##n),
#define VW_P10(d)                                                        \
  VW_P(d##0) VW_P(d##1) VW_P(d##2) VW_P(d##3) VW_P(d##4) VW_P(d##5)     \
      VW_P(d##6) VW_P(d##7) VW_P(d##8) VW_P(d##9)
void* const kThunks[80] = {
    VW_P(0) VW_P(1) VW_P(2) VW_P(3) VW_P(4) VW_P(5) VW_P(6) VW_P(7) VW_P(8)
        VW_P(9) VW_P10(1) VW_P10(2) VW_P10(3) VW_P10(4) VW_P10(5) VW_P10(6)
            VW_P10(7)};
#undef VW_P
#undef VW_P10
#else
void* const kThunks[80] = {};
#endif

// --- what the trace knows about the interfaces ------------------------------
// Names marked '?' are guesses (from Windows 11's XAML symbols or from the
// marshaling signatures in 15254's ieproxy.dll); the trace is how they get
// confirmed.

const char* const kControl[46] = {
    "QueryInterface", "AddRef", "Release",
    "=core3", "=core4", "=core5", "=core6",
    "Initialize(block)", "Uninitialize()",
    "=core9", "=core11", "=core13",
    "=core16", "=core17", "=core18", "=core19", "=core20", "=core21",
    "=core22", "=core23", "=core24", "=core25", "=core26", "=core27",
    "=core28", "=core29", "=core30", "=core31", "=core32", "=core33",
    "=core34", "=core35", "=core36", "=core37", "=core38", "=core39",
    "=core40", "=core41", "=core42", "=core43", "=core44", "=core45",
    "=core46", "=core47",
    "GetCoreWebView(out)", "QueryComponent(iid,out)"};

const char* const kCore[59] = {
    "QueryInterface", "AddRef", "Release",
    "get_DocumentUri(out bstr)",        // 3, from WWAHost
    "?(out long)", "?(out long)", "?(out bstr)",
    "Initialize(block168)", "Uninitialize?()",
    "?(struct48)", "?(rect,rect)", "?(long)", "?(long)",
    "?QueryService(guid,out)", "?(enum16)", "?(IUnknown)",
    "?local16", "?local17",
    "?()", "?()", "?()",
    "Refresh()", "Stop()",              // 21, 22, from WWAHost
    "Navigate(bstr)",                   // 23, from WWAHost
    "?(bstr)", "?(bstr,IUnknown)", "?(IUnknown)", "?local27",
    "?(bstr,long,array,iid,out)", "?(IUnknown,iid,out)", "?(iid,out)",
    "?()", "?local32", "?(IUnknown)", "?(IUnknown)", "?local35",
    "?(long)", "?(iid,out)", "?SetDefaultBackgroundColor(long,float)",
    "?GetDefaultBackgroundColor(out long,out float)",
    "?(bstr,enum16,long,long,enum16)", "?local41", "?(long,out)",
    "?(bstr,IUnknown)", "?(long)", "?local45", "?local46", "?(out long)",
    "?(long)", "?(long)", "?(long,long,float)", "?(long)",
    "GetVisualViewport(local)",         // 52, from WWAHost
    "?(out long)",
    "BringDeveloperToolsToForeground(hwnd)",  // 54, from WWAHost
    "?(long)", "?(struct32)", "?local57", "?(out enum16)"};

// Windows 11's ICoreWebViewEventSink order (15254's interface has another IID).
const char* const kEventSink[18] = {
    "QueryInterface", "AddRef", "Release",
    "NavigationStarting(core,details,out cancel)",
    "FrameNavigationStarting(core,details,out cancel)",
    "DOMContentLoaded(core,uri,id)",
    "FrameDOMContentLoaded(core,uri,id)",
    "ContentLoading(core,uri,id)",
    "FrameContentLoading(core,uri,id)",
    "NavigationCompleted(core,details,id)",
    "FrameNavigationCompleted(core,details,id)",
    "ScriptNotify(core,uri,value)",
    "LongRunningScriptDetected(core,ms,out stop)",
    "UnsafeContentWarningDisplaying(core)",
    "PermissionRequested(core,context)",
    "UnviewableContentIdentified(core,uri,referrer,type,..)",
    "UnsupportedUriSchemeIdentified(core,details,out handled)",
    "NewWindowRequested(core,uri,referrer,bool,request)"};

// Windows 11's ICoreWebViewHost (15254's has another IID).
const char* const kHost[10] = {
    "QueryInterface", "AddRef", "Release",
    "OnUninitialized?()", "OnFocusedElementRectAvailable?(rect)", "?",
    "OnCommandStateChange?(cmd,enabled)", "OnEngagementStateChange?(state)",
    "OnContentFullScreen?(bool)", "?"};

const char* const kServiceProvider[4] = {"QueryInterface", "AddRef",
                                         "Release", "QueryService(sid,iid,out)"};

struct Iface {
  GUID iid;
  const char* name;
  const char* const* methods;
  int count;
};

constexpr GUID kIidControl = {0xAFC125B4, 0xF729, 0x4C01, {0xA5, 0x09, 0x36, 0x6A, 0x97, 0x30, 0xAB, 0x9D}};
constexpr GUID kIidCore = {0xF26091C4, 0x5805, 0x4CC0, {0xBC, 0xC9, 0x0F, 0x07, 0x8B, 0x86, 0x94, 0x9D}};
constexpr GUID kIidServiceProvider = {0x6D5140C1, 0x7436, 0x11CE, {0x80, 0x34, 0x00, 0xAA, 0x00, 0x60, 0x09, 0xFA}};

const Iface kIfaces[] = {
    {kIidControl, "Control", kControl, 46},
    {kIidCore, "Core", kCore, 59},
    {{0x09A5172D, 0x64B2, 0x4F73, {0x9A, 0x83, 0x0D, 0xB5, 0x50, 0xAC, 0xFF, 0xA2}}, "EventSink", kEventSink, 18},
    {{0x6979BC75, 0x7336, 0x4495, {0x95, 0x7F, 0xFF, 0xF6, 0x9F, 0xA0, 0x55, 0x0D}}, "Host", kHost, 10},
    {{0xE9842243, 0xDE3C, 0x455F, {0xBB, 0xF9, 0x3B, 0xB3, 0x4F, 0x1D, 0xF0, 0x01}}, "WindowlessHost", nullptr, 0},
    {{0xE447033C, 0xBE88, 0x44D9, {0x98, 0x4E, 0x34, 0x60, 0x53, 0x8F, 0xCF, 0xB2}}, "ContactHandler", nullptr, 0},
    {{0x03FB4737, 0x769F, 0x4B1B, {0xA2, 0x88, 0xA4, 0xBE, 0x9C, 0xD1, 0x64, 0x9C}}, "FocusEvents", nullptr, 0},
    {{0xCEAE5095, 0xD115, 0x4C01, {0xB5, 0x8E, 0xD1, 0x6F, 0x6E, 0x77, 0x14, 0xE3}}, "UIStateChange", nullptr, 0},
    {{0x59087F7A, 0x7312, 0x4E1E, {0xBC, 0xC9, 0xFB, 0x80, 0xF8, 0xF0, 0xA4, 0xD6}}, "UIStateChange2", nullptr, 0},
    {{0x3868193D, 0x95AF, 0x4389, {0x84, 0x71, 0x97, 0x04, 0x16, 0xF1, 0x40, 0xFD}}, "UIServices", nullptr, 0},
    {{0xDC27F3C8, 0x96A2, 0x43AD, {0x9E, 0xDF, 0x7F, 0x7B, 0xCE, 0xCF, 0x04, 0x64}}, "UIServices2", nullptr, 0},
    {{0x42764766, 0x5FE9, 0x4FE9, {0x8F, 0x3E, 0xBD, 0x62, 0xDB, 0xCD, 0xD0, 0x84}}, "ScriptServices", nullptr, 0},
    {{0x40B1D156, 0x0F82, 0x4EB5, {0xB4, 0x63, 0xE1, 0xC2, 0x98, 0xA6, 0x32, 0xDB}}, "AppContext", nullptr, 0},
    {{0x6A7A1970, 0xF4D0, 0x42CE, {0xB7, 0x59, 0xBA, 0x93, 0x7B, 0x39, 0xF2, 0x2B}}, "InProcWebViewHost", nullptr, 0},
    {{0xD81F90A3, 0x8156, 0x44F7, {0xAD, 0x28, 0x5A, 0xBB, 0x87, 0x00, 0x32, 0x74}}, "ProtectFocus", nullptr, 0},
    {{0xB22C3995, 0xB145, 0x4C29, {0x95, 0xCB, 0x27, 0x35, 0x1A, 0x9C, 0xE4, 0x64}}, "MouseWheel", nullptr, 0},
    {{0xCD0C29E6, 0xDCF4, 0x4920, {0x82, 0xAB, 0x81, 0x1E, 0x31, 0xFF, 0x00, 0x31}}, "XamlCD0C29E6", nullptr, 0},
    {{0xF2A57AA9, 0x917A, 0x48D5, {0x8E, 0x22, 0x84, 0x1E, 0x6D, 0xAE, 0x34, 0x7A}}, "ComponentSite", nullptr, 0},
    {kIidServiceProvider, "ServiceProvider", kServiceProvider, 4},
};

const Iface* FindIface(REFIID iid) {
  for (const Iface& f : kIfaces) {
    if (IsEqualGUID(f.iid, iid)) return &f;
  }
  return nullptr;
}

// --- the log ----------------------------------------------------------------
HANDLE g_file = INVALID_HANDLE_VALUE;
SRWLOCK g_file_lock = SRWLOCK_INIT;
ULONGLONG g_start = 0;
INIT_ONCE g_open_once = INIT_ONCE_STATIC_INIT;

bool LocalFolder(wchar_t* out, size_t cap) {
  HSTRING_HEADER header;
  HSTRING cls = nullptr;
  const wchar_t* name = RuntimeClass_Windows_Storage_ApplicationData;
  if (FAILED(WindowsCreateStringReference(name, static_cast<UINT32>(wcslen(name)),
                                          &header, &cls))) {
    return false;
  }
  ABI::Windows::Storage::IApplicationDataStatics* statics = nullptr;
  if (FAILED(RoGetActivationFactory(
          cls, __uuidof(ABI::Windows::Storage::IApplicationDataStatics),
          reinterpret_cast<void**>(&statics)))) {
    return false;
  }
  ABI::Windows::Storage::IApplicationData* data = nullptr;
  statics->get_Current(&data);
  statics->Release();
  if (!data) return false;
  ABI::Windows::Storage::IStorageFolder* folder = nullptr;
  data->get_LocalFolder(&folder);
  data->Release();
  if (!folder) return false;
  ABI::Windows::Storage::IStorageItem* item = nullptr;
  folder->QueryInterface(__uuidof(ABI::Windows::Storage::IStorageItem),
                         reinterpret_cast<void**>(&item));
  folder->Release();
  if (!item) return false;
  HSTRING path = nullptr;
  item->get_Path(&path);
  item->Release();
  if (!path) return false;
  UINT32 len = 0;
  const wchar_t* raw = WindowsGetStringRawBuffer(path, &len);
  bool ok = len + 1 < cap;
  if (ok) {
    memcpy(out, raw, len * sizeof(wchar_t));
    out[len] = 0;
  }
  WindowsDeleteString(path);
  return ok;
}

void WriteRaw(const char* text, size_t n) {
  if (g_file == INVALID_HANDLE_VALUE) return;
  AcquireSRWLockExclusive(&g_file_lock);
  DWORD written = 0;
  WriteFile(g_file, text, static_cast<DWORD>(n), &written, nullptr);
  ReleaseSRWLockExclusive(&g_file_lock);
}

void Utf8(const wchar_t* w, char* out, int cap) {
  int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, nullptr, nullptr);
  if (n <= 0) out[0] = 0;
}

// --- reading memory that may not be what it seems ----------------------------
// Set while the trace itself reads memory it is not sure of, so that the
// crash watch below does not report the faults those reads expect.
__declspec(thread) int t_probing = 0;

bool LooksLikePointer(uint64_t v) {
  return v >= 0x10000 && v < 0x0000800000000000ULL && (v & 1) == 0;
}

// Whether [address, address + bytes) is committed, readable memory. Asked
// before every read of memory the trace is not sure of: structured exception
// handling alone did not catch such faults on the phone (the process died
// inside a guarded read).
bool Readable(uint64_t address, size_t bytes) {
  if (!LooksLikePointer(address)) return false;
  uint64_t end = address + bytes;
  while (address < end) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT) return false;
    DWORD prot = mbi.Protect & 0xFF;
    if ((mbi.Protect & PAGE_GUARD) || prot == PAGE_NOACCESS || prot == 0) return false;
    uint64_t region_end = reinterpret_cast<uint64_t>(mbi.BaseAddress) + mbi.RegionSize;
    if (region_end <= address) return false;
    address = region_end;
  }
  return true;
}

// Characters a string the trace prints is made of: ASCII, Latin, Cyrillic,
// general punctuation. A pointer read as UTF-16 rarely is only those.
bool Printable(wchar_t c) {
  return (c >= 0x20 && c < 0x7F) || c == L'\t' || c == L'\r' || c == L'\n' ||
         (c >= 0xA0 && c < 0x250) || (c >= 0x400 && c < 0x500) || (c >= 0x2000 && c < 0x2070);
}

bool SafeRead64(uint64_t address, uint64_t* out) {
  if (!LooksLikePointer(address) || (address & 7) || !Readable(address, 8)) return false;
  bool ok = true;
  ++t_probing;
  __try {
    *out = *reinterpret_cast<volatile uint64_t*>(address);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    ok = false;
  }
  --t_probing;
  return ok;
}

// A UTF-16 string of at least two printable characters, or false.
bool SafeWide(uint64_t address, wchar_t* out, int cap) {
  if (!Readable(address, 4)) return false;
  // As far as the page the string starts on goes, or to cap characters.
  uint64_t page_end = (address | 0xFFF) + 1;
  int limit = static_cast<int>((page_end - address) / 2);
  if (Readable(page_end, 2)) limit = cap - 1;
  if (limit > cap - 1) limit = cap - 1;
  int i = 0;
  bool ok = true;
  ++t_probing;
  __try {
    const volatile wchar_t* p = reinterpret_cast<const volatile wchar_t*>(address);
    for (; i < limit; ++i) {
      wchar_t c = p[i];
      if (c == 0) break;
      if (!Printable(c)) {
        ok = false;
        break;
      }
      out[i] = c;
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    ok = false;
  }
  --t_probing;
  out[ok ? i : 0] = 0;
  return ok && i >= 2;
}

// "Module+rva" for a code or data address inside a loaded module.
bool ModuleOf(uint64_t address, char* out, int cap) {
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(address), &module)) {
    return false;
  }
  wchar_t path[MAX_PATH];
  DWORD n = GetModuleFileNameW(module, path, MAX_PATH);
  if (!n) return false;
  const wchar_t* base = path;
  for (const wchar_t* p = path; *p; ++p) {
    if (*p == L'\\' || *p == L'/') base = p + 1;
  }
  char name[MAX_PATH];
  Utf8(base, name, sizeof(name));
  snprintf(out, cap, "%s+%llx", name,
           static_cast<unsigned long long>(address - reinterpret_cast<uint64_t>(module)));
  return true;
}

void Describe(uint64_t v, char* out, int cap) {
  wchar_t wide[160];
  char text[480];
  char module[MAX_PATH + 32];
  uint64_t vtbl = 0;
  if (SafeWide(v, wide, 160)) {
    Utf8(wide, text, sizeof(text));
    snprintf(out, cap, "0x%llx\"%s\"", static_cast<unsigned long long>(v), text);
  } else if (SafeRead64(v, &vtbl) && ModuleOf(vtbl, module, sizeof(module))) {
    snprintf(out, cap, "0x%llx{%s}", static_cast<unsigned long long>(v), module);
  } else {
    snprintf(out, cap, "0x%llx", static_cast<unsigned long long>(v));
  }
}

void GuidText(const GUID& g, char* out, int cap) {
  snprintf(out, cap, "%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X",
           g.Data1, g.Data2, g.Data3, g.Data4[0], g.Data4[1], g.Data4[2],
           g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
}

void GuidName(uint64_t address, char* out, int cap) {
  GUID g;
  bool ok = Readable(address, sizeof(GUID));
  if (!ok) {
    snprintf(out, cap, "<bad iid>");
    return;
  }
  ++t_probing;
  __try {
    memcpy(&g, reinterpret_cast<const void*>(address), sizeof(g));
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    ok = false;
  }
  --t_probing;
  if (!ok) {
    snprintf(out, cap, "<bad iid>");
    return;
  }
  const Iface* f = FindIface(g);
  char text[48];
  GuidText(g, text, sizeof(text));
  snprintf(out, cap, "{%s}%s%s", text, f ? " " : "", f ? f->name : "");
}

// Interfaces worth knowing an argument object has: how XAML and the engine
// pass pictures, windows and visuals to each other.
struct Probe {
  GUID iid;
  const char* name;
};
const Probe kProbes[] = {
    {{0x4d93059d, 0x097b, 0x4651, {0x9a, 0x60, 0xf0, 0xf2, 0x51, 0x16, 0xe2, 0xf3}}, "IDCompositionVisual"},
    {{0xE8DE1639, 0x4331, 0x4B26, {0xBC, 0x5F, 0x6A, 0x32, 0x1D, 0x34, 0x7A, 0x85}}, "IDCompositionVisual2"},
    {{0x2775F462, 0xB6C1, 0x4015, {0xB0, 0xBE, 0xB3, 0xE7, 0xD6, 0xA4, 0x97, 0x6D}}, "IDCompositionVisual3"},
    {{0xC37EA93A, 0xE7AA, 0x450D, {0xB1, 0x6F, 0x97, 0x46, 0xCB, 0x04, 0x07, 0xF3}}, "IDCompositionDevice"},
    {{0x75F6468D, 0x1B8E, 0x447C, {0x9B, 0xC6, 0x75, 0xFE, 0xA8, 0x0B, 0x5B, 0x25}}, "IDCompositionDevice2"},
    {{0x0987CB06, 0xF916, 0x48BF, {0x8D, 0x35, 0xCE, 0x76, 0x41, 0x78, 0x1B, 0xD9}}, "IDCompositionDevice3"},
    {{0xBB8A4953, 0x2C99, 0x4F5A, {0x96, 0xF5, 0x48, 0x19, 0x02, 0x7F, 0xA3, 0xAC}}, "IDCompositionSurface"},
    {{0xeacdd04c, 0x117e, 0x4e17, {0x88, 0xf4, 0xd1, 0xb1, 0x2b, 0x0e, 0x3d, 0x89}}, "IDCompositionTarget"},
    {{0x310d36a0, 0xd2e7, 0x4c0a, {0xaa, 0x04, 0x6a, 0x9d, 0x23, 0xb8, 0x88, 0x6a}}, "IDXGISwapChain"},
    {{0xdb6f6ddb, 0xac77, 0x4e88, {0x82, 0x53, 0x81, 0x9d, 0xf9, 0xbb, 0xf1, 0x40}}, "ID3D11Device"},
    {{0x79B9D5F2, 0x879E, 0x4B89, {0xB7, 0x98, 0x79, 0xE4, 0x75, 0x98, 0x03, 0x0C}}, "ICoreWindow"},
    {{0x117E202D, 0xA859, 0x4C89, {0x87, 0x3B, 0xC2, 0xAA, 0x56, 0x67, 0x88, 0xE3}}, "Composition.IVisual"},
    {{0xB403CA2E, 0x0A1F, 0x4B00, {0x8A, 0xF4, 0x8C, 0x3B, 0x0B, 0x53, 0x2A, 0x4A}}, "Composition.ICompositor"},
    {{0x91591001, 0x9037, 0x4F22, {0xAA, 0x74, 0x90, 0x18, 0xE6, 0x3D, 0x93, 0x88}}, "Private.ICompositionVisual"},
    {{0x48F4A8E5, 0xAD4C, 0x47C0, {0xB0, 0x9D, 0x3E, 0x1E, 0x3C, 0x96, 0xD8, 0xC7}}, "Private.ICompositionDevice"},
    {{0xF2A57AA9, 0x917A, 0x48D5, {0x8E, 0x22, 0x84, 0x1E, 0x6D, 0xAE, 0x34, 0x7A}}, "Private.IComponentSite"},
    {{0x0000010C, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}}, "IPersist"},
    {{0x00000114, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}}, "IOleWindow"},
    {{0xAF86E2E0, 0xB12D, 0x4C6A, {0x9C, 0x5A, 0xD7, 0xAA, 0x65, 0x10, 0x1E, 0x90}}, "IInspectable"},
};

struct ProbeCache {
  uint64_t object;
  uint32_t found;
};
ProbeCache g_probed[512];
int g_probed_count = 0;
SRWLOCK g_probe_lock = SRWLOCK_INIT;

bool IsProxy(const void* p);

bool Executable(uint64_t address) {
  if (!LooksLikePointer(address & ~3ULL)) return false;
  MEMORY_BASIC_INFORMATION mbi;
  if (!VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi))) return false;
  return mbi.State == MEM_COMMIT && mbi.Type == MEM_IMAGE &&
         (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                         PAGE_EXECUTE_WRITECOPY));
}

// Only something whose first three vtable entries are code inside a module
// is asked QueryInterface: a structure on the stack that happens to start
// with a module address (a return address, say) took the process down.
bool LooksLikeComObject(uint64_t object) {
  ULONG_PTR low = 0, high = 0;
  GetCurrentThreadStackLimits(&low, &high);
  if (object >= low && object < high) return false;
  uint64_t vtbl = 0;
  if (!SafeRead64(object, &vtbl) || !Readable(vtbl, 24)) return false;
  MEMORY_BASIC_INFORMATION mbi;
  if (!VirtualQuery(reinterpret_cast<LPCVOID>(vtbl), &mbi, sizeof(mbi)) ||
      mbi.Type != MEM_IMAGE || (mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY))) {
    return false;
  }
  for (int i = 0; i < 3; ++i) {
    uint64_t fn = 0;
    if (!SafeRead64(vtbl + 8 * i, &fn) || !Executable(fn)) return false;
  }
  return true;
}

// "IDCompositionVisual2,ICoreWindow,..." for an object, asked once.
void Interfaces(uint64_t object, char* out, int cap) {
  out[0] = 0;
  uint32_t found = 0;
  bool cached = false;
  AcquireSRWLockShared(&g_probe_lock);
  for (int i = 0; i < g_probed_count; ++i) {
    if (g_probed[i].object == object) {
      found = g_probed[i].found;
      cached = true;
      break;
    }
  }
  ReleaseSRWLockShared(&g_probe_lock);
  if (!cached) {
    if (IsProxy(reinterpret_cast<void*>(object)) || !LooksLikeComObject(object)) return;
    IUnknown* unk = reinterpret_cast<IUnknown*>(object);
    for (int i = 0; i < static_cast<int>(ARRAYSIZE(kProbes)); ++i) {
      void* p = nullptr;
      if (SUCCEEDED(unk->QueryInterface(kProbes[i].iid, &p)) && p) {
        found |= 1u << i;
        static_cast<IUnknown*>(p)->Release();
      }
    }
    AcquireSRWLockExclusive(&g_probe_lock);
    if (g_probed_count < static_cast<int>(ARRAYSIZE(g_probed))) {
      g_probed[g_probed_count++] = {object, found};
    }
    ReleaseSRWLockExclusive(&g_probe_lock);
  }
  int used = 0;
  for (int i = 0; i < static_cast<int>(ARRAYSIZE(kProbes)); ++i) {
    if (!(found & (1u << i))) continue;
    int n = snprintf(out + used, cap - used, "%s%s", used ? "," : "", kProbes[i].name);
    if (n < 0 || used + n >= cap) break;
    used += n;
  }
}

enum Kind { kValue, kString, kObject, kBlock };

// Like Describe, and more: an object's interfaces from kProbes, or the first
// 64 bytes of plain memory a pointer points to.
Kind DescribeDeep(uint64_t v, char* out, int cap) {
  wchar_t wide[160];
  char text[480];
  char module[MAX_PATH + 32];
  uint64_t vtbl = 0;
  if (SafeWide(v, wide, 160)) {
    Utf8(wide, text, sizeof(text));
    snprintf(out, cap, "0x%llx\"%s\"", static_cast<unsigned long long>(v), text);
    return kString;
  }
  if (SafeRead64(v, &vtbl) && ModuleOf(vtbl, module, sizeof(module))) {
    char ifaces[400];
    Interfaces(v, ifaces, sizeof(ifaces));
    snprintf(out, cap, "0x%llx{%s%s%s}", static_cast<unsigned long long>(v), module,
             ifaces[0] ? " " : "", ifaces);
    return kObject;
  }
  if ((v & 7) == 0 && Readable(v, 64)) {
    int used = snprintf(out, cap, "0x%llx[", static_cast<unsigned long long>(v));
    for (int i = 0; i < 8 && used < cap; ++i) {
      uint64_t q = 0;
      SafeRead64(v + 8 * i, &q);
      char d[200];
      Describe(q, d, sizeof(d));
      int n = snprintf(out + used, cap - used, "%s%s", i ? " " : "", d);
      if (n < 0) break;
      used += n;
    }
    if (used < cap - 1) {
      out[used++] = ']';
      out[used] = 0;
    }
    return kBlock;
  }
  snprintf(out, cap, "0x%llx", static_cast<unsigned long long>(v));
  return kValue;
}

// --- proxies ----------------------------------------------------------------
struct Proxy {
  void* const* vtbl;
  IUnknown* real;
  const Iface* info;
  GUID iid;
  int id;
};

SRWLOCK g_proxy_lock = SRWLOCK_INIT;
Proxy* g_proxies[4096];
int g_proxy_count = 0;

bool IsProxy(const void* p) {
  uint64_t vtbl = 0;
  return SafeRead64(reinterpret_cast<uint64_t>(p), &vtbl) &&
         vtbl == reinterpret_cast<uint64_t>(kThunks);
}

Proxy* FindByReal(uint64_t real) {
  Proxy* found = nullptr;
  AcquireSRWLockShared(&g_proxy_lock);
  for (int i = 0; i < g_proxy_count; ++i) {
    if (reinterpret_cast<uint64_t>(g_proxies[i]->real) == real) {
      found = g_proxies[i];
      break;
    }
  }
  ReleaseSRWLockShared(&g_proxy_lock);
  return found;
}

const char* MethodName(const Proxy* p, uint64_t slot, char* buf, int cap) {
  if (p->info && p->info->methods && slot < static_cast<uint64_t>(p->info->count) &&
      p->info->methods[slot]) {
    return p->info->methods[slot];
  }
  snprintf(buf, cap, "slot%llu", static_cast<unsigned long long>(slot));
  return buf;
}

// What a call left in memory its pointer arguments point to, to report the
// out parameters on return.
struct CallRecord {
  uint64_t* regs;
  uint64_t before[8];
  uint8_t readable;
  uint8_t plain;            // arguments pointing at plain memory
  uint64_t block[8][8];     // its first 64 bytes before the call
};
__declspec(thread) CallRecord t_calls[64];
__declspec(thread) int t_depth = 0;

void DumpBlock(const char* what, uint64_t address, int qwords) {
  Line("  %s at 0x%llx:", what, static_cast<unsigned long long>(address));
  for (int i = 0; i < qwords; ++i) {
    uint64_t v = 0;
    if (!SafeRead64(address + 8 * i, &v)) {
      Line("    +%02x <unreadable>", i * 8);
      return;
    }
    char d[640];
    Describe(v, d, sizeof(d));
    Line("    +%02x %s", i * 8, d);
  }
}

// The control's initialization block (168 bytes): the host's interfaces in
// it, from 15254's XAML, get proxies too.
void WrapBlock(uint64_t block) {
  static const struct {
    int offset;
    GUID iid;
  } kFields[] = {
      {0x28, {0x6979BC75, 0x7336, 0x4495, {0x95, 0x7F, 0xFF, 0xF6, 0x9F, 0xA0, 0x55, 0x0D}}},
      {0x30, {0x09A5172D, 0x64B2, 0x4F73, {0x9A, 0x83, 0x0D, 0xB5, 0x50, 0xAC, 0xFF, 0xA2}}},
      {0x38, {0xE447033C, 0xBE88, 0x44D9, {0x98, 0x4E, 0x34, 0x60, 0x53, 0x8F, 0xCF, 0xB2}}},
      {0x48, {0xCD0C29E6, 0xDCF4, 0x4920, {0x82, 0xAB, 0x81, 0x1E, 0x31, 0xFF, 0x00, 0x31}}},
      {0x58, {0xE9842243, 0xDE3C, 0x455F, {0xBB, 0xF9, 0x3B, 0xB3, 0x4F, 0x1D, 0xF0, 0x01}}},
      {0x60, {0xCEAE5095, 0xD115, 0x4C01, {0xB5, 0x8E, 0xD1, 0x6F, 0x6E, 0x77, 0x14, 0xE3}}},
      {0x68, {0x03FB4737, 0x769F, 0x4B1B, {0xA2, 0x88, 0xA4, 0xBE, 0x9C, 0xD1, 0x64, 0x9C}}},
  };
  for (const auto& f : kFields) {
    uint64_t v = 0, vtbl = 0;
    char module[MAX_PATH + 32];
    if (!SafeRead64(block + f.offset, &v) || !v) continue;
    if (!SafeRead64(v, &vtbl) || !ModuleOf(vtbl, module, sizeof(module)) || !LooksLikeComObject(v)) continue;
    *reinterpret_cast<uint64_t*>(block + f.offset) =
        reinterpret_cast<uint64_t>(Wrap(reinterpret_cast<IUnknown*>(v), f.iid));
  }
}

// Faults the process does not expect (first chance): code, where, registers
// and the frame-pointer chain, into the log. Nothing is handled here.
volatile LONG g_crash_lines = 0;

void Where(uint64_t address, char* out, int cap) {
  char module[MAX_PATH + 32];
  if (ModuleOf(address, module, sizeof(module))) {
    snprintf(out, cap, "0x%llx(%s)", static_cast<unsigned long long>(address), module);
  } else {
    snprintf(out, cap, "0x%llx", static_cast<unsigned long long>(address));
  }
}

LONG CALLBACK CrashWatch(EXCEPTION_POINTERS* e) {
  DWORD code = e->ExceptionRecord->ExceptionCode;
  if (t_probing) return EXCEPTION_CONTINUE_SEARCH;
  if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
      code != EXCEPTION_IN_PAGE_ERROR && code != EXCEPTION_STACK_OVERFLOW &&
      code != EXCEPTION_DATATYPE_MISALIGNMENT && code != 0xC0000409 &&
      code != EXCEPTION_PRIV_INSTRUCTION) {
    return EXCEPTION_CONTINUE_SEARCH;
  }
  if (InterlockedIncrement(&g_crash_lines) > 8) return EXCEPTION_CONTINUE_SEARCH;
  ++t_probing;
  const CONTEXT* c = e->ContextRecord;
  char pc[MAX_PATH + 64], lr[MAX_PATH + 64];
  Where(c->Pc, pc, sizeof(pc));
  Where(c->Lr, lr, sizeof(lr));
  Line("!!! exception 0x%08lx at %s, info %llx %llx, lr %s, sp 0x%llx", code, pc,
       static_cast<unsigned long long>(e->ExceptionRecord->NumberParameters > 0
                                           ? e->ExceptionRecord->ExceptionInformation[0] : 0),
       static_cast<unsigned long long>(e->ExceptionRecord->NumberParameters > 1
                                           ? e->ExceptionRecord->ExceptionInformation[1] : 0),
       lr, static_cast<unsigned long long>(c->Sp));
#if defined(_M_ARM64)
  for (int i = 0; i < 29; i += 4) {
    Line("!!!   x%d=%llx x%d=%llx x%d=%llx x%d=%llx", i, static_cast<unsigned long long>(c->X[i]),
         i + 1, static_cast<unsigned long long>(i + 1 < 29 ? c->X[i + 1] : c->Fp), i + 2,
         static_cast<unsigned long long>(i + 2 < 29 ? c->X[i + 2] : c->Lr), i + 3,
         static_cast<unsigned long long>(i + 3 < 29 ? c->X[i + 3] : c->Sp));
  }
  uint64_t fp = c->Fp;
#else
  Line("!!!   r0=%lx r1=%lx r2=%lx r3=%lx r4=%lx r5=%lx r6=%lx r7=%lx r11=%lx", c->R0, c->R1, c->R2, c->R3,
       c->R4, c->R5, c->R6, c->R7, c->R11);
  uint64_t fp = 0;  // frame walking is the 64-bit layout's
#endif
  for (int depth = 0; depth < 16 && fp; ++depth) {
    uint64_t next = 0, ret = 0;
    if (!SafeRead64(fp, &next) || !SafeRead64(fp + 8, &ret)) break;
    char where[MAX_PATH + 64];
    Where(ret, where, sizeof(where));
    Line("!!!   frame %d %s", depth, where);
    if (next <= fp) break;
    fp = next;
  }
  --t_probing;
  return EXCEPTION_CONTINUE_SEARCH;
}

// The windows seen, each subclassed: its messages are counted, and the first
// few of each kind logged, to see where a touch goes.
struct SeenWindow {
  HWND window;
  const char* what;
  WNDPROC old;
  volatile LONG counts[0x400];
};
SeenWindow g_windows[6];
volatile LONG g_window_count = 0;

LRESULT CALLBACK WatchProc(HWND window, UINT message, WPARAM wp, LPARAM lp);

}  // namespace

// The window functions an app's umbrella libraries leave out, from the api
// set XAML itself imports them from; a missing one is left out of the line.
struct WindowApi {
  BOOL(WINAPI* rect)(HWND, RECT*);
  BOOL(WINAPI* client)(HWND, RECT*);
  HWND(WINAPI* parent)(HWND);
  BOOL(WINAPI* visible)(HWND);
  BOOL(WINAPI* enabled)(HWND);
  LONG_PTR(WINAPI* style)(HWND, int);
  LONG_PTR(WINAPI* set_long)(HWND, int, LONG_PTR);
  LRESULT(WINAPI* call_proc)(WNDPROC, HWND, UINT, WPARAM, LPARAM);
  DWORD(WINAPI* owner)(HWND, DWORD*);
  DWORD(WINAPI* in_send)(void*);
};

const WindowApi& WindowFns() {
  static WindowApi api = []() {
    WindowApi a = {};
    HMODULE m = LoadLibraryExW(L"api-ms-win-rtcore-ntuser-window-l1-1-0.dll", nullptr, 0);
    if (!m) m = LoadLibraryExW(L"user32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) return a;
    a.rect = reinterpret_cast<decltype(a.rect)>(GetProcAddress(m, "GetWindowRect"));
    a.client = reinterpret_cast<decltype(a.client)>(GetProcAddress(m, "GetClientRect"));
    a.parent = reinterpret_cast<decltype(a.parent)>(GetProcAddress(m, "GetParent"));
    a.visible = reinterpret_cast<decltype(a.visible)>(GetProcAddress(m, "IsWindowVisible"));
    a.enabled = reinterpret_cast<decltype(a.enabled)>(GetProcAddress(m, "IsWindowEnabled"));
    a.style = reinterpret_cast<decltype(a.style)>(GetProcAddress(m, "GetWindowLongPtrW"));
    a.set_long = reinterpret_cast<decltype(a.set_long)>(GetProcAddress(m, "SetWindowLongPtrW"));
    a.call_proc = reinterpret_cast<decltype(a.call_proc)>(GetProcAddress(m, "CallWindowProcW"));
    a.owner = reinterpret_cast<decltype(a.owner)>(GetProcAddress(m, "GetWindowThreadProcessId"));
    a.in_send = reinterpret_cast<decltype(a.in_send)>(GetProcAddress(m, "InSendMessageEx"));
    return a;
  }();
  return api;
}

void LogWindow(HWND window, const char* what) {
  if (!window) return;
  const WindowApi& w = WindowFns();
  RECT r = {}, c = {};
  if (w.rect) w.rect(window, &r);
  if (w.client) w.client(window, &c);
  Line("window %s %p (thread %lu): screen %ld,%ld-%ld,%ld, client %ldx%ld, parent %p, visible %d, enabled %d, "
       "style %llx, ex %llx",
       what, window, w.owner ? w.owner(window, nullptr) : 0ul, r.left, r.top, r.right, r.bottom, c.right, c.bottom,
       w.parent ? w.parent(window) : nullptr,
       w.visible ? (w.visible(window) ? 1 : 0) : -1, w.enabled ? (w.enabled(window) ? 1 : 0) : -1,
       static_cast<unsigned long long>(w.style ? w.style(window, GWL_STYLE) : 0),
       static_cast<unsigned long long>(w.style ? w.style(window, GWL_EXSTYLE) : 0));
}

namespace {

LRESULT CALLBACK WatchProc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
  for (int i = 0; i < g_window_count; ++i) {
    SeenWindow& seen = g_windows[i];
    if (seen.window != window) continue;
    if (message < 0x400 && InterlockedIncrement(&seen.counts[message]) <= 3) {
      Line("window %s message 0x%x wp %llx lp %llx", seen.what, message, static_cast<unsigned long long>(wp),
           static_cast<unsigned long long>(lp));
      if (message == WM_WINDOWPOSCHANGING && lp) {
        const WINDOWPOS* pos = reinterpret_cast<const WINDOWPOS*>(lp);
        Line("    after %p, %d,%d %dx%d, flags 0x%x", pos->hwndInsertAfter, pos->x, pos->y, pos->cx, pos->cy,
             pos->flags);
      }
      if (message == 0x24d || message == 0x246 || message == 0x249) {
        Line("    sent: %s", WindowFns().in_send ? (WindowFns().in_send(nullptr) & ISMEX_SEND ? "from another thread"
                                                                                       : "not sent (posted, or the system's)")
                                             : "?");
      }
      if (message == WM_WINDOWPOSCHANGING || message == WM_SETFOCUS || message == WM_KILLFOCUS ||
          message == 0x24d || message == WM_NCHITTEST || message == 0x210 || message == 0x246) {
        void* frames[28] = {};
        USHORT n = RtlCaptureStackBackTrace(1, 28, frames, nullptr);
        char text[1400];
        int used = 0;
        text[0] = 0;
        for (USHORT f = 0; f < n && used < static_cast<int>(sizeof(text)) - 80; ++f) {
          char module[80];
          if (ModuleOf(reinterpret_cast<uint64_t>(frames[f]), module, sizeof(module))) {
            used += snprintf(text + used, sizeof(text) - used, " %s", module);
          } else {
            used += snprintf(text + used, sizeof(text) - used, " %p", frames[f]);
          }
        }
        Line("    stack:%s", text);
      }
    }
    return seen.old && WindowFns().call_proc ? WindowFns().call_proc(seen.old, window, message, wp, lp) : 0;
  }
  return 0;
}

// Every 5 s, when the windows got messages since the last report, the counts.
DWORD WINAPI ReportWindows(void*) {
  LONG last = -1;
  for (;;) {
    Sleep(5000);
    LONG total = 0;
    for (int i = 0; i < g_window_count; ++i) {
      for (int m = 0; m < 0x400; ++m) total += g_windows[i].counts[m];
    }
    if (total != last) LogWindows("every 5 s");
    last = total;
  }
}

}  // namespace

bool InputTracing() {
  static const bool on = []() {
    wchar_t value[8] = {};
    return GetEnvironmentVariableW(L"VW_WEBVIEW_TRACE_INPUT", value, 8) && value[0] == L'1';
  }();
  return on;
}

void NoteWindow(HWND window, const char* what) {
  if (!window) return;
  static volatile LONG reporting = 0;
  if (!InterlockedExchange(&reporting, 1)) {
    HANDLE thread = CreateThread(nullptr, 0, &ReportWindows, nullptr, 0, nullptr);
    if (thread) CloseHandle(thread);
  }
  for (int i = 0; i < g_window_count; ++i) {
    if (g_windows[i].window == window) return;
  }
  LogWindow(window, what);
  if (g_window_count >= static_cast<LONG>(ARRAYSIZE(g_windows))) return;
  SeenWindow& seen = g_windows[g_window_count];
  seen.window = window;
  seen.what = what;
  const WindowApi& w = WindowFns();
  if (InputTracing() && w.style && w.set_long && w.call_proc) {
    seen.old = reinterpret_cast<WNDPROC>(w.style(window, GWLP_WNDPROC));
    InterlockedIncrement(&g_window_count);
    LONG_PTR was = w.set_long(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WatchProc));
    Line("window %s: watching its messages (procedure was %p, set: %d)", what, reinterpret_cast<void*>(was),
         was ? 1 : 0);
  } else {
    InterlockedIncrement(&g_window_count);
  }
}

void LogWindows(const char* when) {
  Line("windows %s:", when);
  for (int i = 0; i < g_window_count; ++i) {
    LogWindow(g_windows[i].window, g_windows[i].what);
    if (!InputTracing()) continue;
    char list[600];
    int n = 0;
    list[0] = 0;
    for (int m = 0; m < 0x400 && n < static_cast<int>(sizeof(list)) - 24; ++m) {
      if (g_windows[i].counts[m]) n += snprintf(list + n, sizeof(list) - n, " %x:%ld", m, g_windows[i].counts[m]);
    }
    Line("  messages to %s:%s", g_windows[i].what, n ? list : " none");
  }
}

bool IsOpen() { return g_file != INVALID_HANDLE_VALUE; }

static BOOL CALLBACK OpenOnce(PINIT_ONCE, PVOID param, PVOID*) {
  wchar_t dir[MAX_PATH] = {};
  const wchar_t* given = static_cast<const wchar_t*>(param);
  const char* where = "given";
  if (given && *given) {
    wcsncpy_s(dir, given, _TRUNCATE);
  } else if (GetEnvironmentVariableW(L"VW_WEBVIEW_TRACE_DIR", dir, MAX_PATH)) {
    where = "VW_WEBVIEW_TRACE_DIR";
  } else if (LocalFolder(dir, MAX_PATH)) {
    where = "LocalFolder";
  } else if (GetTempPathW(MAX_PATH, dir)) {
    where = "temp";
    size_t n = wcslen(dir);
    if (n && dir[n - 1] == L'\\') dir[n - 1] = 0;
  } else {
    return TRUE;
  }
  wchar_t path[MAX_PATH + 32];
  swprintf_s(path, L"%s\\webview-trace.log", dir);
  g_file = CreateFile2(path, FILE_APPEND_DATA, FILE_SHARE_READ, OPEN_ALWAYS,
                       nullptr);
  g_start = GetTickCount64();
  if (g_file != INVALID_HANDLE_VALUE) {
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    char exe8[MAX_PATH * 3];
    Utf8(exe, exe8, sizeof(exe8));
    Line("==== trace opened in %s (pid %lu), folder from %s", exe8, GetCurrentProcessId(), where);
    AddVectoredExceptionHandler(1, CrashWatch);
  }
  return TRUE;
}

bool Open(const wchar_t* dir) {
  InitOnceExecuteOnce(&g_open_once, OpenOnce, const_cast<wchar_t*>(dir), nullptr);
  return IsOpen();
}

void Line(const char* format, ...) {
  if (g_file == INVALID_HANDLE_VALUE) return;
  char buf[8192];
  int n = snprintf(buf, sizeof(buf), "%8llu T%-5lu ",
                   static_cast<unsigned long long>(GetTickCount64() - g_start),
                   GetCurrentThreadId());
  va_list args;
  va_start(args, format);
  int m = vsnprintf(buf + n, sizeof(buf) - n - 2, format, args);
  va_end(args);
  if (m < 0) m = 0;
  n += m;
  if (n > static_cast<int>(sizeof(buf)) - 3) n = sizeof(buf) - 3;
  buf[n++] = '\r';
  buf[n++] = '\n';
  WriteRaw(buf, n);
}

IUnknown* Wrap(IUnknown* real, REFIID iid) {
  if (!VW_TRACE_PROXIES || !real || IsProxy(real)) return real;
  const Iface* info = FindIface(iid);
  if (!info) return real;
  AcquireSRWLockExclusive(&g_proxy_lock);
  for (int i = 0; i < g_proxy_count; ++i) {
    Proxy* p = g_proxies[i];
    if (p->real == real && IsEqualGUID(p->iid, iid)) {
      ReleaseSRWLockExclusive(&g_proxy_lock);
      return reinterpret_cast<IUnknown*>(p);
    }
  }
  if (g_proxy_count == ARRAYSIZE(g_proxies)) {
    ReleaseSRWLockExclusive(&g_proxy_lock);
    return real;
  }
  Proxy* p = static_cast<Proxy*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(Proxy)));
  if (!p) {
    ReleaseSRWLockExclusive(&g_proxy_lock);
    return real;
  }
  p->vtbl = kThunks;
  p->real = real;
  p->info = info;
  p->iid = iid;
  p->id = g_proxy_count + 1;
  g_proxies[g_proxy_count++] = p;
  ReleaseSRWLockExclusive(&g_proxy_lock);
  char d[640];
  Describe(reinterpret_cast<uint64_t>(real), d, sizeof(d));
  Line("wrap %s#%d = %s", info->name, p->id, d);
  return reinterpret_cast<IUnknown*>(p);
}

}  // namespace vw_trace

using namespace vw_trace;

// EdgeHTML's CreateControlInputEx: edgehtml.dll (ARM64) keeps what
// GetProcAddress gave it in a global at RVA 0x1576e50, next to the name at
// 0x40e698. When this is that build, the global gets a logging stand-in: who
// asks for the WebView's input source, on what thread, for what window.
using CreateControlInputFn = HRESULT(WINAPI*)(IUnknown*, REFIID, void**);
CreateControlInputFn g_real_create_input = nullptr;

HRESULT WINAPI LoggedCreateControlInputEx(IUnknown* window, REFIID riid, void** out) {
  char d[600];
  Describe(reinterpret_cast<uint64_t>(window), d, sizeof(d));
  wchar_t iid[40] = {};
  StringFromGUID2(riid, iid, 40);
  Line("edge input: CreateControlInputEx(%s, %ls) on thread %lu", d, iid, GetCurrentThreadId());
  HRESULT hr = g_real_create_input ? g_real_create_input(window, riid, out) : E_NOTIMPL;
  Describe(out ? reinterpret_cast<uint64_t>(*out) : 0, d, sizeof(d));
  Line("edge input: CreateControlInputEx = 0x%08lx, %s", hr, d);
  return hr;
}

void HookEdgeInput() {
  static bool done = false;
  if (!VW_TRACE_PROXIES || done || !InputTracing()) return;
  HMODULE edge = GetModuleHandleW(L"edgehtml.dll");
  if (!edge) return;
  done = true;
  const char* name = reinterpret_cast<const char*>(edge) + 0x40e698;
  if (!Readable(reinterpret_cast<uint64_t>(name), 21) || memcmp(name, "CreateControlInputEx", 21) != 0) {
    Line("edge input: not the edgehtml.dll build the offsets are for");
    return;
  }
  HMODULE ui = GetModuleHandleW(L"Windows.UI.dll");
  if (!ui) ui = LoadLibraryExW(L"Windows.UI.dll", nullptr, 0);
  g_real_create_input = ui ? reinterpret_cast<CreateControlInputFn>(GetProcAddress(ui, "CreateControlInputEx")) : nullptr;
  auto* slot = reinterpret_cast<CreateControlInputFn volatile*>(reinterpret_cast<char*>(edge) + 0x1576e50);
  Line("edge input: edgehtml's cached CreateControlInputEx was %p; now logged", reinterpret_cast<void*>(*slot));
  *slot = &LoggedCreateControlInputEx;
}

// How a touch finds EdgeHTML's input window: the
// control input (Windows.UI) makes a composition input sink for its window
// (slot 4 of its interface at +0x78, through dcomp #1019 =
// win32u!NtCreateCompositionInputSink), and a visual can be given an object
// through dcomp's private visual interface (slot 42, property 0x14; slot 46
// is what DCompositionAttachMouse*ToHwnd use). Both vtables are patched here
// to log who calls them with what (ARM64 offsets, checked first).
using SlotFn = HRESULT(STDMETHODCALLTYPE*)(void*, void*, void*, void*, void*);
SlotFn g_sink_original = nullptr;
SlotFn g_visual42_original = nullptr;
SlotFn g_visual46_original = nullptr;
int g_visual_logged = 0;

const char* CallerOf(void* address, char* out, int cap) {
  if (!ModuleOf(reinterpret_cast<uint64_t>(address), out, cap)) snprintf(out, cap, "%p", address);
  return out;
}

HRESULT STDMETHODCALLTYPE LoggedSink(void* self, void* out, void* a3, void* a4, void* a5) {
  HRESULT hr = g_sink_original(self, out, a3, a4, a5);
  char caller[96];
  Line("sink: control input %p: input sink = 0x%08lx, handle %p, from %s", self, hr,
       out ? *reinterpret_cast<void**>(out) : nullptr, CallerOf(_ReturnAddress(), caller, sizeof(caller)));
  return hr;
}

HRESULT STDMETHODCALLTYPE LoggedVisual42(void* self, void* value, void* a3, void* a4, void* a5) {
  HRESULT hr = g_visual42_original(self, value, a3, a4, a5);
  if (g_visual_logged < 60) {
    ++g_visual_logged;
    char caller[96];
    Line("sink: visual %p slot 42 (property 0x14) <- %p = 0x%08lx, from %s", self, value, hr,
         CallerOf(_ReturnAddress(), caller, sizeof(caller)));
  }
  return hr;
}

HRESULT STDMETHODCALLTYPE LoggedVisual46(void* self, void* window, void* kind, void* flags, void* a5) {
  HRESULT hr = g_visual46_original(self, window, kind, flags, a5);
  char caller[96];
  Line("sink: visual %p slot 46 (window %p, kind %llu, flags %llu) = 0x%08lx, from %s", self, window,
       static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(kind)),
       static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(flags)), hr,
       CallerOf(_ReturnAddress(), caller, sizeof(caller)));
  return hr;
}

void LogStack(const char* what) {
  void* frames[24] = {};
  USHORT n = RtlCaptureStackBackTrace(1, 24, frames, nullptr);
  char text[1400];
  int used = 0;
  text[0] = 0;
  for (USHORT f = 0; f < n && used < static_cast<int>(sizeof(text)) - 80; ++f) {
    char module[80];
    used += snprintf(text + used, sizeof(text) - used, " %s", CallerOf(frames[f], module, sizeof(module)));
  }
  Line("    %s stack:%s", what, text);
}

void LogMemory(const char* what, const void* p, int bytes) {
  if (!p || !Readable(reinterpret_cast<uint64_t>(p), bytes)) return;
  char text[600];
  int used = 0;
  for (int i = 0; i < bytes / 8 && used < static_cast<int>(sizeof(text)) - 24; ++i) {
    used += snprintf(text + used, sizeof(text) - used, " %llx",
                     static_cast<unsigned long long>(reinterpret_cast<const uint64_t*>(p)[i]));
  }
  Line("    %s:%s", what, text);
}

// Windows.UI's input sinks, at the system calls (its import table) and at the
// control input's interface at +0x58 (vtable 0x149c0: slot 3 makes the
// implicit sinks for a window it is given).
using NtFn = LONG(WINAPI*)(void*, void*, void*, void*, void*, void*);
NtFn g_implicit_original = nullptr;
NtFn g_explicit_original = nullptr;
SlotFn g_route3_original = nullptr;
SlotFn g_route4_original = nullptr;
SlotFn g_sink3_original = nullptr;

LONG WINAPI LoggedImplicitSink(void* a1, void* a2, void* a3, void* a4, void* a5, void* a6) {
  LONG status = g_implicit_original(a1, a2, a3, a4, a5, a6);
  Line("sink: NtCreateImplicitCompositionInputSink(%p, %p, %p, %p, %p, %p) = 0x%08lx", a1, a2, a3, a4, a5, a6,
       status);
  LogMemory("arg1", a1, 64);
  LogMemory("arg2", a2, 64);
  LogMemory("arg3", a3, 64);
  LogStack("implicit sink");
  return status;
}

LONG WINAPI LoggedExplicitSink(void* a1, void* a2, void* a3, void* a4, void* a5, void* a6) {
  LONG status = g_explicit_original(a1, a2, a3, a4, a5, a6);
  Line("sink: NtCreateCompositionInputSink(%p, %p, %p, %p) = 0x%08lx", a1, a2, a3, a4, status);
  LogMemory("arg1", a1, 128);
  LogStack("sink");
  return status;
}

HRESULT STDMETHODCALLTYPE LoggedRoute3(void* self, void* a2, void* a3, void* a4, void* a5) {
  HRESULT hr = g_route3_original(self, a2, a3, a4, a5);
  Line("sink: control input +0x58 slot 3 (%p, %p, %p) = 0x%08lx", self, a2, a3, hr);
  LogStack("slot 3");
  return hr;
}

HRESULT STDMETHODCALLTYPE LoggedRoute4(void* self, void* a2, void* a3, void* a4, void* a5) {
  HRESULT hr = g_route4_original(self, a2, a3, a4, a5);
  Line("sink: control input +0x58 slot 4 (%p, %p, %p) = 0x%08lx", self, a2, a3, hr);
  LogStack("slot 4");
  return hr;
}

HRESULT STDMETHODCALLTYPE LoggedSink3(void* self, void* out, void* a3, void* a4, void* a5) {
  HRESULT hr = g_sink3_original(self, out, a3, a4, a5);
  Line("sink: control input +0x78 slot 3 (get sink) = 0x%08lx, %p", hr, out ? *reinterpret_cast<void**>(out) : nullptr);
  LogStack("get sink");
  return hr;
}

bool PatchImport(const wchar_t* module_name, uint32_t iat, const char* target_name, void* hook, NtFn* original) {
  HMODULE module = GetModuleHandleW(module_name);
  if (!module) return false;
  void** entry = reinterpret_cast<void**>(reinterpret_cast<char*>(module) + iat);
  HMODULE win32u = GetModuleHandleW(L"win32u.dll");
  void* expected = win32u ? reinterpret_cast<void*>(GetProcAddress(win32u, target_name)) : nullptr;
  if (!expected || *entry != expected) {
    Line("sink: %ls import %x is not %s", module_name, iat, target_name);
    return false;
  }
  ULONG old = 0;
  if (!VirtualProtectFromApp(entry, sizeof(void*), PAGE_READWRITE, &old)) {
    Line("sink: %ls imports not writable (error %lu)", module_name, GetLastError());
    return false;
  }
  *original = reinterpret_cast<NtFn>(*entry);
  *entry = hook;
  VirtualProtectFromApp(entry, sizeof(void*), old, &old);
  Line("sink: %ls import of %s logged", module_name, target_name);
  return true;
}

bool PatchSlot(const wchar_t* module_name, uint32_t vtable, int slot, uint32_t expected, void* hook, SlotFn* original) {
  HMODULE module = GetModuleHandleW(module_name);
  if (!module) {
    Line("sink: %ls is not loaded", module_name);
    return false;
  }
  void** entry = reinterpret_cast<void**>(reinterpret_cast<char*>(module) + vtable + 8 * slot);
  if (*entry != reinterpret_cast<char*>(module) + expected) {
    Line("sink: %ls vtable %x slot %d is not the one the offsets are for", module_name, vtable, slot);
    return false;
  }
  ULONG old = 0;
  if (!VirtualProtectFromApp(entry, sizeof(void*), PAGE_READWRITE, &old)) {
    Line("sink: %ls vtable not writable (error %lu)", module_name, GetLastError());
    return false;
  }
  *original = reinterpret_cast<SlotFn>(*entry);
  *entry = hook;
  VirtualProtectFromApp(entry, sizeof(void*), old, &old);
  Line("sink: %ls vtable %x slot %d logged", module_name, vtable, slot);
  return true;
}

void vw_trace::HookInputSinks() {
  static bool done = false;
  if (!VW_TRACE_PROXIES || done || !InputTracing()) return;
  done = true;
  PatchSlot(L"Windows.UI.dll", 0x14e08, 4, 0x60030, reinterpret_cast<void*>(&LoggedSink), &g_sink_original);
  PatchSlot(L"dcomp.dll", 0x13c10, 42, 0x53480, reinterpret_cast<void*>(&LoggedVisual42), &g_visual42_original);
  PatchSlot(L"dcomp.dll", 0x13c10, 46, 0xb0b50, reinterpret_cast<void*>(&LoggedVisual46), &g_visual46_original);
  PatchSlot(L"Windows.UI.dll", 0x149c0, 3, 0x5fef0, reinterpret_cast<void*>(&LoggedRoute3), &g_route3_original);
  PatchSlot(L"Windows.UI.dll", 0x149c0, 4, 0x5ffc0, reinterpret_cast<void*>(&LoggedRoute4), &g_route4_original);
  PatchSlot(L"Windows.UI.dll", 0x14e08, 3, 0x5ffe0, reinterpret_cast<void*>(&LoggedSink3), &g_sink3_original);
  PatchImport(L"Windows.UI.dll", 0xfda20, "NtCreateImplicitCompositionInputSink", reinterpret_cast<void*>(&LoggedImplicitSink),
              &g_implicit_original);
  PatchImport(L"Windows.UI.dll", 0xfd8b0, "NtCreateCompositionInputSink", reinterpret_cast<void*>(&LoggedExplicitSink),
              &g_explicit_original);
}

extern "C" void* vw_trace_call(Proxy* p, uint64_t slot, uint64_t* regs) {
  // Pointers the trace has proxies for are handed over as their proxies, so
  // that what the callee does with them is seen too, and so that a sender
  // compared with a stored pointer matches.
  for (int i = 1; i < 8; ++i) {
    if (LooksLikePointer(regs[i])) {
      if (Proxy* q = FindByReal(regs[i])) regs[i] = reinterpret_cast<uint64_t>(q);
    }
  }
  if (slot == 1 || slot == 2) return p->real;

  CallRecord* rec = nullptr;
  if (t_depth < 64) {
    CallRecord& r = t_calls[t_depth];
    r.regs = regs;
    r.readable = 0;
    r.plain = 0;
    for (int i = 1; i < 8; ++i) {
      if (SafeRead64(regs[i], &r.before[i])) r.readable |= 1 << i;
    }
    rec = &r;
  }
  ++t_depth;

  char nb[32];
  const char* name = MethodName(p, slot, nb, sizeof(nb));
  if (slot == 0) {
    char iid[96];
    GuidName(regs[1], iid, sizeof(iid));
    char caller[MAX_PATH + 64] = "?";
    ModuleOf(regs[-1], caller, sizeof(caller));
    Line("> %s#%d.QI %s from %s", p->info->name, p->id, iid, caller);
    return p->real;
  }
  char args[7][640];
  for (int i = 1; i < 7; ++i) Describe(regs[i], args[i], sizeof(args[i]));
  // The caller: the thunk's frame keeps its return address just below regs.
  char caller[MAX_PATH + 64] = "?";
  if (!ModuleOf(regs[-1], caller, sizeof(caller))) {
    snprintf(caller, sizeof(caller), "0x%llx", static_cast<unsigned long long>(regs[-1]));
  }
  Line("> %s#%d.%llu %s (%s, %s, %s, %s, %s, %s) from %s", p->info->name, p->id,
       static_cast<unsigned long long>(slot), name, args[1], args[2], args[3],
       args[4], args[5], args[6], caller);
  // What the pointer arguments point at: an object's interfaces, the first
  // 64 bytes of a structure.
  for (int i = 1; i < 7; ++i) {
    char deep[2400];
    Kind k = DescribeDeep(regs[i], deep, sizeof(deep));
    if (k == kBlock && rec) {
      rec->plain |= 1 << i;
      for (int q = 0; q < 8; ++q) SafeRead64(regs[i] + 8 * q, &rec->block[i][q]);
    }
    if (k == kBlock || (k == kObject && strchr(deep, ' '))) Line("    arg%d %s", i, deep);
  }
  HookEdgeInput();
  if (IsEqualGUID(p->iid, kIidControl) && slot == 7) {
    DumpBlock("initialization block", regs[1], 21);
    uint64_t host = 0;
    if (SafeRead64(regs[1] + 0x10, &host)) NoteWindow(reinterpret_cast<HWND>(host), "host");
    WrapBlock(regs[1]);
  }
  if (p->info && !strcmp(p->info->name, "EventSink") && slot == 9) LogWindows("at NavigationCompleted");
  return p->real;
}

extern "C" void vw_trace_return(Proxy* p, uint64_t slot, uint64_t result,
                                uint64_t* regs) {
  if (slot == 1 || slot == 2) return;
  CallRecord* r = nullptr;
  if (t_depth > 0) {
    --t_depth;
    if (t_depth < 64 && t_calls[t_depth].regs == regs) r = &t_calls[t_depth];
  }
  if (slot == 0) {
    GUID iid;
    memcpy(&iid, reinterpret_cast<const void*>(regs[1]), sizeof(iid));
    char text[96];
    GuidName(regs[1], text, sizeof(text));
    Line("< %s#%d.QI %s = 0x%08llx", p->info->name, p->id, text,
         static_cast<unsigned long long>(result & 0xFFFFFFFF));
    if (static_cast<HRESULT>(result) == S_OK && regs[2]) {
      void** out = reinterpret_cast<void**>(regs[2]);
      *out = Wrap(static_cast<IUnknown*>(*out), iid);
    }
    return;
  }
  char nb[32];
  const char* name = MethodName(p, slot, nb, sizeof(nb));
  char outs[1400] = "";
  if (r) {
    size_t used = 0;
    for (int i = 1; i < 8; ++i) {
      uint64_t after = 0;
      if (!(r->readable & (1 << i)) || !SafeRead64(regs[i], &after) ||
          after == r->before[i]) {
        continue;
      }
      char d[640];
      Describe(after, d, sizeof(d));
      int n = snprintf(outs + used, sizeof(outs) - used, " out%d=%s", i, d);
      if (n < 0 || used + n >= sizeof(outs)) break;
      used += n;
    }
  }
  Line("< %s#%d.%llu %s = 0x%08llx%s", p->info->name, p->id,
       static_cast<unsigned long long>(slot), name,
       static_cast<unsigned long long>(result & 0xFFFFFFFF), outs);
  if (r) {
    for (int i = 1; i < 7; ++i) {
      char deep[2400];
      if (r->plain & (1 << i)) {
        uint64_t now[8] = {};
        for (int q = 0; q < 8; ++q) SafeRead64(regs[i] + 8 * q, &now[q]);
        if (memcmp(now, r->block[i], sizeof(now)) != 0) {
          DescribeDeep(regs[i], deep, sizeof(deep));
          Line("    arg%d after %s", i, deep);
        }
      } else if ((r->readable & (1 << i))) {
        uint64_t after = 0;
        if (SafeRead64(regs[i], &after) && after != r->before[i] &&
            DescribeDeep(after, deep, sizeof(deep)) != kValue) {
          Line("    out%d %s", i, deep);
        }
      }
    }
  }

  if (static_cast<HRESULT>(result) != S_OK) return;
  if (p->info && !strcmp(p->info->name, "WindowlessHost") && slot == 5) {
    uint64_t input = 0;
    if (SafeRead64(regs[2] + 8, &input)) {
      NoteWindow(reinterpret_cast<HWND>(input), "input");
      HWND parent = WindowFns().parent ? WindowFns().parent(reinterpret_cast<HWND>(input)) : nullptr;
      NoteWindow(parent, "core window");
    }
  }
  if (IsEqualGUID(p->iid, kIidControl) && slot == 44 && regs[1]) {
    void** out = reinterpret_cast<void**>(regs[1]);
    *out = Wrap(static_cast<IUnknown*>(*out), kIidCore);
  } else if (IsEqualGUID(p->iid, kIidServiceProvider) && slot == 3 && regs[3]) {
    GUID iid;
    memcpy(&iid, reinterpret_cast<const void*>(regs[2]), sizeof(iid));
    void** out = reinterpret_cast<void**>(regs[3]);
    *out = Wrap(static_cast<IUnknown*>(*out), iid);
  }
}
