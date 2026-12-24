// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// accounts.h -- a Google account in the phone's own Settings: what its page
// (AccountsControlUI.dll, the process AccountsControlHost.exe) needs of Google
// after our window has brought it the code.
//
// The page asks Google for the tokens and then for the user, and looks up
// "access_token", "token_type", "expires_in" and "refresh_token" in the one
// answer, "email" and "name" in the other, each with JsonObject.Lookup. A key
// that is not there is E_BOUNDS, and that is the end: "Error code:
// 0x8000000B", no account. But Google gives
//   "name"           only with the permission userinfo.profile, which the page
//                    does not ask for;
//   "refresh_token"  only when the user has agreed just now, which Google does
//                    not ask a returning user unless told to.
// So the address the page opens gets both, and an answer that has an address
// and no name still gets the address for a name.
//
// It is done at three functions the page imports, in this process's copy of
// its import table. By the same three the page's steps, the names of what
// Google's answers hold and the code of the error it shows go to the log: the
// values, the user's tokens among them, do not. The error in the window gets
// the name of the step it came at.

#pragma once

#include <windows.h>
#include <unknwn.h>
#include <winstring.h>

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>

#include <string>
#include <string_view>

namespace vw_accounts {

using LogFunction = void (*)(const wchar_t* format, ...);
inline LogFunction g_log = nullptr;

// The page's code, when this is its process.
inline HMODULE Page() { return GetModuleHandleW(L"AccountsControlUI.dll"); }

// --- the address -----------------------------------------------------------------

// The value of a parameter in |url|'s query: where it begins and ends, or no
// place at all.
struct Span {
  size_t begin = std::wstring::npos, end = std::wstring::npos;
  explicit operator bool() const { return begin != std::wstring::npos; }
};
inline Span Parameter(std::wstring const& url, std::wstring_view name) {
  size_t at = url.find(L'?');
  while (at != std::wstring::npos) {
    const size_t next = url.find(L'&', ++at);
    const size_t end = next == std::wstring::npos ? url.size() : next;
    const size_t value = at + name.size() + 1;
    if (value <= end && url.compare(at, name.size(), name) == 0 && url[value - 1] == L'=') return {value, end};
    at = next;
  }
  return {};
}

// Google's address with the user's name and a consent given now asked for too;
// any other as it is.
inline std::wstring Ask(std::wstring url) {
  constexpr std::wstring_view kGoogle = L"https://accounts.google.com/o/oauth2/";
  if (url.compare(0, kGoogle.size(), kGoogle) != 0 || url.find(L'#') != std::wstring::npos) return url;
  if (const Span scope = Parameter(url, L"scope")) {
    const std::wstring asked = url.substr(scope.begin, scope.end - scope.begin);
    if (asked.find(L"userinfo.email") != std::wstring::npos && asked.find(L"profile") == std::wstring::npos) {
      url.insert(scope.end, L"+https%3A%2F%2Fwww.googleapis.com%2Fauth%2Fuserinfo.profile");
    }
  }
  const Span access = Parameter(url, L"access_type");
  if (access && url.compare(access.begin, access.end - access.begin, L"offline") == 0 &&
      !Parameter(url, L"prompt") && !Parameter(url, L"approval_prompt")) {
    url += L"&prompt=consent";
  }
  return url;
}

// --- Google's answers ------------------------------------------------------------

using winrt::Windows::Data::Json::IJsonObjectStatics;
using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;
using winrt::Windows::Data::Json::JsonValueType;

inline bool HasText(JsonObject const& object, winrt::hstring const& key) {
  if (!object.HasKey(key)) return false;
  const auto value = object.GetNamedValue(key);
  return value.ValueType() == JsonValueType::String && !value.GetString().empty();
}

inline void Answer(JsonObject const& object) {
  try {
    std::wstring names;
    for (auto const& pair : object) {
      if (!names.empty()) names += L", ";
      names += pair.Key();
    }
    g_log(L"the account page has an answer: %ls", names.c_str());
    // Google's own words for a refusal, "invalid_grant": nothing of the user's.
    for (const wchar_t* key : {L"error", L"error_description"}) {
      if (HasText(object, key)) g_log(L"  %ls: %.200ls", key, object.GetNamedString(key).c_str());
    }
    if (HasText(object, L"email") && !HasText(object, L"name")) {
      object.SetNamedValue(L"name", JsonValue::CreateStringValue(object.GetNamedString(L"email")));
      g_log(L"  no name in it: the address stands for it");
    }
  } catch (winrt::hresult_error const& e) {
    g_log(L"the answer cannot be looked at: 0x%08x", static_cast<unsigned>(e.code()));
  }
}

// Stands before Windows.Data.Json.JsonObject's own statics.
struct JsonStatics : winrt::implements<JsonStatics, IJsonObjectStatics> {
  explicit JsonStatics(IJsonObjectStatics real) : real_(std::move(real)) {}
  JsonObject Parse(winrt::hstring const& text) const {
    JsonObject object{nullptr};
    try {
      object = real_.Parse(text);
    } catch (winrt::hresult_error const& e) {
      g_log(L"the account page has an answer of %u characters that is no JSON object: 0x%08x", text.size(),
            static_cast<unsigned>(e.code()));
      throw;
    }
    Answer(object);
    return object;
  }
  bool TryParse(winrt::hstring const& text, JsonObject& object) const {
    const bool parsed = real_.TryParse(text, object);
    if (parsed && object) Answer(object);
    return parsed;
  }

