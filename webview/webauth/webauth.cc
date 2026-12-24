// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// webauth.cc -- our Wabapis.dll: Windows.Security.Authentication.Web.
// WebAuthenticationBroker on the XAML WebView.
//
// Microsoft's Wabapis.dll hands a sign-in to AuthHost.exe, whose page is drawn
// by the phone's old browser control on mshtml.dll. The class is registered
// with "Wabapis.dll" as its DLL, so this one takes its place in SysArm32 with
// Microsoft's beside it as WabapisMs.dll, as our EdgeManager.dll does.
//
// Ours: AuthenticateAsync(options, start, callback) with options None or
// UseTitle, from a thread that has a XAML window. The page is a WebView in a
// popup over the app's window -- Venetium through our EdgeManager.dll, or
// whatever engine the system's gives -- and the sign-in ends at the first
// navigation or redirect to the callback address, which is stopped before
// anything is requested from it. Everything else goes to Microsoft's: silent
// and single sign-on, posts, the corporate network, AuthenticateAndContinue,
// a caller without XAML, a second sign-in while one is open.
//
// Unlike AuthHost, the page runs in the caller's process and keeps its cookies
// in the caller's own data.
//
// The log (webauth-trace.log in the app's LocalFolder) has no queries or
// fragments: they carry the codes and tokens of the sign-in.

#include <windows.h>
#include <activation.h>
#include <unknwn.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.Display.h>
#include <winrt/Windows.Security.Authentication.Web.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.Web.h>

#include <memory>
#include <string>

#include "accounts.h"

namespace {

using namespace winrt;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Security::Authentication::Web;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Controls;
using winrt::Windows::Graphics::Display::DisplayInformation;
using winrt::Windows::UI::Core::BackRequestedEventArgs;
using winrt::Windows::UI::Core::CoreDispatcher;
using winrt::Windows::UI::Core::CoreDispatcherPriority;
using winrt::Windows::UI::Core::SystemNavigationManager;
using winrt::Windows::UI::ViewManagement::ApplicationView;
using winrt::Windows::UI::ViewManagement::StatusBar;
using winrt::Windows::UI::ViewManagement::UIColorType;
using winrt::Windows::UI::ViewManagement::UISettings;

constexpr wchar_t kBroker[] = L"Windows.Security.Authentication.Web.WebAuthenticationBroker";

HMODULE g_self = nullptr;

// --- the log -------------------------------------------------------------------

void Log(const wchar_t* format, ...) {
  static const HANDLE file = []() -> HANDLE {
    wchar_t dir[MAX_PATH] = {};
    std::wstring path;
    if (GetEnvironmentVariableW(L"VW_WEBVIEW_TRACE_DIR", dir, MAX_PATH)) {
      path = dir;
    } else {
      try {
        path = winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path();
      } catch (...) {
        return INVALID_HANDLE_VALUE;
      }
    }
    path += L"\\webauth-trace.log";
    return CreateFile2(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_ALWAYS, nullptr);
  }();
  if (file == INVALID_HANDLE_VALUE) return;
  wchar_t text[1024];
  SYSTEMTIME t;
  GetLocalTime(&t);
  int n = swprintf_s(text, L"%04d-%02d-%02d %02d:%02d:%02d.%03d  ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
                     t.wSecond, t.wMilliseconds);
  va_list args;
  va_start(args, format);
  _vsnwprintf_s(text + n, _countof(text) - n, _TRUNCATE, format, args);
  va_end(args);
  char utf8[4096];
  int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, sizeof(utf8) - 2, nullptr, nullptr);
  if (size <= 0) return;
  utf8[size - 1] = '\r';
  utf8[size] = '\n';
  DWORD written = 0;
  WriteFile(file, utf8, static_cast<DWORD>(size + 1), &written, nullptr);
}

std::wstring Shown(std::wstring url) {
  size_t end = url.find_first_of(L"?#");
  if (end != std::wstring::npos) url.replace(end + 1, std::wstring::npos, L"...");
  return url;
}

