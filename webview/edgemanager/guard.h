// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// guard.h -- a way back for the hosts Venetium stands in for unasked (the web
// view of HTML apps, hosted web apps): when an app has died twice in a row
// before a page of it came up on Venetium, it gets EdgeHTML again, for a day or
// until this DLL changes. The count is a small file in the app's own folder.

#pragma once

#include <windows.h>

#include <stdint.h>
#include <stdio.h>

#include <string>

namespace vw_guard {

constexpr int kAttempts = 2;

// What tells this build of the DLL from another: its link time.
inline unsigned long Stamp() {
  HMODULE self = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(&Stamp), &self);
  const uint8_t* base = reinterpret_cast<const uint8_t*>(self);
  if (!base) return 0;
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  return reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew)->FileHeader.TimeDateStamp;
}

inline int Failures(const std::wstring& file) {
  HANDLE h = CreateFile2(file.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
  if (h == INVALID_HANDLE_VALUE) return 0;
  char text[64] = {};
  DWORD got = 0;
  FILETIME written = {}, now = {};
  ReadFile(h, text, sizeof(text) - 1, &got, nullptr);
  GetFileTime(h, nullptr, nullptr, &written);
  CloseHandle(h);
  GetSystemTimeAsFileTime(&now);
  auto ticks = [](const FILETIME& t) { return (static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
  const uint64_t day = 24ull * 3600 * 10000000;
  if (ticks(now) > ticks(written) + day) return 0;
  unsigned long stamp = 0;
  int count = 0;
  if (sscanf_s(text, "%lx %d", &stamp, &count) != 2 || stamp != Stamp()) return 0;
  return count;
}

// Before Venetium is taken: whether it may be, and the attempt noted.
inline bool Enter(const std::wstring& file) {
  const int failures = Failures(file);
  if (failures >= kAttempts) return false;
  HANDLE h = CreateFile2(file.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
  if (h == INVALID_HANDLE_VALUE) return true;
  char text[64];
  int n = sprintf_s(text, "%lx %d\n", Stamp(), failures + 1);
  DWORD wrote = 0;
  WriteFile(h, text, static_cast<DWORD>(n), &wrote, nullptr);
  CloseHandle(h);
  return true;
}

// A page came up, or the user left in good order.
inline void Passed(const std::wstring& file) { DeleteFileW(file.c_str()); }

}  // namespace vw_guard
