// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// rules.h -- which addresses are a hosted web app's own: its start page's site
// and what the manifest's uap:ApplicationContentUriRules include. The rest
// opens in the phone's browser, as Microsoft's host has it. No Windows types,
// so that a PC test can run it.

#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace vw_webapp {

inline std::wstring Lower(std::wstring_view text) {
  std::wstring out(text);
  for (wchar_t& c : out) {
    if (c >= L'A' && c <= L'Z') c += 32;
  }
  return out;
}

inline bool IsWeb(std::wstring_view url) {
  const std::wstring start = Lower(url.substr(0, 8));
  return start.rfind(L"https://", 0) == 0 || start.rfind(L"http://", 0) == 0;
}

// "*" stands for any run of characters.
inline bool Matches(std::wstring_view pattern, std::wstring_view text) {
  size_t p = 0, t = 0, star = std::wstring_view::npos, mark = 0;
  while (t < text.size()) {
    if (p < pattern.size() && pattern[p] == L'*') {
      star = p++;
      mark = t;
    } else if (p < pattern.size() && pattern[p] == text[t]) {
      ++p;
      ++t;
    } else if (star != std::wstring_view::npos) {
      p = star + 1;
      t = ++mark;
    } else {
      return false;
    }
  }
  while (p < pattern.size() && pattern[p] == L'*') ++p;
  return p == pattern.size();
}

struct Parts {
  std::wstring scheme, host;  // lower case; the host without port and user
  std::wstring rest;          // the path and what follows, "/" at least
};

inline Parts Split(std::wstring_view url) {
  Parts out;
  const size_t colon = url.find(L"://");
  if (colon == std::wstring_view::npos) return out;
  out.scheme = Lower(url.substr(0, colon));
  std::wstring_view after = url.substr(colon + 3);
  const size_t end = after.find_first_of(L"/?#");
  std::wstring_view authority = after.substr(0, end);
  out.rest = end == std::wstring_view::npos ? L"/" : std::wstring(after.substr(end));
  if (out.rest[0] != L'/') out.rest.insert(0, 1, L'/');
  if (const size_t at = authority.rfind(L'@'); at != std::wstring_view::npos) authority.remove_prefix(at + 1);
  if (!authority.empty() && authority[0] != L'[') authority = authority.substr(0, authority.find(L':'));
  out.host = Lower(authority);
  return out;
}

struct Rule {
  bool include = true;
  std::wstring match;
};

class Rules {
 public:
  Rules() = default;
  Rules(std::wstring_view start_page, std::vector<Rule> rules) : rules_(std::move(rules)) {
    site_ = Split(start_page).host;
    if (site_.rfind(L"www.", 0) == 0) site_.erase(0, 4);
  }

  // Of an http(s) address. The start page's site with its subdomains is always
  // the app's. An "exclude" goes by the whole address, an "include" by scheme
  // and host only: manifests name one page and mean its site, and a page too
  // many in the app does less harm than one the user is thrown out for.
  bool Own(std::wstring_view url) const {
    const Parts to = Split(url);
    if (to.host.empty()) return true;
    for (const Rule& rule : rules_) {
      if (rule.include) continue;
      const Parts r = Split(rule.match);
      if (Matches(r.scheme, to.scheme) && Matches(r.host, to.host) &&
          (Matches(r.rest, to.rest) || to.rest.rfind(r.rest, 0) == 0)) {
        return false;
      }
    }
    if (to.host == site_ || (to.host.size() > site_.size() && !site_.empty() &&
                             to.host.compare(to.host.size() - site_.size(), site_.size(), site_) == 0 &&
                             to.host[to.host.size() - site_.size() - 1] == L'.')) {
      return true;
    }
    for (const Rule& rule : rules_) {
      if (!rule.include) continue;
      const Parts r = Split(rule.match);
      if (Matches(r.scheme, to.scheme) && Matches(r.host, to.host)) return true;
    }
    return false;
  }

 private:
  std::wstring site_;
  std::vector<Rule> rules_;
};

// Whether a command line starts the app itself: "... -ServerName:App.wwa", and
// not its background tasks ("App.wwa.bt") or the media host.
inline bool StartsApp(std::wstring_view command_line) {
  while (!command_line.empty() && (command_line.back() == L' ' || command_line.back() == L'"')) {
    command_line.remove_suffix(1);
  }
  return command_line.size() > 4 && Lower(command_line.substr(command_line.size() - 4)) == L".wwa";
}

}  // namespace vw_webapp