// --- Microsoft's broker ----------------------------------------------------------

// WabapisMs.dll beside this DLL (the system's copy is ours), else the system's
// Wabapis.dll (ours is in an app's package).
HMODULE Microsoft() {
  static const HMODULE module = []() -> HMODULE {
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(g_self, self, MAX_PATH);
    std::wstring path(self);
    path.resize(path.find_last_of(L'\\') + 1);
    path += L"WabapisMs.dll";
    HMODULE m = nullptr;
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) m = LoadLibraryExW(path.c_str(), nullptr, 0);
    if (!m) {
      wchar_t root[MAX_PATH] = L"C:\\Windows";
      GetEnvironmentVariableW(L"SystemRoot", root, MAX_PATH);
      m = LoadLibraryExW((std::wstring(root) + L"\\System32\\Wabapis.dll").c_str(), nullptr, 0);
      if (m == g_self) m = nullptr;
    }
    Log(L"Microsoft's Wabapis %ls (error %lu)", m ? L"loaded" : L"NOT loaded", m ? 0 : GetLastError());
    return m;
  }();
  return module;
}

template <typename T>
T MicrosoftStatics() {
  using GetFactory = HRESULT(__stdcall*)(void*, void**);
  auto get = Microsoft() ? reinterpret_cast<GetFactory>(GetProcAddress(Microsoft(), "DllGetActivationFactory")) : nullptr;
  if (!get) throw hresult_class_not_available();
  winrt::Windows::Foundation::IActivationFactory factory{nullptr};
  check_hresult(get(get_abi(hstring(kBroker)), put_abi(factory)));
  return factory.as<T>();
}

// Tells the router (webview/edgemanager) that the pages of the process's
// Venetium WebView are a site's own, which see what they see in the browser,
// or no longer. Not there in an older router or Microsoft's.
void SitePage(bool on, bool dark, int room_width, int room_height) {
  using Set = BOOL(__stdcall*)(BOOL, BOOL, int, int);
  HMODULE router = GetModuleHandleW(L"EdgeManager.dll");
  auto set = router ? reinterpret_cast<Set>(GetProcAddress(router, "VwSetSitePage")) : nullptr;
  if (!set || !set(on, dark, room_width, room_height)) Log(L"the engine cannot be told of the sign-in");
}

// What a page finds in the browser for a whole run of the engine: it has
// navigator.share and no notifications, neither Notification nor PushManager.
// Asked for before the process's first WebView is made; one that has run
// already stays as it is.
void AskForBrowserFeatures() {
  const wchar_t kName[] = L"VW_WEBVIEW_SWITCHES";
  const wchar_t kFeatures[] = L"--vw-webview-share --disable-notifications";
  wchar_t now[400] = {};
  const DWORD length = GetEnvironmentVariableW(kName, now, 400);
  if (length >= 400 || wcsstr(now, kFeatures)) return;
  std::wstring all(now);
  if (!all.empty()) all += L" ";
  SetEnvironmentVariableW(kName, (all + kFeatures).c_str());
}

// The phone's theme, whatever the app has chosen for itself.
bool PhoneIsDark() {
  try {
    const auto back = UISettings().GetColorValue(UIColorType::Background);
    return back.R + back.G + back.B < 3 * 128;
  } catch (hresult_error const& e) {
    Log(L"no theme: 0x%08x", static_cast<unsigned>(e.code()));
    return false;
  }
}

// --- one sign-in -------------------------------------------------------------------

struct Result : implements<Result, IWebAuthenticationResult> {
  Result(WebAuthenticationStatus status, hstring data, uint32_t detail)
      : status_(status), data_(std::move(data)), detail_(detail) {}
  hstring GetRuntimeClassName() const override {
    return L"Windows.Security.Authentication.Web.WebAuthenticationResult";
  }
  hstring ResponseData() const { return data_; }
  WebAuthenticationStatus ResponseStatus() const { return status_; }
  uint32_t ResponseErrorDetail() const { return detail_; }

