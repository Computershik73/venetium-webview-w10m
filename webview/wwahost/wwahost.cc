// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// wwahost.cc -- our VenetiumWebApps.dll: hosted web apps ("PWA": a package
// whose StartPage is a web address) on Venetium.
//
// Such an app has no code of its own: WWAHost.exe opens its page in EdgeHTML.
// WWAHost.exe has a door for a DLL, though: the string value "WWAInject" of
//   HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Image File Execution
//   Options\wwahost.exe
// names one, which it loads as it starts, and whose CreateHostModule it calls
// on its main thread, in the multithreaded apartment, right before
// CoreApplication.Run. When the app is a hosted one, this does not return:
// a XAML app with one WebView -- Venetium, through our EdgeManager.dll --
// runs in its place, in the same process, under the same package. Every other
// HTML app (its pages are in its package, and use WinRT from script) goes on as
// if we were not there; so does a hosted one when the engine is not here or
// has let it down twice (guard.h), or when it is named in edgehtml-apps.txt
// beside this DLL.
//
// WWAHost.exe ends every HTML app when the DLL of WWAInject does not load:
// the value must go before the file does.
//
// The log is webapp-trace.log in the app's LocalFolder: addresses without
// queries and fragments.

#include <windows.h>
#include <appmodel.h>
#include <unknwn.h>

#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.ApplicationModel.Activation.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.Devices.Geolocation.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Display.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Pickers.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.System.Threading.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Interop.h>
#include <winrt/Windows.UI.Xaml.Markup.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Media.Imaging.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../edgemanager/guard.h"
#include "../edgemanager/hostedapp.h"
#include "../edgemanager/json.h"
#include "rules.h"

namespace vw_webapp {
extern const char kPageScript[];
}

namespace {

using namespace winrt;
using namespace winrt::Windows::ApplicationModel;
using namespace winrt::Windows::ApplicationModel::Activation;
using namespace winrt::Windows::ApplicationModel::DataTransfer;
using namespace winrt::Windows::Devices::Geolocation;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Storage;
using namespace winrt::Windows::UI::Core;
using namespace winrt::Windows::UI::ViewManagement;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Controls;
using winrt::Windows::Graphics::Display::DisplayInformation;
using winrt::Windows::System::Launcher;
using winrt::Windows::System::MemoryManager;
using vw_json::Value;
using Color = winrt::Windows::UI::Color;

HMODULE g_self = nullptr;

// --- text and the log ---------------------------------------------------------------

std::wstring Wide(const char* text, size_t size = std::string::npos) {
  if (!text) return {};
  const int in = static_cast<int>(size == std::string::npos ? strlen(text) : size);
  const int n = MultiByteToWideChar(CP_UTF8, 0, text, in, nullptr, 0);
  std::wstring out(n, 0);
  if (n) MultiByteToWideChar(CP_UTF8, 0, text, in, &out[0], n);
  return out;
}

std::string Narrow(std::wstring_view text) {
  const int in = static_cast<int>(text.size());
  const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), in, nullptr, 0, nullptr, nullptr);
  std::string out(n, 0);
  if (n) WideCharToMultiByte(CP_UTF8, 0, text.data(), in, &out[0], n, nullptr, nullptr);
  return out;
}

std::wstring Shown(std::wstring url) {
  const size_t end = url.find_first_of(L"?#");
  if (end != std::wstring::npos) url.replace(end + 1, std::wstring::npos, L"...");
  if (url.size() > 300) url.resize(300);
  return url;
}

void Log(const wchar_t* format, ...) {
  static const HANDLE file = []() -> HANDLE {
    std::wstring path;
    try {
      path = ApplicationData::Current().LocalFolder().Path();
    } catch (...) {
      return INVALID_HANDLE_VALUE;
    }
    path += L"\\webapp-trace.log";
    WIN32_FILE_ATTRIBUTE_DATA old = {};
    const bool full = GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &old) && old.nFileSizeLow > 512 * 1024;
    return CreateFile2(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       full ? CREATE_ALWAYS : OPEN_ALWAYS, nullptr);
  }();
  if (file == INVALID_HANDLE_VALUE) return;
  wchar_t text[1024];
  SYSTEMTIME t;
  GetLocalTime(&t);
  const int n = swprintf_s(text, L"%04d-%02d-%02d %02d:%02d:%02d.%03d  ", t.wYear, t.wMonth, t.wDay, t.wHour,
                           t.wMinute, t.wSecond, t.wMilliseconds);
  va_list args;
  va_start(args, format);
  _vsnwprintf_s(text + n, _countof(text) - n, _TRUNCATE, format, args);
  va_end(args);
  const std::string line = Narrow(text) + "\r\n";
  DWORD written = 0;
  WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
}

void LogError(const wchar_t* what, hresult_error const& e) {
  Log(L"%ls: 0x%08x %ls", what, static_cast<unsigned>(e.code()), e.message().c_str());
}

// --- the app --------------------------------------------------------------------------

struct Manifest {
  std::wstring start_page;
  std::wstring name;         // as the manifest has it, or the package's display name
  std::wstring splash;       // the image's path in the package
  std::wstring background;   // "#rrggbb", or empty
  vw_webapp::Rules rules;
};

Manifest g_manifest;
std::wstring g_guard_file;