 private:
  const IJsonObjectStatics real_;
};

// --- the page's imports ------------------------------------------------------------

inline HRESULT(__cdecl* g_get_factory)(const wchar_t*, const GUID&, void**) = nullptr;
inline HRESULT(WINAPI* g_make_string)(PCWSTR, UINT32, HSTRING_HEADER*, HSTRING*) = nullptr;
inline DWORD(WINAPI* g_format_message)(DWORD, LPCVOID, DWORD, DWORD, LPWSTR, DWORD, va_list*) = nullptr;

inline HRESULT __cdecl GetFactory(const wchar_t* name, const GUID& iid, void** factory) {
  const HRESULT hr = g_get_factory(name, iid, factory);
  if (FAILED(hr) || !factory || !*factory || winrt::guid(iid) != winrt::guid_of<IJsonObjectStatics>() ||
      wcscmp(name, L"Windows.Data.Json.JsonObject") != 0) {
    return hr;
  }
  try {
    IJsonObjectStatics real{nullptr};
    winrt::copy_from_abi(real, *factory);
    IJsonObjectStatics ours = winrt::make<JsonStatics>(real);
    static_cast<::IUnknown*>(*factory)->Release();
    *factory = winrt::detach_abi(ours);
  } catch (...) {
    // Then the page has the real ones.
  }
  return hr;
}

// The step the page is at.
inline const wchar_t* volatile g_step = nullptr;

// The page names each step before it, and keeps the name for its telemetry.
inline HRESULT WINAPI MakeString(PCWSTR text, UINT32 length, HSTRING_HEADER* header, HSTRING* string) {
  static constexpr std::wstring_view kSteps[] = {
      L"AuthenticateAsync", L"PostAsync", L"ReadAsStringAsync", L"ReadGoogleResponse",
      L"GetTokensFromGoogleJsonResponse", L"GetStringAsync", L"GetEmailAddressFromGoogleJsonResponse",
      L"TryGetExistingAccount", L"GetAccountsAsync", L"DiscoverInternetMailServerConfigAsync",
      L"CreateGoogleAccountProperties", L"CreateAccountAsync", L"VerifyAccountAndSave"};
  if (text && length >= 9) {
    for (std::wstring_view step : kSteps) {
      if (step.size() == length && step == std::wstring_view(text, length)) {
        g_step = step.data();
        g_log(L"the account page: %ls", step.data());
        break;
      }
    }
  }
  return g_make_string(text, length, header, string);
}

// Its text for a failure takes the code as the insert %1!x!. The other texts
// made this way are addresses with the user's codes in them.
inline DWORD WINAPI FormatText(DWORD flags, LPCVOID source, DWORD id, DWORD language, LPWSTR out, DWORD size,
                               va_list* args) {
  constexpr DWORD kPlain = FORMAT_MESSAGE_FROM_STRING;
  const bool failure = flags == kPlain && source && out && args && wcsstr(static_cast<const wchar_t*>(source), L"%1!x!");
  const wchar_t* step = g_step;
  if (failure) {
    va_list copy;
    va_copy(copy, *args);
    g_log(L"the account page shows an error: 0x%08X, at %ls", va_arg(copy, unsigned), step ? step : L"no step");
    va_end(copy);
  }
  const DWORD made = g_format_message(flags, source, id, language, out, size, args);
  if (!failure || !made || !step) return made;
  const DWORD more = static_cast<DWORD>(wcslen(step)) + 1;
  if (made >= size || more >= size - made) return made;
  out[made] = L' ';
  wmemcpy(out + made + 1, step, more);
  return made + more;
}

// Where |module| keeps the address of a function it imports. By the beginning
// of the name: a C++ one ends differently on each processor.
inline void** ImportSlot(HMODULE module, std::string_view name) {
  uint8_t* base = reinterpret_cast<uint8_t*>(module);
  const auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
  const IMAGE_DATA_DIRECTORY& imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (!imports.VirtualAddress) return nullptr;
  for (auto* dll = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + imports.VirtualAddress); dll->Name; ++dll) {
    if (!dll->OriginalFirstThunk) continue;
    const auto* names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + dll->OriginalFirstThunk);
    void** slots = reinterpret_cast<void**>(base + dll->FirstThunk);
    for (size_t i = 0; names[i].u1.AddressOfData; ++i) {
      if (IMAGE_SNAP_BY_ORDINAL(names[i].u1.Ordinal)) continue;
      const auto* entry = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names[i].u1.AddressOfData);
      if (strncmp(entry->Name, name.data(), name.size()) == 0) return &slots[i];
    }
  }
  return nullptr;
}

template <typename F>
bool Take(HMODULE page, std::string_view name, F ours, F* theirs) {
  void** slot = ImportSlot(page, name);
  DWORD old = 0;
  if (!slot || !VirtualProtectFromApp(slot, sizeof(void*), PAGE_READWRITE, &old)) {
    g_log(L"the account page's %hs cannot be taken: %lu", name.data(), slot ? GetLastError() : 0);
    return false;
  }
  *theirs = reinterpret_cast<F>(*slot);
  InterlockedExchangePointer(slot, reinterpret_cast<void*>(ours));
  VirtualProtectFromApp(slot, sizeof(void*), old, &old);
  return true;
}

// Once in a process, before the page asks Google: this DLL is never unloaded.
inline void Watch(HMODULE page, LogFunction log) {
  static volatile LONG watched = 0;
  if (!page || InterlockedCompareExchange(&watched, 1, 0) != 0) return;
  g_log = log;
  const bool answers = Take(page, "?GetActivationFactoryByPCWSTR@@", &GetFactory, &g_get_factory);
  const bool steps = Take(page, "WindowsCreateStringReference", &MakeString, &g_make_string);
  const bool errors = Take(page, "FormatMessageW", &FormatText, &g_format_message);
  log(L"the account page is watched: answers %d, steps %d, errors %d", answers, steps, errors);
}

}  // namespace vw_accounts