 private:
  const WebAuthenticationStatus status_;
  const hstring data_;
  const uint32_t detail_;
};

// The callback is an address prefix, compared without case: what follows it
// ("?code=...", "#access_token=...") is the answer. Both have been through
// Uri, which gives "https://localhost" its slash.
bool Reaches(std::wstring_view url, std::wstring_view callback) {
  return url.size() >= callback.size() &&
         CompareStringOrdinal(url.data(), static_cast<int>(callback.size()), callback.data(),
                              static_cast<int>(callback.size()), TRUE) == CSTR_EQUAL;
}

// The popup and its WebView, made at the first sign-in and kept, out of
// sight, for the next: the engine draws into one target for as long as the
// process lives, so a second WebView would not get it. XAML thread.
struct Page {
  Primitives::Popup popup;
  Grid root;
  TextBlock host;
  ProgressBar progress;
  WebView web{nullptr};
  DWORD thread = 0;
  bool dark = false;
};
Page* g_page = nullptr;

class SignIn : public std::enable_shared_from_this<SignIn> {
 public:
  SignIn(Uri const& start, Uri const& callback) : start_(start), callback_(callback.AbsoluteUri()) {}

  // XAML thread. Throws when there is no window to show the page in.
  void Open() {
    Window window = Window::Current();
    if (!window) throw hresult_wrong_thread();
    dispatcher_ = window.Dispatcher();
    if (!g_page) g_page = MakePage();
    if (g_page->thread != GetCurrentThreadId()) throw hresult_wrong_thread();
    window_ = window;
    Page& p = *g_page;
    auto self = shared_from_this();

    starting_ = p.web.NavigationStarting([self](auto const&, WebViewNavigationStartingEventArgs const& e) {
      if (e.Uri() && !self->started_) {
        self->started_ = true;
        // The router is loaded by now, and the first page's document not made.
        const Rect visible = ApplicationView::GetForCurrentView().VisibleBounds();
        const double scale = DisplayInformation::GetForCurrentView().RawPixelsPerViewPixel();
        SitePage(true, g_page->dark, static_cast<int>(visible.Width * scale + 0.5),
                 static_cast<int>(visible.Height * scale + 0.5));
      }
      if (self->Arrived(e.Uri(), L"navigation")) e.Cancel(true);
      else if (e.Uri()) {
        g_page->progress.Visibility(Visibility::Visible);
        // Where the user is about to type a password.
        g_page->host.Text(e.Uri().Host());
      }
    });
    completed_ = p.web.NavigationCompleted([self](auto const&, WebViewNavigationCompletedEventArgs const& e) {
      // The end of what the last sign-in left behind -- its stopped redirect,
      // the blank page -- may arrive after this one has begun. Taken for ours,
      // it would answer with the last one's code when both wait for the same
      // address. The events come in order, so ours follow our first start.
      if (!self->started_ || !e.Uri()) return;
      g_page->progress.Visibility(Visibility::Collapsed);
      const std::wstring url(e.Uri().AbsoluteUri());
      const uint32_t status = static_cast<uint32_t>(e.WebErrorStatus());
      Log(L"completed %ls: success %d, status %u", Shown(url).c_str(), e.IsSuccess(), status);
      // An engine that does not ask about redirects gets here instead.
      if (!e.IsSuccess() && self->Arrived(e.Uri(), L"failed load")) return;
      self->failed_ = !e.IsSuccess();
      self->error_ = self->failed_ ? status : 0;
      if (e.IsSuccess() && self->first_.empty()) self->first_ = url;
    });
    unsupported_ = p.web.UnsupportedUriSchemeIdentified(
        [self](auto const&, WebViewUnsupportedUriSchemeIdentifiedEventArgs const& e) {
          if (self->Arrived(e.Uri(), L"scheme")) e.Handled(true);
        });
    // A page's own window would leave the sign-in.
    new_window_ = p.web.NewWindowRequested([](WebView const& web, WebViewNewWindowRequestedEventArgs const& e) {
      e.Handled(true);
      if (e.Uri()) web.Navigate(e.Uri());
    });
    close_ = p.root.Children().GetAt(0).as<Grid>().Children().GetAt(1).as<Button>().Click(
        [self](auto const&, auto const&) { self->Dismissed(L"close button"); });
    back_ = SystemNavigationManager::GetForCurrentView().BackRequested(
        [self](auto const&, BackRequestedEventArgs const& e) {
          const bool handled = e.Handled();
          e.Handled(true);
          self->Back(handled);
        });
    size_ = window.SizeChanged([](auto const&, auto const&) { Layout(); });
    bounds_ = ApplicationView::GetForCurrentView().VisibleBoundsChanged([](auto const&, auto const&) { Layout(); });

    Dress();
    ColorStatusBar();
    p.host.Text(start_.Host());
    p.progress.Visibility(Visibility::Visible);
    p.root.IsHitTestVisible(true);
    p.popup.HorizontalOffset(0);
    Layout();
    p.popup.IsOpen(true);
    p.web.Navigate(start_);
  }