std::wstring ReadText(const std::wstring& path) {
  HANDLE file = CreateFile2(path.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
  if (file == INVALID_HANDLE_VALUE) return {};
  std::string bytes;
  char part[4096];
  DWORD got = 0;
  while (bytes.size() < 4 * 1024 * 1024 && ReadFile(file, part, sizeof(part), &got, nullptr) && got) {
    bytes.append(part, got);
  }
  CloseHandle(file);
  if (bytes.size() >= 2 && bytes[0] == '\xff' && bytes[1] == '\xfe') {
    return std::wstring(reinterpret_cast<const wchar_t*>(bytes.data() + 2), bytes.size() / 2 - 1);
  }
  const size_t skip = bytes.rfind("\xef\xbb\xbf", 0) == 0 ? 3 : 0;
  return Wide(bytes.data() + skip, bytes.size() - skip);
}

std::wstring FolderOf(HMODULE module) {
  wchar_t path[MAX_PATH] = {};
  GetModuleFileNameW(module, path, MAX_PATH);
  std::wstring out(path);
  out.resize(out.find_last_of(L'\\') == std::wstring::npos ? 0 : out.find_last_of(L'\\'));
  return out;
}

using winrt::Windows::Data::Xml::Dom::IXmlNode;
using winrt::Windows::Data::Xml::Dom::XmlDocument;
using winrt::Windows::Data::Xml::Dom::XmlElement;

std::wstring LocalName(IXmlNode const& node) {
  std::wstring name(node.NodeName());
  const size_t colon = name.find(L':');
  return colon == std::wstring::npos ? name : name.substr(colon + 1);
}

// Every element below |node| whose name is |name|, whatever its prefix.
void Find(IXmlNode const& node, const wchar_t* name, std::vector<XmlElement>* out) {
  for (IXmlNode child = node.FirstChild(); child; child = child.NextSibling()) {
    auto element = child.try_as<XmlElement>();
    if (!element) continue;
    if (LocalName(element) == name) out->push_back(element);
    Find(element, name, out);
  }
}

// The manifest of the running application, when its start page is a web address.
bool ReadManifest(Manifest* out) {
  wchar_t id[256] = {};
  UINT32 length = _countof(id);
  if (GetCurrentApplicationUserModelId(&length, id) != ERROR_SUCCESS) return false;
  const std::wstring whole(id);
  const size_t bang = whole.rfind(L'!');
  if (bang == std::wstring::npos) return false;
  const std::wstring app = whole.substr(bang + 1);

  wchar_t folder[MAX_PATH] = {};
  length = _countof(folder);
  if (GetCurrentPackagePath(&length, folder) != ERROR_SUCCESS) return false;
  const std::wstring text = ReadText(std::wstring(folder) + L"\\AppxManifest.xml");
  // Most HTML apps end here, without a parser.
  if (text.find(L"StartPage=\"http") == std::wstring::npos && text.find(L"StartPage='http") == std::wstring::npos) {
    return false;
  }
  XmlDocument xml;
  xml.LoadXml(text);
  std::vector<XmlElement> apps;
  Find(xml, L"Application", &apps);
  for (auto const& element : apps) {
    if (std::wstring(element.GetAttribute(L"Id")) != app) continue;
    out->start_page = element.GetAttribute(L"StartPage");
    if (!vw_webapp::IsWeb(out->start_page)) return false;
    std::vector<XmlElement> found;
    Find(element, L"Rule", &found);
    std::vector<vw_webapp::Rule> rules;
    for (auto const& rule : found) {
      if (!rule.ParentNode() || LocalName(rule.ParentNode()) != L"ApplicationContentUriRules") continue;
      rules.push_back({std::wstring(rule.GetAttribute(L"Type")) != L"exclude", std::wstring(rule.GetAttribute(L"Match"))});
    }
    out->rules = vw_webapp::Rules(out->start_page, std::move(rules));
    found.clear();
    Find(element, L"VisualElements", &found);
    if (!found.empty()) {
      out->name = found[0].GetAttribute(L"DisplayName");
      out->background = found[0].GetAttribute(L"BackgroundColor");
    }
    found.clear();
    Find(element, L"SplashScreen", &found);
    if (!found.empty()) {
      out->splash = found[0].GetAttribute(L"Image");
      const std::wstring own(found[0].GetAttribute(L"BackgroundColor"));
      if (!own.empty()) out->background = own;
    }
    if (out->name.empty() || out->name.rfind(L"ms-resource:", 0) == 0) {
      try {
        out->name = Package::Current().DisplayName();
      } catch (...) {
        out->name.clear();
      }
    }
    return true;
  }
  return false;
}

// Whether edgehtml-apps.txt beside this DLL names the package (its family name
// or the name alone, one to a line).
bool KeptOnEdge() {
  const std::wstring list = ReadText(FolderOf(g_self) + L"\\edgehtml-apps.txt");
  if (list.empty()) return false;
  std::wstring family, name;
  try {
    family = vw_webapp::Lower(Package::Current().Id().FamilyName());
    name = vw_webapp::Lower(Package::Current().Id().Name());
  } catch (...) {
    return false;
  }
  size_t at = 0;
  while (at < list.size()) {
    size_t end = list.find_first_of(L"\r\n", at);
    if (end == std::wstring::npos) end = list.size();
    std::wstring line = vw_webapp::Lower(std::wstring_view(list).substr(at, end - at));
    while (!line.empty() && (line.back() == L' ' || line.back() == L'\t')) line.pop_back();
    if (!line.empty() && (line == family || line == name)) return true;
    at = end + 1;
  }
  return false;
}

// --- the engine ------------------------------------------------------------------------

struct Engine {
  decltype(&venetium_w10m_tab_create) tab_create;
  decltype(&venetium_w10m_tab_navigate) tab_navigate;
  decltype(&venetium_w10m_tab_close) tab_close;
  decltype(&venetium_w10m_back_button) back_button;
  decltype(&venetium_w10m_app_state) app_state;
  decltype(&venetium_w10m_memory_pressure) memory_pressure;
  decltype(&venetium_w10m_memory_status) memory_status;
  decltype(&venetium_w10m_dialog_reply) dialog_reply;
  decltype(&venetium_w10m_file_reply) file_reply;
  decltype(&venetium_w10m_clipboard_phone_text) clipboard_phone_text;
  decltype(&venetium_w10m_webview_bridge_post) bridge_post;
};
Engine g_engine = {};

// Once the router has loaded it. Everything here has to be in the engine; none
// of it is new.
bool ResolveEngine() {
  HMODULE module = GetModuleHandleW(L"venetium_engine.dll");
  bool ok = module != nullptr;
  auto get = [&](auto* entry, const char* name) {
    if (!module) return;
    *entry = reinterpret_cast<std::remove_reference_t<decltype(*entry)>>(GetProcAddress(module, name));
    if (*entry) return;
    ok = false;
    Log(L"the engine has no %hs", name);
  };
  get(&g_engine.tab_create, "venetium_w10m_tab_create");
  get(&g_engine.tab_navigate, "venetium_w10m_tab_navigate");
  get(&g_engine.tab_close, "venetium_w10m_tab_close");
  get(&g_engine.back_button, "venetium_w10m_back_button");
  get(&g_engine.app_state, "venetium_w10m_app_state");
  get(&g_engine.memory_pressure, "venetium_w10m_memory_pressure");
  get(&g_engine.memory_status, "venetium_w10m_memory_status");
  get(&g_engine.dialog_reply, "venetium_w10m_dialog_reply");
  get(&g_engine.file_reply, "venetium_w10m_file_reply");
  get(&g_engine.clipboard_phone_text, "venetium_w10m_clipboard_phone_text");
  get(&g_engine.bridge_post, "venetium_w10m_webview_bridge_post");
  return ok;
}

// The user's language is one the messages have Russian for, else English.
bool Russian() {
  static const bool russian = []() {
    try {
      auto languages = winrt::Windows::Globalization::ApplicationLanguages::Languages();
      if (!languages.Size()) return false;
      const std::wstring first(languages.GetAt(0));
      for (const wchar_t* one : {L"ru", L"uk", L"be", L"kk"}) {
        if (first.rfind(one, 0) == 0) return true;
      }
    } catch (...) {
    }
    return false;
  }();
  return russian;
}
const wchar_t* Say(const wchar_t* russian, const wchar_t* english) { return Russian() ? russian : english; }

// "#rgb", "#rrggbb" or "#aarrggbb" (a manifest's), or the canvas's "#rrggbb".
bool ParseColor(std::wstring_view text, Color* out) {
  if (text.empty() || text[0] != L'#') return false;
  uint32_t value = 0;
  for (wchar_t c : text.substr(1)) {
    const int digit = c >= L'0' && c <= L'9' ? c - L'0' : c >= L'a' && c <= L'f' ? c - L'a' + 10
                      : c >= L'A' && c <= L'F' ? c - L'A' + 10 : -1;
    if (digit < 0) return false;
    value = value * 16 + digit;
  }
  if (text.size() == 4) {
    value = ((value >> 8) * 0x11 << 16) | (((value >> 4) & 15) * 0x11 << 8) | ((value & 15) * 0x11);
  } else if (text.size() != 7 && text.size() != 9) {
    return false;
  }
  *out = Color{255, static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
  return true;
}

bool IsDark(Color c) { return c.R * 299 + c.G * 587 + c.B * 114 < 128000; }

// --- the window -------------------------------------------------------------------------

class Page;
Page* g_page = nullptr;  // the XAML thread's; never freed

// Runs on the XAML thread, from any thread.
CoreDispatcher g_dispatcher{nullptr};
void OnUi(std::function<void()> work) {
  try {
    g_dispatcher.RunAsync(CoreDispatcherPriority::Normal, [work = std::move(work)]() {
      try {
        work();
      } catch (hresult_error const& e) {
        LogError(L"on the window's thread", e);
      }
    });
  } catch (hresult_error const&) {
    // The window is gone.
  }
}

class Page {
 public:
  // XAML thread, once.
  void Open(std::wstring address, winrt::Windows::ApplicationModel::Activation::SplashScreen const& splash);
  void Go(const std::wstring& address);

  // The engine's, on the XAML thread.
  void FirstPage();
  void SetFullscreen(bool on);
  void SetTheme(const std::wstring& color);
  void Progress(bool loading);
  void QueueDialog(int32_t id, int32_t kind, std::wstring message, std::wstring text);
  fire_and_forget ChooseFiles(int32_t id, std::wstring accept, bool multiple, bool save);
  fire_and_forget Downloaded(std::wstring path);
  fire_and_forget SendClipboard();
  fire_and_forget Locate(int32_t realm, int64_t id, std::wstring url, bool watch, bool high, double age, double timeout);
  void StopLocating(int32_t realm, int64_t id);  // id 0: every one of the document's

 private:
  struct Question {
    ContentDialog dialog{nullptr};
    std::function<void(ContentDialogResult)> then;
  };
  void Ask(Question question);
  fire_and_forget RunQuestions();
  static void Tell(int32_t realm, int64_t id, int error, const wchar_t* message);
  static void Tell(int32_t realm, int64_t id, Geocoordinate const& at);
  void Fit();

  Grid root_;
  Grid splash_;
  ProgressBar progress_;
  WebView web_{nullptr};
  std::deque<Question> questions_;
  bool asking_ = false;
  bool full_ = false;
  bool whole_ = false;  // XAML lays out the whole window, bars and all
  std::wstring fitted_;
  struct Watch {
    Geolocator locator{nullptr};
    event_token moved{}, status{};
  };
  std::map<std::pair<int32_t, int64_t>, Watch> watches_;  // from the page's call on: the page may end one early
  std::map<std::wstring, bool> location_answers_;  // by host, for this run
  std::map<std::wstring, std::vector<std::function<void(bool)>>> location_asking_;
};

// --- the engine's events (its threads) ------------------------------------------------------

std::string g_start;                   // where the app opens
std::atomic<int32_t> g_main{0};        // its tab: the engine's first is the WebView's own blank one
std::atomic<bool> g_came_up{false};    // a page of it has completed
int g_room_width = 0, g_room_height = 0;  // px, without the phone's bars
bool g_dark = false;

using SetSitePageFn = BOOL(STDAPICALLTYPE*)(BOOL, BOOL, int, int);
SetSitePageFn g_set_site_page = nullptr;

void CameUp() {
  if (g_came_up.exchange(true)) return;
  vw_guard::Passed(g_guard_file);
}

void EvTabState(int32_t tab, const char*, const char*, float, int32_t loading, int32_t, int32_t, int32_t) {
  static std::atomic<int32_t> last{-1};
  if (tab == 1 || last.exchange(loading) == loading) return;
  OnUi([loading]() { g_page->Progress(loading != 0); });
}

// The app's page gets a tab of its own, whose history starts with it, so that
// Back leaves the app there and not on the WebView's blank page.
void EvTabOpened(int32_t tab, int32_t opener, int32_t) {
  Log(L"tab %d opened by %d", tab, opener);
  if (tab != 1 || g_main) return;
  if (!ResolveEngine()) return;
  // Pages see what they see in the browser, not a WebView's.
  if (g_set_site_page) g_set_site_page(TRUE, g_dark, g_room_width, g_room_height);
  g_main = g_engine.tab_create(g_start.c_str(), 1);
}

void EvTabClosed(int32_t tab) {
  Log(L"tab %d closed", tab);
  if (tab != g_main) return;
  // window.close() on the app's own page.
  OnUi([]() { Application::Current().Exit(); });
}

void EvTabSelected(int32_t tab) { Log(L"tab %d shown", tab); }

void EvFullscreen(int32_t on) {
  OnUi([on]() { g_page->SetFullscreen(on != 0); });
}

void LaunchOutside(const std::wstring& address) {
  OnUi([address]() {
    Log(L"opened by the phone: %ls", Shown(address).c_str());
    Launcher::LaunchUriAsync(Uri(address));
  });
}

void EvLaunchUri(const char* uri) { LaunchOutside(Wide(uri)); }

void EvDownloadDone(const char* path, const char*) {
  OnUi([file = Wide(path)]() { g_page->Downloaded(file); });
}

void EvDialog(int32_t id, int32_t kind, const char* message, const char* text) {
  OnUi([id, kind, message = Wide(message), text = Wide(text)]() { g_page->QueueDialog(id, kind, message, text); });
}

void EvFileChooser(int32_t id, const char* accept, int32_t multiple, int32_t mode) {
  if (mode == 2) {
    g_engine.file_reply(id, "");
    return;
  }
  OnUi([id, accept = Wide(accept), multiple, mode]() { g_page->ChooseFiles(id, accept, multiple != 0, mode == 1); });
}

void EvClipboardSet(const char* text) {
  OnUi([text = Wide(text)]() {
    DataPackage package;
    package.SetText(text);
    Clipboard::SetContent(package);
  });
}

int32_t AppNavigationStarting(int32_t tab, const char* raw, int32_t redirect) {
  const std::wstring url = Wide(raw);
  if (tab == 1 || !vw_webapp::IsWeb(url)) return 1;
  // A window a page opened stays with it, wherever it goes: a sign-in talks
  // to the page that opened it. Back closes it.
  const bool own = tab != g_main || g_manifest.rules.Own(url);
  Log(L"tab %d: %ls%ls%ls", tab, Shown(url).c_str(), redirect ? L" (redirected)" : L"",
      own ? L"" : L": not the app's, to the phone's browser");
  if (own) return 1;
  LaunchOutside(url);
  return 0;
}

void AppDomContentLoaded(int32_t tab, const char*) {
  if (tab == 1) return;
  OnUi([]() { g_page->FirstPage(); });
}

void AppNavigationCompleted(int32_t tab, const char* url, int32_t success, int32_t status) {
  if (tab == 1) return;
  Log(L"tab %d: completed %ls, success %d, status %d", tab, Shown(Wide(url)).c_str(), success, status);
  CameUp();
  OnUi([]() { g_page->FirstPage(); });
}

// The pages' script (page_js.cc). The renderer's thread; the answer is due
// before the return.
SRWLOCK g_realms_lock = SRWLOCK_INIT;
std::map<int32_t, std::string> g_realms;  // the documents' addresses

void AppBridgeCall(int32_t realm, const char* request, uint32_t size,
                   void (*answer)(void* context, const char* text, uint32_t size), void* context) {
  Value message;
  if (!vw_json::Parse(request, size, &message)) return;
  const std::string op = message.StringAt("op");
  if (op == "start") {
    AcquireSRWLockExclusive(&g_realms_lock);
    g_realms[realm] = message.StringAt("url");
    ReleaseSRWLockExclusive(&g_realms_lock);
    if (answer) answer(context, vw_webapp::kPageScript, static_cast<uint32_t>(strlen(vw_webapp::kPageScript)));
    return;
  }
  std::string url;
  AcquireSRWLockExclusive(&g_realms_lock);
  if (auto it = g_realms.find(realm); it != g_realms.end()) {
    url = it->second;
    if (op == "end") g_realms.erase(it);
  }
  ReleaseSRWLockExclusive(&g_realms_lock);
  if (answer) answer(context, "", 0);
  if (op == "end") {
    OnUi([realm]() { g_page->StopLocating(realm, 0); });
  } else if (op == "theme") {
    OnUi([color = Wide(message.StringAt("color").c_str())]() { g_page->SetTheme(color); });
  } else if (op == "geo-stop") {
    OnUi([realm, id = static_cast<int64_t>(message.NumberAt("id"))]() { g_page->StopLocating(realm, id); });
  } else if (op == "geo") {
    const Value* watch = message.Find("watch");
    const Value* high = message.Find("high");
    OnUi([realm, id = static_cast<int64_t>(message.NumberAt("id")), url = Wide(url.c_str()),
          watch = watch && watch->boolean(), high = high && high->boolean(), age = message.NumberAt("age"),
          timeout = message.NumberAt("timeout", -1)]() { g_page->Locate(realm, id, url, watch, high, age, timeout); });
  }
}

venetium_w10m_events MakeEvents() {
  venetium_w10m_events events = {};
  events.tab_state = &EvTabState;
  events.tab_opened = &EvTabOpened;
  events.tab_closed = &EvTabClosed;
  events.tab_selected = &EvTabSelected;
  events.fullscreen = &EvFullscreen;
  events.launch_uri = &EvLaunchUri;
  events.download_done = &EvDownloadDone;
  events.dialog = &EvDialog;
  events.file_chooser = &EvFileChooser;
  events.clipboard_set = &EvClipboardSet;
  return events;
}
const venetium_w10m_events g_events = MakeEvents();
const VwHostedApp g_hosted = {sizeof(VwHostedApp),  &g_events,
                              &AppNavigationStarting, &AppDomContentLoaded,
                              &AppNavigationCompleted, &AppBridgeCall};

// --- memory: what the engine trims itself by (venetium_w10m_memory_status) --------------------

void ReportMemory() {
  if (!g_engine.memory_status) return;
  SYSTEM_INFO system = {};
  GetSystemInfo(&system);
  const uintptr_t top = reinterpret_cast<uintptr_t>(system.lpMaximumApplicationAddress);
  uint64_t free = 0, largest = 0;
  if (sizeof(void*) == 4) {
    MEMORY_BASIC_INFORMATION region;
    for (uintptr_t at = reinterpret_cast<uintptr_t>(system.lpMinimumApplicationAddress);
         at < top && VirtualQuery(reinterpret_cast<void*>(at), &region, sizeof(region)) == sizeof(region);) {
      if (region.State == MEM_FREE) {
        free += region.RegionSize;
        if (region.RegionSize > largest) largest = region.RegionSize;
      }
      const uintptr_t next = reinterpret_cast<uintptr_t>(region.BaseAddress) + region.RegionSize;
      if (next <= at) break;
      at = next;
    }
  } else {
    free = largest = 1ull << 40;  // never short of addresses
  }
  auto mb = [](uint64_t bytes) { return static_cast<int32_t>((std::min)(bytes >> 20, uint64_t{1} << 20)); };
  try {
    g_engine.memory_status(mb(largest), mb(free), mb(MemoryManager::AppMemoryUsage()),
                           mb(MemoryManager::AppMemoryUsageLimit()));
  } catch (hresult_error const&) {
  }
}

void WatchMemory() {
  using winrt::Windows::System::AppMemoryUsageLevel;
  using winrt::Windows::System::Threading::ThreadPoolTimer;
  try {
    static ThreadPoolTimer timer =
        ThreadPoolTimer::CreatePeriodicTimer([](auto const&) { ReportMemory(); }, std::chrono::seconds(3));
    MemoryManager::AppMemoryUsageIncreased([](auto&&, auto&&) {
      if (!g_engine.memory_pressure) return;
      const auto level = MemoryManager::AppMemoryUsageLevel();
      if (level == AppMemoryUsageLevel::OverLimit) g_engine.memory_pressure(2);
      else if (level == AppMemoryUsageLevel::High) g_engine.memory_pressure(1);
    });
  } catch (hresult_error const& e) {
    LogError(L"no memory reports", e);
  }
}

// --- Page ------------------------------------------------------------------------------------------

void Page::Open(std::wstring address, winrt::Windows::ApplicationModel::Activation::SplashScreen const& splash) {
  g_dispatcher = Window::Current().Dispatcher();
  g_start = Narrow(address);

  const auto back = UISettings().GetColorValue(UIColorType::Background);
  g_dark = IsDark(back);

  Color color = back;
  ParseColor(g_manifest.background, &color);
  color.A = 255;
  root_.Background(Media::SolidColorBrush(back));
  splash_.Background(Media::SolidColorBrush(color));

  web_ = WebView();
  root_.Children().Append(web_);

  // The phone's splash screen goes with the window's first picture; this
  // one, the same, until there is a page.
  if (!g_manifest.splash.empty()) {
    std::wstring path = L"ms-appx:///" + g_manifest.splash;
    for (wchar_t& c : path) {
      if (c == L'\\') c = L'/';
    }
    Image image;
    try {
      image.Source(Media::Imaging::BitmapImage(Uri(path)));
      if (splash) {
        const Rect at = splash.ImageLocation();
        image.HorizontalAlignment(HorizontalAlignment::Left);
        image.VerticalAlignment(VerticalAlignment::Top);
        image.Margin(ThicknessHelper::FromLengths(at.X, at.Y, 0, 0));
        image.Width(at.Width);
        image.Height(at.Height);
      }
      splash_.Children().Append(image);
    } catch (hresult_error const& e) {
      LogError(L"the splash screen's image", e);
    }
  }
  root_.Children().Append(splash_);
  progress_.IsIndeterminate(true);
  progress_.VerticalAlignment(VerticalAlignment::Top);
  root_.Children().Append(progress_);

  // The bars of the phone -- the status bar, and the keys at the bottom of one
  // without real ones, which the user pulls out and puts away -- lie over the
  // window. The page gets the rest.
  auto view = ApplicationView::GetForCurrentView();
  try {
    whole_ = view.SetDesiredBoundsMode(ApplicationViewBoundsMode::UseCoreWindow);
    if (!whole_) whole_ = view.DesiredBoundsMode() == ApplicationViewBoundsMode::UseCoreWindow;
    view.VisibleBoundsChanged([this](auto&&, auto&&) { Fit(); });
  } catch (hresult_error const& e) {
    LogError(L"the window's bounds", e);
  }
  root_.SizeChanged([this](auto&&, auto&&) { Fit(); });
  Fit();
  Window::Current().Content(root_);
  Window::Current().Activate();

  SystemNavigationManager::GetForCurrentView().BackRequested([](auto const&, BackRequestedEventArgs const& e) {
    // Out of full screen, back in the pages, or a window of the page's closed;
    // on the first page the phone puts the app away.
    if (!e.Handled() && g_engine.back_button && g_engine.back_button()) e.Handled(true);
  });
  // The phone's clipboard, for a paste in a page: an app may read it only
  // while in front, so when it comes there and when it changes meanwhile.
  Clipboard::ContentChanged([this](auto&&, auto&&) { SendClipboard(); });
  Window::Current().Activated([this](auto&&, WindowActivatedEventArgs const& e) {
    if (e.WindowActivationState() != CoreWindowActivationState::Deactivated) SendClipboard();
  });

  // XAML makes the control, and the router starts the engine, for an address.
  web_.Navigate(Uri(L"about:blank"));
  WatchMemory();
}

// Keeps the page clear of the phone's bars, whenever they come, go or turn. The
// splash stays where it is: its picture's place is one in the window.
void Page::Fit() try {
  const Rect window = Window::Current().Bounds();
  const Rect clear = ApplicationView::GetForCurrentView().VisibleBounds();
  // Laid out already: seen for itself whether XAML has left the bars out.
  if (root_.ActualHeight() > 0) {
    whole_ = root_.ActualWidth() > window.Width - 1 && root_.ActualHeight() > window.Height - 1;
  }
  double left = 0, top = 0, right = 0, bottom = 0;
  if (whole_) {
    left = std::max(0.0f, clear.X - window.X);
    top = std::max(0.0f, clear.Y - window.Y);
    right = std::max(0.0f, window.X + window.Width - clear.X - clear.Width);
    bottom = std::max(0.0f, window.Y + window.Height - clear.Y - clear.Height);
    // Bounds that make no sense, as while the window turns.
    if (left + right > window.Width / 2 || top + bottom > window.Height / 2) return;
  }
  const Thickness margin = ThicknessHelper::FromLengths(left, top, right, bottom);
  web_.Margin(margin);
  progress_.Margin(margin);
  // The page's screen.availHeight and the room for its menus.
  const double scale = DisplayInformation::GetForCurrentView().RawPixelsPerViewPixel();
  const int width = static_cast<int>((window.Width - left - right) * scale + 0.5);
  const int height = static_cast<int>((window.Height - top - bottom) * scale + 0.5);
  if (width != g_room_width || height != g_room_height) {
    g_room_width = width;
    g_room_height = height;
    if (g_main && g_set_site_page) g_set_site_page(TRUE, g_dark, width, height);
  }
  wchar_t line[160];
  swprintf_s(line, L"the page's room: window %.0fx%.0f, bars %.0f,%.0f,%.0f,%.0f%ls", window.Width, window.Height, left,
             top, right, bottom, whole_ ? L"" : L" (left out by XAML)");
  if (fitted_ != line) {
    fitted_ = line;
    Log(L"%ls", line);
  }
} catch (hresult_error const& e) {
  LogError(L"the page's room", e);
}

void Page::Go(const std::wstring& address) {
  Log(L"asked to open %ls", Shown(address).c_str());
  if (g_main && g_engine.tab_navigate) g_engine.tab_navigate(g_main, Narrow(address).c_str());
}

void Page::FirstPage() {
  if (!splash_) return;
  uint32_t at = 0;
  if (root_.Children().IndexOf(splash_, at)) root_.Children().RemoveAt(at);
  splash_ = nullptr;
  web_.Focus(FocusState::Programmatic);
}

void Page::Progress(bool loading) {
  progress_.Visibility(loading && !full_ ? Visibility::Visible : Visibility::Collapsed);
  progress_.IsIndeterminate(loading);
}

void Page::SetFullscreen(bool on) {
  full_ = on;
  Log(L"full screen %ls", on ? L"on" : L"off");
  if (on) progress_.Visibility(Visibility::Collapsed);
  auto view = ApplicationView::GetForCurrentView();
  try {
    if (on) view.TryEnterFullScreenMode();
    else view.ExitFullScreenMode();
  } catch (hresult_error const&) {
  }
  try {
    auto bar = StatusBar::GetForCurrentView();
    if (on) bar.HideAsync();
    else bar.ShowAsync();
  } catch (hresult_error const&) {
  }
}

void Page::SetTheme(const std::wstring& text) {
  try {
    auto bar = StatusBar::GetForCurrentView();
    Color color{};
    if (ParseColor(text, &color)) {
      bar.BackgroundColor(color);
      bar.BackgroundOpacity(1);
      bar.ForegroundColor(IsDark(color) ? winrt::Windows::UI::Colors::White() : winrt::Windows::UI::Colors::Black());
    } else {
      bar.BackgroundOpacity(0);
      bar.ForegroundColor(nullptr);
    }
  } catch (hresult_error const&) {
  }
}

// --- questions: one at a time, as XAML has it ---

void Page::Ask(Question question) {
  questions_.push_back(std::move(question));
  if (!asking_) RunQuestions();
}

fire_and_forget Page::RunQuestions() {
  asking_ = true;
  while (!questions_.empty()) {
    Question question = std::move(questions_.front());
    questions_.pop_front();
    ContentDialogResult result = ContentDialogResult::None;
    try {
      result = co_await question.dialog.ShowAsync();
    } catch (hresult_error const& e) {
      LogError(L"a dialog", e);
    }
    Log(L"a dialog is answered: %d", static_cast<int>(result));
    question.then(result);
  }
  asking_ = false;
}

ContentDialog MakeDialog(const std::wstring& title, const std::wstring& text, const wchar_t* yes, const wchar_t* no) {
  ContentDialog dialog;
  dialog.Title(box_value(hstring(title)));
  TextBlock block;
  block.Text(text);
  block.TextWrapping(TextWrapping::Wrap);
  ScrollViewer scroll;
  scroll.Content(block);
  dialog.Content(scroll);
  dialog.PrimaryButtonText(yes);
  if (no) dialog.SecondaryButtonText(no);
  return dialog;
}

void Page::QueueDialog(int32_t id, int32_t kind, std::wstring message, std::wstring text) {
  ContentDialog dialog{nullptr};
  TextBox input{nullptr};
  const wchar_t* cancel = Say(L"Отмена", L"Cancel");
  if (kind == 3) {
    dialog = MakeDialog(Say(L"Уйти со страницы?", L"Leave this page?"),
                        Say(L"Внесённые изменения могут не сохраниться.", L"Changes you made may not be saved."),
                        Say(L"Уйти", L"Leave"), Say(L"Остаться", L"Stay"));
  } else {
    dialog = MakeDialog(g_manifest.name, message, L"OK", kind == 0 ? nullptr : cancel);
    if (kind == 2) {
      StackPanel stack;
      TextBlock block;
      block.Text(message);
      block.TextWrapping(TextWrapping::Wrap);
      input = TextBox();
      input.Text(text);
      input.Margin(ThicknessHelper::FromLengths(0, 12, 0, 0));
      stack.Children().Append(block);
      stack.Children().Append(input);
      dialog.Content(stack);
    }
  }
  Ask({dialog, [id, kind, input](ContentDialogResult result) {
         const bool yes = kind == 0 || result == ContentDialogResult::Primary;
         g_engine.dialog_reply(id, yes ? 1 : 0, input ? Narrow(input.Text()).c_str() : "");
       }});
}

// --- files ---

// The types an <input accept> names as extensions, for the picker; the MIME
// types it may have instead become the commonest of their extensions.
std::vector<hstring> PickerTypes(const std::wstring& accept) {
  std::vector<hstring> out;
  auto add = [&out](std::initializer_list<const wchar_t*> types) {
    for (const wchar_t* type : types) out.push_back(type);
  };
  size_t at = 0;
  while (at <= accept.size() && !accept.empty()) {
    size_t end = accept.find(L',', at);
    if (end == std::wstring::npos) end = accept.size();
    std::wstring one = vw_webapp::Lower(std::wstring_view(accept).substr(at, end - at));
    one.erase(0, one.find_first_not_of(L' '));
    while (!one.empty() && one.back() == L' ') one.pop_back();
    at = end + 1;
    if (one.empty()) continue;
    if (one[0] == L'.') out.push_back(hstring(one));
    else if (one.rfind(L"image/", 0) == 0) add({L".jpg", L".jpeg", L".png", L".gif", L".bmp", L".webp"});
    else if (one.rfind(L"video/", 0) == 0) add({L".mp4", L".mov", L".3gp", L".mkv", L".avi", L".wmv"});
    else if (one.rfind(L"audio/", 0) == 0) add({L".mp3", L".m4a", L".wav", L".aac", L".flac", L".wma", L".ogg"});
    else return {hstring(L"*")};
  }
  if (out.empty()) out.push_back(L"*");
  return out;
}

fire_and_forget Page::ChooseFiles(int32_t id, std::wstring accept, bool multiple, bool save) {
  using namespace winrt::Windows::Storage::Pickers;
  std::string paths;
  try {
    // A page that saves through the File System Access API: not here.
    if (!save) {
      FileOpenPicker picker;
      picker.ViewMode(accept.find(L"image/") == std::wstring::npos ? PickerViewMode::List : PickerViewMode::Thumbnail);
      for (auto const& type : PickerTypes(accept)) picker.FileTypeFilter().Append(type);
      std::vector<StorageFile> files;
      if (multiple) {
        for (auto const& file : co_await picker.PickMultipleFilesAsync()) files.push_back(file);
      } else if (StorageFile file = co_await picker.PickSingleFileAsync()) {
        files.push_back(file);
      }
      // The engine opens files with Win32 calls, which an app reaches only in
      // its own folders: each pick is copied to TempState first.
      auto temp = ApplicationData::Current().TemporaryFolder();
      for (auto const& file : files) {
        auto copy = co_await file.CopyAsync(temp, file.Name(), NameCollisionOption::GenerateUniqueName);
        if (!paths.empty()) paths += "\n";
        paths += Narrow(copy.Path());
      }
    }
  } catch (hresult_error const& e) {
    LogError(L"choosing files", e);
  }
  g_engine.file_reply(id, paths.c_str());
}

fire_and_forget Page::Downloaded(std::wstring path) {
  using namespace winrt::Windows::Storage::Pickers;
  StorageFile file{nullptr};
  try {
    file = co_await StorageFile::GetFileFromPathAsync(path);
  } catch (hresult_error const& e) {
    LogError(L"a download", e);
    co_return;
  }
  ContentDialog dialog = MakeDialog(Say(L"Файл скачан", L"Downloaded"), std::wstring(file.Name()),
                                    Say(L"Открыть", L"Open"), Say(L"Сохранить как", L"Save as"));
  Ask({dialog, [file](ContentDialogResult result) {
         if (result == ContentDialogResult::Primary) {
           Launcher::LaunchFileAsync(file);
         } else if (result == ContentDialogResult::Secondary) {
           [](StorageFile file) -> fire_and_forget {
             try {
               FileSavePicker picker;
               picker.SuggestedStartLocation(PickerLocationId::Downloads);
               const hstring type = file.FileType().empty() ? hstring(L".bin") : file.FileType();
               picker.FileTypeChoices().Insert(type, single_threaded_vector<hstring>({type}));
               picker.SuggestedFileName(file.DisplayName());
               if (StorageFile to = co_await picker.PickSaveFileAsync()) co_await file.CopyAndReplaceAsync(to);
             } catch (hresult_error const& e) {
               LogError(L"saving a download", e);
             }
           }(file);
         }
       }});
}

fire_and_forget Page::SendClipboard() {
  if (!g_engine.clipboard_phone_text) co_return;
  try {
    DataPackageView content = Clipboard::GetContent();
    if (!content.Contains(StandardDataFormats::Text())) co_return;
    const hstring text = co_await content.GetTextAsync();
    g_engine.clipboard_phone_text(Narrow(text).c_str());
  } catch (hresult_error const&) {
    // Not in front after all, or the clipboard is busy: next time.
  }
}

// --- the location (navigator.geolocation) ---

void Page::Tell(int32_t realm, int64_t id, int error, const wchar_t* message) {
  Value reply = Value::Object();
  reply.Set("geo", Value::Number(static_cast<double>(id)));
  reply.Set("error", Value::Number(error));
  reply.Set("message", Value::String(Narrow(message)));
  const std::string text = vw_json::Write(reply);
  g_engine.bridge_post(realm, text.data(), static_cast<uint32_t>(text.size()));
}

void Page::Tell(int32_t realm, int64_t id, Geocoordinate const& at) {
  Value reply = Value::Object();
  const auto point = at.Point().Position();
  reply.Set("geo", Value::Number(static_cast<double>(id)));
  reply.Set("lat", Value::Number(point.Latitude));
  reply.Set("lon", Value::Number(point.Longitude));
  reply.Set("accuracy", Value::Number(at.Accuracy()));
  if (at.AltitudeAccuracy()) {
    reply.Set("altitude", Value::Number(point.Altitude));
    reply.Set("altitudeAccuracy", Value::Number(at.AltitudeAccuracy().Value()));
  }
  // Not a number while the phone does not move.
  if (at.Heading() && at.Heading().Value() >= 0) reply.Set("heading", Value::Number(at.Heading().Value()));
  if (at.Speed() && at.Speed().Value() >= 0) reply.Set("speed", Value::Number(at.Speed().Value()));
  // Since 1601, in 100 ns; a page counts milliseconds since 1970.
  reply.Set("time", Value::Number(static_cast<double>(at.Timestamp().time_since_epoch().count() / 10000 - 11644473600000)));
  const std::string text = vw_json::Write(reply);
  g_engine.bridge_post(realm, text.data(), static_cast<uint32_t>(text.size()));
}

fire_and_forget Page::Locate(int32_t realm, int64_t id, std::wstring url, bool watch, bool high, double age,
                             double timeout) {
  const std::wstring host = vw_webapp::Split(url).host;
  if (watch) watches_[{realm, id}];
  try {
    // The phone's own question, once for the app ("... needs your permission").
    const auto access = co_await Geolocator::RequestAccessAsync();
    if (access != GeolocationAccessStatus::Allowed) {
      Log(L"location: the phone says %d", static_cast<int>(access));
      Tell(realm, id, 1, L"User denied Geolocation");
      co_return;
    }
    // Another site shown by the app is asked for by name, once a run.
    if (host != vw_webapp::Split(g_manifest.start_page).host) {
      auto known = location_answers_.find(host);
      if (known == location_answers_.end()) {
        auto& waiting = location_asking_[host];
        waiting.push_back([this, realm, id, url, watch, high, age, timeout](bool yes) {
          if (yes && watch && !watches_.count({realm, id})) return;
          if (yes) Locate(realm, id, url, watch, high, age, timeout);
          else Tell(realm, id, 1, L"User denied Geolocation");
        });
        if (waiting.size() > 1) co_return;
        const std::wstring text =
            host + Say(L" хочет узнать, где вы находитесь.", L" wants to know where you are.");
        Ask({MakeDialog(g_manifest.name, text, Say(L"Разрешить", L"Allow"), Say(L"Запретить", L"Block")),
             [this, host](ContentDialogResult result) {
               const bool yes = result == ContentDialogResult::Primary;
               location_answers_[host] = yes;
               auto all = std::move(location_asking_[host]);
               location_asking_.erase(host);
               for (auto const& one : all) one(yes);
             }});
        co_return;
      }
      if (!known->second) {
        Tell(realm, id, 1, L"User denied Geolocation");
        co_return;
      }
    }
    Geolocator locator;
    locator.DesiredAccuracy(high ? PositionAccuracy::High : PositionAccuracy::Default);
    if (watch) {
      auto found = watches_.find({realm, id});
      if (found == watches_.end()) co_return;  // stopped while the user was asked
      Watch& mine = found->second;
      mine.locator = locator;
      locator.ReportInterval(1000);
      mine.moved = locator.PositionChanged([realm, id](auto&&, PositionChangedEventArgs const& e) {
        Tell(realm, id, e.Position().Coordinate());
      });
      mine.status = locator.StatusChanged([realm, id](auto&&, StatusChangedEventArgs const& e) {
        if (e.Status() == PositionStatus::Disabled) Tell(realm, id, 1, L"User denied Geolocation");
        else if (e.Status() == PositionStatus::NotAvailable) Tell(realm, id, 2, L"Position unavailable");
      });
      co_return;
    }
    using std::chrono::milliseconds;
    // Without a limit of the page's, a minute: a page waiting for ever tells
    // the user nothing.
    const auto wait = milliseconds(static_cast<int64_t>(timeout < 0 ? 60000 : (std::max)(timeout, 1.0)));
    const auto found = co_await locator.GetGeopositionAsync(milliseconds(static_cast<int64_t>(age)), wait);
    Tell(realm, id, found.Coordinate());
  } catch (hresult_error const& e) {
    LogError(L"location", e);
    const HRESULT code = e.code();
    if (code == E_ACCESSDENIED) Tell(realm, id, 1, L"User denied Geolocation");
    else if (code == HRESULT_FROM_WIN32(WAIT_TIMEOUT) || code == HRESULT_FROM_WIN32(ERROR_TIMEOUT)) {
      Tell(realm, id, 3, L"Timeout expired");
    } else {
      Tell(realm, id, 2, L"Position unavailable");
    }
  }
}

void Page::StopLocating(int32_t realm, int64_t id) {
  for (auto it = watches_.begin(); it != watches_.end();) {
    if (it->first.first != realm || (id && it->first.second != id)) {
      ++it;
      continue;
    }
    if (it->second.locator) {
      it->second.locator.PositionChanged(it->second.moved);
      it->second.locator.StatusChanged(it->second.status);
    }
    it = watches_.erase(it);
  }
}

// --- the XAML application --------------------------------------------------------------------------------

struct App : ApplicationT<App, Markup::IXamlMetadataProvider> {
  App() {
    UnhandledException([](auto&&, UnhandledExceptionEventArgs const& e) {
      Log(L"unhandled: 0x%08x %ls", static_cast<unsigned>(e.Exception()), e.Message().c_str());
    });
    Suspending([](auto&&, SuspendingEventArgs const& e) {
      // Put away by the user: whatever comes of it is not a crash at the start.
      Log(L"put away");
      CameUp();
      if (!g_engine.app_state) return;
      // The engine writes the cookies and the cache's index: the phone usually
      // ends a suspended app without a word.
      g_engine.app_state(1);
      [](SuspendingDeferral deferral) -> fire_and_forget {
        co_await resume_after(std::chrono::milliseconds(1500));
        deferral.Complete();
      }(e.SuspendingOperation().GetDeferral());
    });
    Resuming([](auto&&, auto&&) {
      Log(L"back");
      if (g_engine.app_state) g_engine.app_state(0);
    });
  }

  void OnLaunched(LaunchActivatedEventArgs const& e) { Show(g_manifest.start_page, e.SplashScreen(), false); }
  void OnActivated(IActivatedEventArgs const& e) {
    // A link of the app's own site opened elsewhere (windows.appUriHandler).
    if (auto protocol = e.try_as<IProtocolActivatedEventArgs>()) {
      const std::wstring address(protocol.Uri().AbsoluteUri());
      if (vw_webapp::IsWeb(address) && g_manifest.rules.Own(address)) return Show(address, e.SplashScreen(), true);
    }
    Show(g_manifest.start_page, e.SplashScreen(), false);
  }

  void Show(const std::wstring& address, winrt::Windows::ApplicationModel::Activation::SplashScreen const& splash,
            bool go) {
    if (g_page) {
      if (go) g_page->Go(address);
      Window::Current().Activate();
      return;
    }
    Log(L"the window opens %ls", Shown(address).c_str());
    g_page = new Page();
    g_page->Open(address, splash);
  }

  Markup::IXamlType GetXamlType(winrt::Windows::UI::Xaml::Interop::TypeName const&) { return nullptr; }
  Markup::IXamlType GetXamlType(hstring const&) { return nullptr; }
  com_array<Markup::XmlnsDefinition> GetXmlnsDefinitions() { return {}; }
};

// Whether the process is a hosted web app's, and Venetium can have it.
bool Take() {
  if (!vw_webapp::StartsApp(GetCommandLineW()) || !ReadManifest(&g_manifest)) return false;
  Log(L"==== %ls (pid %lu)", Shown(g_manifest.start_page).c_str(), GetCurrentProcessId());
  wchar_t engine[16] = {};
  GetEnvironmentVariableW(L"VW_WEBVIEW_ENGINE", engine, 16);
  if (_wcsicmp(engine, L"edge") == 0 || KeptOnEdge()) {
    Log(L"stays on EdgeHTML: asked to");
    return false;
  }
  const std::wstring folder = std::wstring(ApplicationData::Current().LocalCacheFolder().Path()) + L"\\Venetium";
  CreateDirectoryW(folder.c_str(), nullptr);
  g_guard_file = folder + L"\\webapp.txt";
  if (!vw_guard::Enter(g_guard_file)) {
    Log(L"stays on EdgeHTML for now: it ended twice before a page came up on Venetium");
    return false;
  }
  // By the name XAML looks for it by; Microsoft's has no such function.
  HMODULE router = LoadLibraryExW(L"EdgeManager.dll", nullptr, 0);
  auto set = router ? reinterpret_cast<VwSetHostedAppFn>(GetProcAddress(router, "VwSetHostedApp")) : nullptr;
  g_set_site_page = router ? reinterpret_cast<SetSitePageFn>(GetProcAddress(router, "VwSetSitePage")) : nullptr;
  if (!set || !set(&g_hosted)) {
    Log(L"stays on EdgeHTML: %ls (error %lu)", !router ? L"no EdgeManager.dll" : !set ? L"it is not ours" : L"no engine",
        GetLastError());
    vw_guard::Passed(g_guard_file);
    return false;
  }
  // There are no notifications here, and a page does better to know it.
  wchar_t switches[400] = {};
  if (GetEnvironmentVariableW(L"VW_WEBVIEW_SWITCHES", switches, 400) < 350) {
    SetEnvironmentVariableW(L"VW_WEBVIEW_SWITCHES",
                            (std::wstring(switches) + (*switches ? L" " : L"") + L"--disable-notifications").c_str());
  }
  return true;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    g_self = instance;
    DisableThreadLibraryCalls(instance);
  }
  return TRUE;
}

// WWAHost.exe's: it wants a module of ours for its own app. It never gets one.
extern "C" void __stdcall CreateHostModule(void** module) {
  if (module) *module = nullptr;
  static bool asked = false;
  if (asked) return;
  asked = true;
  try {
    if (!Take()) return;
  } catch (...) {
    Log(L"stays on EdgeHTML: 0x%08x", static_cast<unsigned>(to_hresult()));
    return;
  }
  try {
    Application::Start([](auto&&) { make<App>(); });
    Log(L"the app has ended");
  } catch (...) {
    Log(L"the app could not run: 0x%08x", static_cast<unsigned>(to_hresult()));
    ExitProcess(1);
  }
  ExitProcess(0);
}