  // Any thread: the caller cancelled the operation.
  void Cancel() {
    auto self = shared_from_this();
    dispatcher_.RunAsync(CoreDispatcherPriority::Normal, [self]() { self->Dismissed(L"the caller"); });
  }

  HANDLE done() const { return done_.get(); }
  WebAuthenticationResult result() const {
    return make<Result>(status_, data_, detail_).as<WebAuthenticationResult>();
  }

 private:
  static constexpr double kAway = -20000;

  static Page* MakePage() {
    auto page = std::make_unique<Page>();
    Page& p = *page;
    p.thread = GetCurrentThreadId();
    RowDefinition head, body;
    head.Height(GridLengthHelper::FromPixels(48));
    body.Height(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
    p.root.RowDefinitions().Append(head);
    p.root.RowDefinitions().Append(body);

    Grid bar;
    ColumnDefinition text, button;
    text.Width(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
    button.Width(GridLengthHelper::Auto());
    bar.ColumnDefinitions().Append(text);
    bar.ColumnDefinitions().Append(button);
    p.host.VerticalAlignment(VerticalAlignment::Center);
    p.host.Margin(ThicknessHelper::FromLengths(16, 0, 8, 0));
    p.host.TextTrimming(TextTrimming::CharacterEllipsis);
    bar.Children().Append(p.host);
    Button close;
    close.Content(box_value(L"\xE711"));
    close.FontFamily(Media::FontFamily(L"Segoe MDL2 Assets"));
    close.Background(Media::SolidColorBrush(winrt::Windows::UI::Colors::Transparent()));
    close.Width(56);
    close.VerticalAlignment(VerticalAlignment::Stretch);
    Automation::AutomationProperties::SetName(close, L"Close");
    Grid::SetColumn(close, 1);
    bar.Children().Append(close);
    p.root.Children().Append(bar);

    AskForBrowserFeatures();
    p.web = WebView();
    Grid::SetRow(p.web, 1);
    p.root.Children().Append(p.web);

    p.progress.IsIndeterminate(true);
    p.progress.VerticalAlignment(VerticalAlignment::Top);
    Grid::SetRow(p.progress, 1);
    p.root.Children().Append(p.progress);
    p.popup.Child(p.root);
    return page.release();
  }

  // The phone's theme, as the page is told of it.
  static void Dress() {
    Page& p = *g_page;
    p.dark = PhoneIsDark();
    Log(L"the phone's theme is %ls", p.dark ? L"dark" : L"light");
    p.root.RequestedTheme(p.dark ? ElementTheme::Dark : ElementTheme::Light);
    p.root.Background(Media::SolidColorBrush(p.dark ? winrt::Windows::UI::Colors::Black()
                                                    : winrt::Windows::UI::Colors::White()));
  }

  // Over the whole window, the page itself inside what the phone's bars leave.
  static void Layout() {
    const Rect window = Window::Current().Bounds();
    const Rect visible = ApplicationView::GetForCurrentView().VisibleBounds();
    g_page->root.Width(window.Width);
    g_page->root.Height(window.Height);
    auto gap = [](float v) { return v > 0 ? static_cast<double>(v) : 0.0; };
    g_page->root.Padding(ThicknessHelper::FromLengths(
        gap(visible.X - window.X), gap(visible.Y - window.Y),
        gap(window.X + window.Width - visible.X - visible.Width),
        gap(window.Y + window.Height - visible.Y - visible.Height)));
  }

  // The phone's status bar has no background of its own over a full-window
  // popup, and its icons keep the app's colour, which may be lost on this one's
  // background. The theme's while it is open, then the app's again.
  void ColorStatusBar() {
    try {
      StatusBar bar = StatusBar::GetForCurrentView();
      bar_foreground_ = bar.ForegroundColor();
      bar.ForegroundColor(g_page->dark ? winrt::Windows::UI::Colors::White()
                                       : winrt::Windows::UI::Colors::Black());
      bar_ = bar;
    } catch (hresult_error const& e) {
      Log(L"no status bar: 0x%08x", static_cast<unsigned>(e.code()));
    }
  }
  void RestoreStatusBar() {
    try {
      if (bar_) bar_.ForegroundColor(bar_foreground_);
    } catch (hresult_error const&) {
    }
  }

  // Whether |uri| is the callback: then the sign-in is done.
  bool Arrived(Uri const& uri, const wchar_t* how) {
    if (finished_ || !uri) return false;
    const std::wstring raw(uri.RawUri());
    const std::wstring absolute(uri.AbsoluteUri());
    const bool there = Reaches(raw, callback_) || Reaches(absolute, callback_);
    Log(L"%ls %ls%ls", how, Shown(raw).c_str(), there ? L": the callback" : L"");
    if (there) Finish(WebAuthenticationStatus::Success, hstring(raw), 0);
    return there;
  }

  // Back goes back in the pages, and out of the sign-in at the first one (what
  // is before it is the engine's own blank page).
  void Back(bool handled) {
    if (finished_) return;
    WebView web = g_page->web;
    const std::wstring at(web.Source() ? web.Source().AbsoluteUri() : L"");
    Log(L"back (already handled %d) at %ls", handled, Shown(at).c_str());
    if (web.CanGoBack() && !first_.empty() && at != first_) web.GoBack();
    else Dismissed(L"back");
  }

  // As AuthHost: a page that did not load is an HTTP error, not the user's no.
  void Dismissed(const wchar_t* by) {
    if (finished_) return;
    Log(L"dismissed by %ls, last page %ls (%u)", by, failed_ ? L"failed" : L"loaded", error_);
    if (failed_) Finish(WebAuthenticationStatus::ErrorHttp, {}, error_);
    else Finish(WebAuthenticationStatus::UserCancel, {}, 0);
  }

  void Finish(WebAuthenticationStatus status, hstring data, uint32_t detail) {
    if (finished_) return;
    finished_ = true;
    status_ = status;
    data_ = std::move(data);
    detail_ = detail;
    Log(L"finished: status %d, %u characters, detail %u", static_cast<int>(status), data_.size(), detail);
    // Not from inside one of the WebView's own events.
    auto self = shared_from_this();
    dispatcher_.RunAsync(CoreDispatcherPriority::Normal, [self]() { self->Close(); });
  }

  void Close() {
    Page& p = *g_page;
    RestoreStatusBar();
    SitePage(false, false, 0, 0);
    p.web.NavigationStarting(starting_);
    p.web.NavigationCompleted(completed_);
    p.web.UnsupportedUriSchemeIdentified(unsupported_);
    p.web.NewWindowRequested(new_window_);
    p.root.Children().GetAt(0).as<Grid>().Children().GetAt(1).as<Button>().Click(close_);
    SystemNavigationManager::GetForCurrentView().BackRequested(back_);
    window_.SizeChanged(size_);
    ApplicationView::GetForCurrentView().VisibleBoundsChanged(bounds_);
    p.root.IsHitTestVisible(false);
    p.popup.HorizontalOffset(kAway);
    try {
      p.web.NavigateToString(L"");
    } catch (...) {
    }
    SetEvent(done_.get());
  }

  const Uri start_;
  const std::wstring callback_;
  std::wstring first_;
  Window window_{nullptr};
  CoreDispatcher dispatcher_{nullptr};
  event_token starting_{}, completed_{}, unsupported_{}, new_window_{}, close_{}, back_{}, size_{}, bounds_{};
  StatusBar bar_{nullptr};
  IReference<winrt::Windows::UI::Color> bar_foreground_{nullptr};
  bool started_ = false;  // our first page has been announced
  bool finished_ = false;
  // The last page's load.
  bool failed_ = false;
  uint32_t error_ = 0;
  WebAuthenticationStatus status_ = WebAuthenticationStatus::UserCancel;
  hstring data_;
  uint32_t detail_ = 0;
  handle done_{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
};

volatile LONG g_open = 0;  // a sign-in of ours is on screen

IAsyncOperation<WebAuthenticationResult> Wait(std::shared_ptr<SignIn> sign_in) {
  struct Closed {
    ~Closed() { InterlockedExchange(&g_open, 0); }
  } closed;
  auto cancellation = co_await get_cancellation_token();
  cancellation.callback([sign_in]() { sign_in->Cancel(); });
  co_await resume_on_signal(sign_in->done());
  co_return sign_in->result();
}

// Why a request is not for us, or null.
const wchar_t* NotOurs(WebAuthenticationOptions options, Uri const& start, Uri const& callback) {
  wchar_t engine[16] = {};
  GetEnvironmentVariableW(L"VW_WEBAUTH_ENGINE", engine, 16);
  if (_wcsicmp(engine, L"microsoft") == 0) return L"VW_WEBAUTH_ENGINE says so";
  // Microsoft's says what is wrong with these.
  if (!start || !callback) return L"no address";
  if (start.SchemeName() != L"https") return L"the start address is not https";
  if ((static_cast<uint32_t>(options) & ~static_cast<uint32_t>(WebAuthenticationOptions::UseTitle)) != 0) {
    return L"options";
  }
  return nullptr;
}

// The phone's own page of accounts gets from Google what it cannot do without
// (accounts.h).
Uri ForAccounts(Uri const& start) {
  HMODULE page = vw_accounts::Page();
  if (!page || !start) return start;
  vw_accounts::Watch(page, &Log);
  try {
    const std::wstring raw(start.RawUri());
    const std::wstring asked = vw_accounts::Ask(raw);
    if (asked == raw) return start;
    Log(L"Google is asked for the user's name and a new consent as well");
    return Uri(asked);
  } catch (hresult_error const& e) {
    Log(L"the address stays as it is: 0x%08x", static_cast<unsigned>(e.code()));
    return start;
  }
}

struct Broker : implements<Broker, winrt::Windows::Foundation::IActivationFactory, IWebAuthenticationBrokerStatics,
                           IWebAuthenticationBrokerStatics2> {
  winrt::Windows::Foundation::IInspectable ActivateInstance() const { throw hresult_not_implemented(); }

  // IWebAuthenticationBrokerStatics
  IAsyncOperation<WebAuthenticationResult> AuthenticateAsync(WebAuthenticationOptions const& options,
                                                             Uri const& address, Uri const& callback) {
    Log(L"AuthenticateAsync options %u, %ls -> %ls", static_cast<uint32_t>(options),
        address ? Shown(std::wstring(address.RawUri())).c_str() : L"(none)",
        callback ? Shown(std::wstring(callback.RawUri())).c_str() : L"(none)");
    const Uri start = ForAccounts(address);
    const wchar_t* why = NotOurs(options, start, callback);
    if (!why && InterlockedCompareExchange(&g_open, 1, 0) != 0) why = L"one is open";
    if (!why) {
      try {
        auto sign_in = std::make_shared<SignIn>(start, callback);
        sign_in->Open();
        return Wait(sign_in);
      } catch (hresult_error const& e) {
        Log(L"the page cannot be shown: 0x%08x %ls", static_cast<unsigned>(e.code()), e.message().c_str());
        InterlockedExchange(&g_open, 0);
        why = L"no page";
      }
    }
    Log(L"to Microsoft's broker: %ls", why);
    return MicrosoftStatics<IWebAuthenticationBrokerStatics>().AuthenticateAsync(options, start, callback);
  }
  IAsyncOperation<WebAuthenticationResult> AuthenticateAsync(WebAuthenticationOptions const& options,
                                                             Uri const& start) {
    Log(L"AuthenticateAsync without a callback (single sign-on), options %u: Microsoft's",
        static_cast<uint32_t>(options));
    return MicrosoftStatics<IWebAuthenticationBrokerStatics>().AuthenticateAsync(options, start);
  }
  Uri GetCurrentApplicationCallbackUri() {
    return MicrosoftStatics<IWebAuthenticationBrokerStatics>().GetCurrentApplicationCallbackUri();
  }

  // IWebAuthenticationBrokerStatics2
  void AuthenticateAndContinue(Uri const& start) {
    MicrosoftStatics<IWebAuthenticationBrokerStatics2>().AuthenticateAndContinue(start);
  }
  void AuthenticateAndContinue(Uri const& start, Uri const& callback) {
    MicrosoftStatics<IWebAuthenticationBrokerStatics2>().AuthenticateAndContinue(start, callback);
  }
  void AuthenticateAndContinue(Uri const& start, Uri const& callback,
                               winrt::Windows::Foundation::Collections::ValueSet const& data,
                               WebAuthenticationOptions const& options) {
    MicrosoftStatics<IWebAuthenticationBrokerStatics2>().AuthenticateAndContinue(start, callback, data, options);
  }
  IAsyncOperation<WebAuthenticationResult> AuthenticateSilentlyAsync(Uri const& start) {
    return MicrosoftStatics<IWebAuthenticationBrokerStatics2>().AuthenticateSilentlyAsync(start);
  }
  IAsyncOperation<WebAuthenticationResult> AuthenticateSilentlyAsync(Uri const& start,
                                                                     WebAuthenticationOptions const& options) {
    return MicrosoftStatics<IWebAuthenticationBrokerStatics2>().AuthenticateSilentlyAsync(start, options);
  }
};

}  // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    g_self = instance;
    DisableThreadLibraryCalls(instance);
  }
  return TRUE;
}

extern "C" HRESULT __stdcall DllGetActivationFactory(HSTRING id, ::IActivationFactory** factory) {
  if (!factory) return E_POINTER;
  *factory = nullptr;
  try {
    hstring name;
    copy_from_abi(name, id);
    if (name != kBroker) return CLASS_E_CLASSNOTAVAILABLE;
    *factory = static_cast<::IActivationFactory*>(
        detach_abi(make<Broker>().as<winrt::Windows::Foundation::IActivationFactory>()));
    return S_OK;
  } catch (...) {
    return to_hresult();
  }
}

// The proxies of the class's interfaces ({CDE7427E-...} in the registry) stay
// Microsoft's.
extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID iid, void** out) {
  if (out) *out = nullptr;
  using GetClass = HRESULT(__stdcall*)(REFCLSID, REFIID, void**);
  auto get = Microsoft() ? reinterpret_cast<GetClass>(GetProcAddress(Microsoft(), "DllGetClassObject")) : nullptr;
  return get ? get(clsid, iid, out) : CLASS_E_CLASSNOTAVAILABLE;
}

extern "C" HRESULT __stdcall DllCanUnloadNow() {
  return S_FALSE;
}
