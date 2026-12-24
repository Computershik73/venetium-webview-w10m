// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// bridge.cc -- see bridge.h. The page's script asks with JSON:
//   {"op":"start","url":u}      the engine, as a document starts: our script or ""
//   {"op":"globals"}            the objects added: [{"n":name,"v":object}]
//   {"op":"type","t":name}      what a type has: methods, properties, events
//   {"op":"get"|"set"|"call","o":id,"n":member[,"v"|"a"]}
//   {"op":"await","o":id}       an asynchronous operation's result, later
//   {"op":"cancel","o":id}
//   {"op":"listen","o":id,"n":event,"on":bool}
//   {"op":"release","o":id,"n":count}   the page's object for it is gone
//   {"op":"end"}                the document is gone
// and gets {"v":value} or {"e":message,"h":hresult}. Values: JSON, and
//   {"$o":id,"$t":type[,"$p":1]}  an object (an asynchronous operation: $p)
//   {"$d":ms}                     a DateTime
//   {"$f":id}                     a function of the page's (a delegate)
// The host's messages: {"k":"done","o":id,"ok":1,"v":v} (or "e","h"),
// {"k":"progress","o":id,"v":v}, {"k":"event","o":id,"n":name,"a":[args]},
// {"k":"fn","f":id,"a":[args]}, {"k":"fnfree","f":id}.

#include "bridge.h"

#include <roapi.h>
#include <winstring.h>
#include <windows.foundation.h>
#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>
#include <appmodel.h>

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include "json.h"
#include "trace.h"
#include "winrt_meta.h"

namespace vw_bridge {
namespace {

using Microsoft::WRL::ComPtr;
using vw_json::Value;
using vw_meta::Kind;
using vw_meta::Method;
using vw_meta::Param;
using vw_meta::Type;
using vw_trace::Line;
namespace WF = ABI::Windows::Foundation;

void (*g_post)(int32_t, const char*, uint32_t) = nullptr;

// --- small things ------------------------------------------------------------

struct Srw {
  explicit Srw(SRWLOCK* lock) : lock_(lock) { AcquireSRWLockExclusive(lock_); }
  ~Srw() { ReleaseSRWLockExclusive(lock_); }
  SRWLOCK* lock_;
};

std::string Utf8(const wchar_t* w, int n) {
  if (!w || !n) return std::string();
  int size = WideCharToMultiByte(CP_UTF8, 0, w, n, nullptr, 0, nullptr, nullptr);
  if (size <= 0) return std::string();
  std::string out(size, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, n, &out[0], size, nullptr, nullptr);
  return out;
}

std::wstring Wide(const std::string& s) {
  if (s.empty()) return std::wstring();
  int size = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring out(size, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &out[0], size);
  return out;
}

std::string HstringText(HSTRING h) {
  UINT32 n = 0;
  const wchar_t* w = WindowsGetStringRawBuffer(h, &n);
  return Utf8(w, static_cast<int>(n));
}

// Chakra's names: methods and properties in camel case ("GetAt" getAt,
// "UIElement" uiElement), events in lower case.
std::string Camel(const std::string& name) {
  size_t n = 0;
  while (n < name.size() && isupper(static_cast<unsigned char>(name[n]))) ++n;
  if (!n) return name;
  std::string out = name;
  size_t lower = n;
  if (n > 1 && n < name.size() && islower(static_cast<unsigned char>(name[n]))) lower = n - 1;
  for (size_t i = 0; i < lower; ++i) out[i] = static_cast<char>(tolower(static_cast<unsigned char>(out[i])));
  return out;
}

std::string Lower(std::string s) {
  for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string HrText(HRESULT hr) {
  wchar_t text[512] = {};
  DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, hr, 0, text, 512,
                           nullptr);
  while (n && (text[n - 1] == L'\r' || text[n - 1] == L'\n' || text[n - 1] == L' ')) --n;
  char code[16];
  snprintf(code, sizeof(code), "0x%08lx", static_cast<unsigned long>(hr));
  return n ? Utf8(text, static_cast<int>(n)) + " (" + code + ")" : std::string(code);
}

volatile LONG g_lines = 0;
// The log gets the first few thousand of the bridge's lines, then one in a hundred.
bool Logging() {
  LONG n = InterlockedIncrement(&g_lines);
  return n <= 4000 || n % 100 == 0;
}

std::string Clip(const std::string& s, size_t max = 400) {
  return s.size() <= max ? s : s.substr(0, max) + "...";
}

// --- the objects added, the documents --------------------------------------------

SRWLOCK g_lock = SRWLOCK_INIT;  // everything below in this section

struct Allowed {
  std::string name;
  ComPtr<IInspectable> object;
};
std::vector<Allowed> g_allowed;
volatile bool g_html_host = false;

struct EventHook {
  int64_t token = 0;
  ComPtr<IUnknown> delegate;
  const vw_meta::Type* iface = nullptr;
  const Method* remove = nullptr;
};

struct Entry {
  ComPtr<IInspectable> object;
  IUnknown* identity = nullptr;  // the object's IUnknown, no reference of its own
  const Type* type = nullptr;
  int32_t realm = 0;
  uint32_t handed = 0;  // references the page was given and has not released
  std::map<std::string, EventHook> events;
};
std::map<uint32_t, Entry> g_objects;
std::map<std::pair<int32_t, IUnknown*>, uint32_t> g_identities;
uint32_t g_next_object = 1;
std::set<int32_t> g_realms;

// --- the manifest's content URIs ---------------------------------------------------

struct Rule {
  std::string scheme, host, path;
  bool include = true;
};

std::vector<Rule> ParseRules(const std::string& xml) {
  std::vector<Rule> rules;
  size_t at = 0;
  while ((at = xml.find("Rule ", at)) != std::string::npos) {
    size_t close = xml.find('>', at);
    if (close == std::string::npos) break;
    std::string tag = xml.substr(at, close - at);
    at = close;
    auto attr = [&tag](const char* name) {
      std::string key = std::string(name) + "=\"";
      size_t p = tag.find(key);
      if (p == std::string::npos) return std::string();
      p += key.size();
      size_t q = tag.find('"', p);
      return q == std::string::npos ? std::string() : tag.substr(p, q - p);
    };
    std::string match = Lower(attr("Match"));
    if (match.empty()) continue;
    Rule rule;
    rule.include = Lower(attr("Type")) != "exclude";
    size_t colon = match.find("://");
    if (colon == std::string::npos) continue;
    rule.scheme = match.substr(0, colon);
    std::string rest = match.substr(colon + 3);
    size_t slash = rest.find('/');
    rule.host = slash == std::string::npos ? rest : rest.substr(0, slash);
    rule.path = slash == std::string::npos ? "/" : rest.substr(slash);
    rules.push_back(rule);
  }
  return rules;
}

const std::vector<Rule>& ContentRules() {
  static std::vector<Rule>* rules = []() {
    auto* list = new std::vector<Rule>();
    UINT32 length = 0;
    GetCurrentPackagePath(&length, nullptr);
    std::wstring path(length, L'\0');
    if (!length || GetCurrentPackagePath(&length, &path[0]) != ERROR_SUCCESS) return list;
    path.resize(wcslen(path.c_str()));
    path += L"\\AppxManifest.xml";
    HANDLE file = CreateFile2(path.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
    if (file == INVALID_HANDLE_VALUE) return list;
    std::string xml;
    char buffer[16384];
    DWORD got = 0;
    while (ReadFile(file, buffer, sizeof(buffer), &got, nullptr) && got) xml.append(buffer, got);
    CloseHandle(file);
    *list = ParseRules(xml);
    Line("bridge: the manifest lists %u content URI rule(s)", static_cast<unsigned>(list->size()));
    return list;
  }();
  return *rules;
}

bool HostMatches(const std::string& pattern, const std::string& host) {
  std::vector<std::string> p, h;
  auto split = [](const std::string& s, std::vector<std::string>* out) {
    size_t start = 0;
    for (;;) {
      size_t dot = s.find('.', start);
      out->push_back(s.substr(start, dot == std::string::npos ? std::string::npos : dot - start));
      if (dot == std::string::npos) break;
      start = dot + 1;
    }
  };
  split(pattern, &p);
  split(host, &h);
  // A leading "*" stands for one or more labels ("https://*.microsoft.com/"
  // takes a.b.microsoft.com too); others for one.
  bool leading = !p.empty() && p[0] == "*";
  if (leading ? h.size() < p.size() : h.size() != p.size()) return false;
  size_t skip = h.size() - p.size();
  for (size_t i = 0; i < p.size(); ++i) {
    if (p[i] != "*" && p[i] != h[i + skip]) return false;
  }
  return true;
}

// Whether a document at |url| gets the objects: as EdgeHTML gave them,
// the app's own content (ms-appx-web:, ms-local-stream:, a string) and the
// https pages its manifest names.
bool MayHaveObjects(const std::string& raw) {
  std::string url = Lower(raw);
  if (url.rfind("ms-local-stream:", 0) == 0 || url.rfind("ms-appx-web:", 0) == 0 || url.rfind("ms-appx:", 0) == 0 ||
      url.rfind("data:", 0) == 0) {
    return true;
  }
  size_t colon = url.find("://");
  if (colon == std::string::npos) return false;
  std::string scheme = url.substr(0, colon);
  std::string rest = url.substr(colon + 3);
  size_t slash = rest.find('/');
  std::string host = slash == std::string::npos ? rest : rest.substr(0, slash);
  std::string path = slash == std::string::npos ? "/" : rest.substr(slash);
  size_t port = host.find(':');
  if (port != std::string::npos) host = host.substr(0, port);
  bool included = false;
  for (const Rule& rule : ContentRules()) {
    if (rule.scheme != scheme || !HostMatches(rule.host, host) || path.compare(0, rule.path.size(), rule.path) != 0) {
      continue;
    }
    if (!rule.include) return false;
    included = true;
  }
  return included;
}

// --- types as the page sees them ---------------------------------------------------

struct Member {
  const Type* iface = nullptr;
  const Method* method = nullptr;
};

struct TypeIndex {
  const Type* type = nullptr;
  std::map<std::string, std::vector<Member>> methods;  // by the page's name
  std::map<std::string, Member> getters, setters;
  std::map<std::string, std::pair<Member, Member>> events;  // add, remove
  std::map<std::string, Member> abi;  // by the metadata's name
  std::string collection;  // vector, view, map, mapview, iterator, iterable
  const Type* key = nullptr;  // a map's
  bool async = false;
  std::string description;  // the JSON the page gets
};

SRWLOCK g_types_lock = SRWLOCK_INIT;
std::map<const Type*, TypeIndex*> g_indexes;
std::set<std::string> g_unknown_names;

void Gather(const Type* iface, std::vector<const Type*>* out) {
  if (!iface || iface->kind != Kind::kInterface) return;
  for (const Type* seen : *out) {
    if (seen == iface) return;
  }
  out->push_back(iface);
  for (const Type* required : vw_meta::Interfaces(iface)) Gather(required, out);
}

const TypeIndex* IndexOf(const Type* type) {
  {
    Srw hold(&g_types_lock);
    auto it = g_indexes.find(type);
    if (it != g_indexes.end()) return it->second;
  }
  auto* index = new TypeIndex;
  index->type = type;
  std::vector<const Type*> ifaces;
  if (type->kind == Kind::kClass) {
    for (const Type* i : vw_meta::Interfaces(type)) Gather(i, &ifaces);
  } else {
    Gather(type, &ifaces);
  }
  static const struct {
    const char* def;
    const char* kind;
    int rank;
  } kCollections[] = {
      {"Windows.Foundation.Collections.IVector`1", "vector", 6},
      {"Windows.Foundation.Collections.IVectorView`1", "view", 5},
      {"Windows.Foundation.Collections.IMap`2", "map", 4},
      {"Windows.Foundation.Collections.IMapView`2", "mapview", 3},
      {"Windows.Foundation.Collections.IIterator`1", "iterator", 2},
      {"Windows.Foundation.Collections.IIterable`1", "iterable", 1},
  };
  int rank = 0;
  for (const Type* iface : ifaces) {
    if (iface->def == "Windows.Foundation.IAsyncAction" || iface->def == "Windows.Foundation.IAsyncOperation`1" ||
        iface->def == "Windows.Foundation.IAsyncActionWithProgress`1" ||
        iface->def == "Windows.Foundation.IAsyncOperationWithProgress`2") {
      index->async = true;
    }
    for (const auto& c : kCollections) {
      if (iface->def == c.def && c.rank > rank) {
        rank = c.rank;
        index->collection = c.kind;
        index->key = (c.rank == 4 || c.rank == 3) && !iface->args.empty() ? iface->args[0] : nullptr;
      }
    }
    for (const Method& m : vw_meta::Methods(iface)) {
      if (m.name.empty() || m.name[0] == '?') continue;
      Member member{iface, &m};
      if (!index->abi.count(m.name)) index->abi[m.name] = member;
      if (m.name.rfind("get_", 0) == 0) {
        std::string n = Camel(m.name.substr(4));
        if (!index->getters.count(n)) index->getters[n] = member;
      } else if (m.name.rfind("put_", 0) == 0) {
        std::string n = Camel(m.name.substr(4));
        if (!index->setters.count(n)) index->setters[n] = member;
      } else if (m.name.rfind("add_", 0) == 0) {
        index->events[Lower(m.name.substr(4))].first = member;
      } else if (m.name.rfind("remove_", 0) == 0) {
        index->events[Lower(m.name.substr(7))].second = member;
      } else {
        index->methods[Camel(m.name)].push_back(member);
      }
    }
  }
  Value d = Value::Object();
  d.Set("n", Value::String(type->name));
  Value methods = Value::Array();
  for (const auto& m : index->methods) methods.Push(Value::String(m.first));
  d.Set("m", std::move(methods));
  Value props = Value::Array();
  for (const auto& g : index->getters) {
    Value p = Value::Array();
    p.Push(Value::String(g.first));
    p.Push(Value::Bool(index->setters.count(g.first) != 0));
    props.Push(std::move(p));
  }
  d.Set("p", std::move(props));
  Value events = Value::Array();
  for (const auto& e : index->events) {
    if (e.second.first.method && e.second.second.method) events.Push(Value::String(e.first));
  }
  d.Set("e", std::move(events));
  if (!index->collection.empty()) d.Set("c", Value::String(index->collection));
  if (index->key) d.Set("k", Value::String(index->key->name));
  if (index->async) d.Set("a", Value::Bool(true));
  index->description = vw_json::Write(d);
  Srw hold(&g_types_lock);
  auto it = g_indexes.find(type);
  if (it != g_indexes.end()) {
    delete index;
    return it->second;
  }
  g_indexes[type] = index;
  return index;
}

// The type an object says it is (its runtime class name), when the
// metadata knows it.
const Type* RuntimeType(IInspectable* object) {
  HSTRING name = nullptr;
  if (FAILED(object->GetRuntimeClassName(&name)) || !name) return nullptr;
  std::string text = HstringText(name);
  WindowsDeleteString(name);
  {
    Srw hold(&g_types_lock);
    if (g_unknown_names.count(text)) return nullptr;
  }
  const Type* type = vw_meta::Find(text);
  if (!type || (type->kind != Kind::kClass && type->kind != Kind::kInterface)) {
    Srw hold(&g_types_lock);
    if (g_unknown_names.insert(text).second && Logging()) {
      Line("bridge: %s: not a type the metadata has (%s)", text.c_str(), vw_meta::LastError().c_str());
    }
    return nullptr;
  }
  return type;
}

// --- values: the page's JSON and the ABI's bytes --------------------------------------

struct Cleanup {
  std::vector<HSTRING> strings;
  std::vector<ComPtr<IUnknown>> refs;
  std::vector<void*> blocks;  // CoTaskMemAlloc'd
  std::vector<std::shared_ptr<std::vector<uint64_t>>> buffers;
  ~Cleanup() {
    for (HSTRING s : strings) WindowsDeleteString(s);
    for (void* b : blocks) CoTaskMemFree(b);
  }
};

constexpr int64_t kTicksTo1970 = 116444736000000000LL;

Value Project(int32_t realm, IUnknown* raw, const Type* declared);
bool ToNative(const Value& v, const Type* t, uint8_t* out, int32_t realm, Cleanup* c, std::string* error);
Value FromNative(const Type* t, const uint8_t* p, int32_t realm, bool owned);
Value FromArray(const Type* element, uint32_t count, const uint8_t* items, int32_t realm, bool owned);

template <typename T>
T Get(const uint8_t* p) {
  T v;
  memcpy(&v, p, sizeof(T));
  return v;
}
template <typename T>
void Put(uint8_t* p, T v) {
  memcpy(p, &v, sizeof(T));
}

double NumberOf(const Value& v) {
  if (v.is_number()) return v.number();
  if (v.is_bool()) return v.boolean() ? 1 : 0;
  if (v.is_string()) return atof(v.string().c_str());
  if (v.is_object()) return v.NumberAt("$d", 0);
  return 0;
}

int64_t Int64Of(const Value& v) {
  double d = NumberOf(v);
  if (!isfinite(d)) return 0;
  return static_cast<int64_t>(d);
}

ComPtr<WF::IPropertyValueStatics> PropertyValues() {
  static WF::IPropertyValueStatics* statics = []() -> WF::IPropertyValueStatics* {
    WF::IPropertyValueStatics* s = nullptr;
    RoGetActivationFactory(Microsoft::WRL::Wrappers::HStringReference(RuntimeClass_Windows_Foundation_PropertyValue).Get(),
                           IID_PPV_ARGS(&s));
    return s;
  }();
  return statics;
}

// A JSON value boxed for an Object or an IReference<T> parameter.
ComPtr<IInspectable> Box(const Value& v, const Type* target, Cleanup* c) {
  ComPtr<WF::IPropertyValueStatics> pv = PropertyValues();
  ComPtr<IInspectable> boxed;
  if (!pv || v.is_null()) return boxed;
  Kind kind = target ? target->kind : (v.is_bool() ? Kind::kBool : v.is_string() ? Kind::kString : Kind::kDouble);
  if (!target && v.is_object() && v.Find("$d")) kind = Kind::kStruct;
  if (target && target->kind == Kind::kEnum) kind = target->element->kind;
  switch (kind) {
    case Kind::kBool: pv->CreateBoolean(NumberOf(v) != 0, &boxed); break;
    case Kind::kUInt8: pv->CreateUInt8(static_cast<BYTE>(NumberOf(v)), &boxed); break;
    case Kind::kInt16: pv->CreateInt16(static_cast<INT16>(NumberOf(v)), &boxed); break;
    case Kind::kUInt16: pv->CreateUInt16(static_cast<UINT16>(NumberOf(v)), &boxed); break;
    case Kind::kInt32: pv->CreateInt32(static_cast<INT32>(NumberOf(v)), &boxed); break;
    case Kind::kUInt32: pv->CreateUInt32(static_cast<UINT32>(NumberOf(v)), &boxed); break;
    case Kind::kInt64: pv->CreateInt64(Int64Of(v), &boxed); break;
    case Kind::kUInt64: pv->CreateUInt64(static_cast<UINT64>(Int64Of(v)), &boxed); break;
    case Kind::kFloat: pv->CreateSingle(static_cast<FLOAT>(NumberOf(v)), &boxed); break;
    case Kind::kDouble: pv->CreateDouble(NumberOf(v), &boxed); break;
    case Kind::kChar16: {
      std::wstring w = Wide(v.is_string() ? v.string() : std::string());
      pv->CreateChar16(w.empty() ? 0 : w[0], &boxed);
      break;
    }
    case Kind::kString: {
      std::string s = v.is_string() ? v.string() : vw_json::Write(v);
      std::wstring w = Wide(s);
      HSTRING h = nullptr;
      WindowsCreateString(w.c_str(), static_cast<UINT32>(w.size()), &h);
      if (h) c->strings.push_back(h);
      pv->CreateString(h, &boxed);
      break;
    }
    case Kind::kGuid: {
      GUID g = {};
      vw_meta::ParseGuid(v.is_string() ? v.string() : std::string(), &g);
      pv->CreateGuid(g, &boxed);
      break;
    }
    case Kind::kStruct: {
      std::string name = target ? target->name : "Windows.Foundation.DateTime";
      if (name == "Windows.Foundation.DateTime") {
        WF::DateTime dt;
        dt.UniversalTime = static_cast<INT64>(NumberOf(v) * 10000.0) + kTicksTo1970;
        pv->CreateDateTime(dt, &boxed);
      } else if (name == "Windows.Foundation.TimeSpan") {
        WF::TimeSpan ts;
        ts.Duration = static_cast<INT64>(NumberOf(v) * 10000.0);
        pv->CreateTimeSpan(ts, &boxed);
      }
      break;
    }
    default:
      break;
  }
  return boxed;
}

// IPropertyValue's scalars as JSON; false for anything else.
bool Unbox(IInspectable* object, Value* out) {
  ComPtr<WF::IPropertyValue> pv;
  if (FAILED(object->QueryInterface(IID_PPV_ARGS(&pv)))) return false;
  WF::PropertyType type = WF::PropertyType_Empty;
  if (FAILED(pv->get_Type(&type))) return false;
  switch (type) {
    case WF::PropertyType_Empty: *out = Value(); return true;
    case WF::PropertyType_UInt8: { BYTE v = 0; pv->GetUInt8(&v); *out = Value::Number(v); return true; }
    case WF::PropertyType_Int16: { INT16 v = 0; pv->GetInt16(&v); *out = Value::Number(v); return true; }
    case WF::PropertyType_UInt16: { UINT16 v = 0; pv->GetUInt16(&v); *out = Value::Number(v); return true; }
    case WF::PropertyType_Int32: { INT32 v = 0; pv->GetInt32(&v); *out = Value::Number(v); return true; }
    case WF::PropertyType_UInt32: { UINT32 v = 0; pv->GetUInt32(&v); *out = Value::Number(v); return true; }
    case WF::PropertyType_Int64: { INT64 v = 0; pv->GetInt64(&v); *out = Value::Number(static_cast<double>(v)); return true; }
    case WF::PropertyType_UInt64: { UINT64 v = 0; pv->GetUInt64(&v); *out = Value::Number(static_cast<double>(v)); return true; }
    case WF::PropertyType_Single: { FLOAT v = 0; pv->GetSingle(&v); *out = Value::Number(v); return true; }
    case WF::PropertyType_Double: { DOUBLE v = 0; pv->GetDouble(&v); *out = Value::Number(v); return true; }
    case WF::PropertyType_Char16: {
      WCHAR v = 0;
      pv->GetChar16(&v);
      *out = Value::String(Utf8(&v, 1));
      return true;
    }
    case WF::PropertyType_Boolean: { boolean v = 0; pv->GetBoolean(&v); *out = Value::Bool(v != 0); return true; }
    case WF::PropertyType_String: {
      HSTRING v = nullptr;
      pv->GetString(&v);
      *out = Value::String(HstringText(v));
      WindowsDeleteString(v);
      return true;
    }
    case WF::PropertyType_DateTime: {
      WF::DateTime v = {};
      pv->GetDateTime(&v);
      Value d = Value::Object();
      d.Set("$d", Value::Number(static_cast<double>((v.UniversalTime - kTicksTo1970) / 10000)));
      *out = d;
      return true;
    }
    case WF::PropertyType_TimeSpan: {
      WF::TimeSpan v = {};
      pv->GetTimeSpan(&v);
      *out = Value::Number(static_cast<double>(v.Duration) / 10000.0);
      return true;
    }
    case WF::PropertyType_Guid: {
      GUID v = {};
      pv->GetGuid(&v);
      std::string g = vw_meta::GuidText(v);
      *out = Value::String(g.substr(1, g.size() - 2));
      return true;
    }
    default:
      return false;
  }
}

// --- the page's functions as delegates -----------------------------------------------
// A delegate is IUnknown and Invoke (slot 3), whose parameters its type's
// metadata gives; InvokeThunk takes every register and the stack an Invoke
// can be passed in, and winrt_meta reads the arguments out of them.

class HostDelegate {
 public:
  using Handler = std::function<HRESULT(const std::vector<std::vector<uint8_t>>& args)>;

  static HostDelegate* Make(const Type* type, Handler handler, std::function<void()> gone) {
    const Method* invoke = nullptr;
    for (const Method& m : vw_meta::Methods(type)) {
      if (m.name == "Invoke") invoke = &m;
    }
    if (!invoke) return nullptr;
    auto* d = new HostDelegate;
    d->vtable_ = Vtable();
    d->type_ = type;
    d->invoke_ = invoke;
    d->handler_ = std::move(handler);
    d->gone_ = std::move(gone);
    for (const Param& p : invoke->params) {
      if (p.type->kind == Kind::kArray) {
        d->abi_.push_back(p.by_ref ? vw_meta::AbiPointer() : vw_meta::AbiUInt32());
        d->abi_.push_back(vw_meta::AbiPointer());
      } else {
        d->abi_.push_back(vw_meta::AbiOf(p.type, p.by_ref));
      }
    }
    CoCreateFreeThreadedMarshaler(reinterpret_cast<IUnknown*>(d), &d->ftm_);
    return d;
  }

  IUnknown* AsUnknown() { return reinterpret_cast<IUnknown*>(this); }
  const Method* invoke() const { return invoke_; }

 private:
  static void** Vtable();

  static HRESULT STDMETHODCALLTYPE QueryInterface(HostDelegate* self, REFIID iid, void** out) {
    static const GUID kAgile = {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};
    if (!out) return E_POINTER;
    if (IsEqualGUID(iid, IID_IUnknown) || IsEqualGUID(iid, self->type_->iid) || IsEqualGUID(iid, kAgile)) {
      *out = self;
      AddRef(self);
      return S_OK;
    }
    if (IsEqualGUID(iid, __uuidof(IMarshal)) && self->ftm_) return self->ftm_->QueryInterface(iid, out);
    *out = nullptr;
    return E_NOINTERFACE;
  }
  static ULONG STDMETHODCALLTYPE AddRef(HostDelegate* self) { return InterlockedIncrement(&self->refs_); }
  static ULONG STDMETHODCALLTYPE Release(HostDelegate* self) {
    ULONG n = InterlockedDecrement(&self->refs_);
    if (!n) {
      if (self->gone_) self->gone_();
      if (self->ftm_) self->ftm_->Release();
      delete self;
    }
    return n;
  }

 public:
  HRESULT Invoke(const vw_meta::Frame& frame) {
    std::vector<std::vector<uint8_t>> args;
    vw_meta::ReadArgs(frame, abi_, &args);
    // An array arrives as two: its length, then its items; the handler
    // gets them in one (the length's bytes, then the pointer's).
    std::vector<std::vector<uint8_t>> joined;
    size_t k = 0;
    for (const Param& p : invoke_->params) {
      if (p.type->kind == Kind::kArray && k + 1 < args.size()) {
        std::vector<uint8_t> both = args[k];
        both.resize(8, 0);
        both.insert(both.end(), args[k + 1].begin(), args[k + 1].end());
        joined.push_back(std::move(both));
        k += 2;
      } else if (k < args.size()) {
        joined.push_back(std::move(args[k++]));
      }
    }
    return handler_ ? handler_(joined) : S_OK;
  }

 private:
  HostDelegate() = default;
  void** vtable_ = nullptr;
  LONG refs_ = 1;
  const Type* type_ = nullptr;
  const Method* invoke_ = nullptr;
  std::vector<vw_meta::Abi> abi_;
  Handler handler_;
  std::function<void()> gone_;
  IUnknown* ftm_ = nullptr;
};

#if defined(_M_ARM64)
HRESULT STDMETHODCALLTYPE InvokeThunk(uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3, uint64_t x4, uint64_t x5,
                                      uint64_t x6, uint64_t x7, double d0, double d1, double d2, double d3, double d4,
                                      double d5, double d6, double d7, uint64_t s0, uint64_t s1, uint64_t s2,
                                      uint64_t s3, uint64_t s4, uint64_t s5, uint64_t s6, uint64_t s7, uint64_t s8,
                                      uint64_t s9, uint64_t s10, uint64_t s11, uint64_t s12, uint64_t s13,
                                      uint64_t s14, uint64_t s15, uint64_t s16, uint64_t s17, uint64_t s18,
                                      uint64_t s19, uint64_t s20, uint64_t s21, uint64_t s22, uint64_t s23) {
  vw_meta::Frame frame;
  const uint64_t gpr[8] = {x0, x1, x2, x3, x4, x5, x6, x7};
  const double fpr[8] = {d0, d1, d2, d3, d4, d5, d6, d7};
  const uint64_t stack[24] = {s0,  s1,  s2,  s3,  s4,  s5,  s6,  s7,  s8,  s9,  s10, s11,
                              s12, s13, s14, s15, s16, s17, s18, s19, s20, s21, s22, s23};
  memcpy(frame.gpr, gpr, sizeof(gpr));
  memcpy(frame.fpr, fpr, sizeof(fpr));
  frame.stack = reinterpret_cast<const uint8_t*>(stack);
  return reinterpret_cast<HostDelegate*>(x0)->Invoke(frame);
}
#elif defined(_M_X64)
// Tests on a desktop: the integer registers and the stack (a float among
// the first three arguments is not seen).
HRESULT STDMETHODCALLTYPE InvokeThunk(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t s0, uint64_t s1,
                                      uint64_t s2, uint64_t s3, uint64_t s4, uint64_t s5, uint64_t s6, uint64_t s7,
                                      uint64_t s8, uint64_t s9, uint64_t s10, uint64_t s11) {
  vw_meta::Frame frame;
  const uint64_t gpr[4] = {a0, a1, a2, a3};
  const uint64_t stack[12] = {s0, s1, s2, s3, s4, s5, s6, s7, s8, s9, s10, s11};
  memcpy(frame.gpr, gpr, sizeof(gpr));
  memset(frame.fpr, 0, sizeof(frame.fpr));
  frame.stack = reinterpret_cast<const uint8_t*>(stack);
  return reinterpret_cast<HostDelegate*>(a0)->Invoke(frame);
}
#else
HRESULT STDMETHODCALLTYPE InvokeThunk(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3, double d0, double d1,
                                      double d2, double d3, double d4, double d5, double d6, double d7, uint32_t s0,
                                      uint32_t s1, uint32_t s2, uint32_t s3, uint32_t s4, uint32_t s5, uint32_t s6,
                                      uint32_t s7, uint32_t s8, uint32_t s9, uint32_t s10, uint32_t s11, uint32_t s12,
                                      uint32_t s13, uint32_t s14, uint32_t s15, uint32_t s16, uint32_t s17,
                                      uint32_t s18, uint32_t s19, uint32_t s20, uint32_t s21, uint32_t s22,
                                      uint32_t s23, uint32_t s24, uint32_t s25, uint32_t s26, uint32_t s27,
                                      uint32_t s28, uint32_t s29, uint32_t s30, uint32_t s31, uint32_t s32,
                                      uint32_t s33, uint32_t s34, uint32_t s35, uint32_t s36, uint32_t s37,
                                      uint32_t s38, uint32_t s39, uint32_t s40, uint32_t s41, uint32_t s42,
                                      uint32_t s43, uint32_t s44, uint32_t s45, uint32_t s46, uint32_t s47) {
  vw_meta::Frame frame;
  const uint32_t gpr[4] = {r0, r1, r2, r3};
  const double fpr[8] = {d0, d1, d2, d3, d4, d5, d6, d7};
  const uint32_t stack[48] = {s0,  s1,  s2,  s3,  s4,  s5,  s6,  s7,  s8,  s9,  s10, s11, s12, s13, s14, s15,
                              s16, s17, s18, s19, s20, s21, s22, s23, s24, s25, s26, s27, s28, s29, s30, s31,
                              s32, s33, s34, s35, s36, s37, s38, s39, s40, s41, s42, s43, s44, s45, s46, s47};
  memcpy(frame.gpr, gpr, sizeof(gpr));
  memcpy(frame.fpr, fpr, sizeof(fpr));
  frame.stack = reinterpret_cast<const uint8_t*>(stack);
  return reinterpret_cast<HostDelegate*>(r0)->Invoke(frame);
}
#endif

void** HostDelegate::Vtable() {
  static void* table[4] = {
      reinterpret_cast<void*>(&HostDelegate::QueryInterface),
      reinterpret_cast<void*>(&HostDelegate::AddRef),
      reinterpret_cast<void*>(&HostDelegate::Release),
      reinterpret_cast<void*>(&InvokeThunk),
  };
  return table;
}

void Post(int32_t realm, const Value& message) {
  {
    Srw hold(&g_lock);
    if (!g_realms.count(realm)) return;
  }
  std::string text = vw_json::Write(message);
  if (Logging()) Line("bridge %d <- %s", realm, Clip(text).c_str());
  if (g_post) g_post(realm, text.data(), static_cast<uint32_t>(text.size()));
}

// A delegate's arguments (raw, as Invoke had them) as JSON.
Value DelegateArgs(const Method* invoke, const std::vector<std::vector<uint8_t>>& args, int32_t realm) {
  Value list = Value::Array();
  for (size_t i = 0; i < invoke->params.size() && i < args.size(); ++i) {
    const Param& p = invoke->params[i];
    if (p.out) {
      list.Push(Value());
      continue;
    }
    if (p.type->kind == Kind::kArray) {
      uint32_t count = Get<uint32_t>(args[i].data());
      const uint8_t* items = Get<const uint8_t*>(args[i].data() + 8);
      list.Push(FromArray(p.type->element, count, items, realm, false));
    } else {
      list.Push(FromNative(p.type, args[i].data(), realm, false));
    }
  }
  return list;
}

// A function of the page's, for a delegate parameter.
ComPtr<IUnknown> PageFunction(const Type* type, int32_t realm, double id) {
  HostDelegate* d = nullptr;
  d = HostDelegate::Make(
      type,
      [realm, id, type](const std::vector<std::vector<uint8_t>>& args) -> HRESULT {
        const Method* invoke = nullptr;
        for (const Method& m : vw_meta::Methods(type)) {
          if (m.name == "Invoke") invoke = &m;
        }
        Value message = Value::Object();
        message.Set("k", Value::String("fn"));
        message.Set("f", Value::Number(id));
        message.Set("a", invoke ? DelegateArgs(invoke, args, realm) : Value::Array());
        Post(realm, message);
        return S_OK;
      },
      [realm, id]() {
        Value message = Value::Object();
        message.Set("k", Value::String("fnfree"));
        message.Set("f", Value::Number(id));
        Post(realm, message);
      });
  ComPtr<IUnknown> out;
  if (d) out.Attach(d->AsUnknown());
  return out;
}

// --- collections the page passes as arrays ------------------------------------------
// IIterable<T>, IVectorView<T> and IVector<T> over the array's items (as
// the parameter's element type: strings, objects, 32-bit numbers), with an
// IIterator<T> for First.

class HostVector;

struct ElementOps {
  const Type* type;
  bool Supported() const {
    switch (type->kind) {
      case Kind::kString: case Kind::kObject: case Kind::kInterface: case Kind::kClass: case Kind::kDelegate:
      case Kind::kBool: case Kind::kUInt8: case Kind::kInt16: case Kind::kUInt16: case Kind::kInt32:
      case Kind::kUInt32: case Kind::kEnum: case Kind::kChar16:
        return true;
      default:
        return false;
    }
  }
  bool Pointer() const {
    return type->kind == Kind::kString || type->kind == Kind::kObject || type->kind == Kind::kInterface ||
           type->kind == Kind::kClass || type->kind == Kind::kDelegate;
  }
  uintptr_t Retain(uintptr_t v) const {
    if (type->kind == Kind::kString) {
      HSTRING copy = nullptr;
      WindowsDuplicateString(reinterpret_cast<HSTRING>(v), &copy);
      return reinterpret_cast<uintptr_t>(copy);
    }
    if (Pointer() && v) reinterpret_cast<IUnknown*>(v)->AddRef();
    return v;
  }
  void Drop(uintptr_t v) const {
    if (type->kind == Kind::kString) WindowsDeleteString(reinterpret_cast<HSTRING>(v));
    else if (Pointer() && v) reinterpret_cast<IUnknown*>(v)->Release();
  }
  uintptr_t Trim(uintptr_t v) const {
    if (Pointer()) return v;
    switch (type->size) {
      case 1: return v & 0xFF;
      case 2: return v & 0xFFFF;
      default: return v & 0xFFFFFFFFu;
    }
  }
  void Write(void* out, uintptr_t v) const {
    uintptr_t r = Retain(v);
    memcpy(out, &r, Pointer() ? sizeof(void*) : type->size);
  }
  bool Equal(uintptr_t a, uintptr_t b) const {
    if (type->kind == Kind::kString) {
      INT32 result = 1;
      WindowsCompareStringOrdinal(reinterpret_cast<HSTRING>(a), reinterpret_cast<HSTRING>(b), &result);
      return result == 0;
    }
    return Trim(a) == Trim(b);
  }
};

class HostIterator;

class HostVector {
 public:
  static HostVector* Make(const Type* element) {
    ElementOps ops{element};
    if (!ops.Supported()) return nullptr;
    const Type* iterable = vw_meta::Find("Windows.Foundation.Collections.IIterable`1<" + element->name + ">");
    const Type* view = vw_meta::Find("Windows.Foundation.Collections.IVectorView`1<" + element->name + ">");
    const Type* vector = vw_meta::Find("Windows.Foundation.Collections.IVector`1<" + element->name + ">");
    const Type* iterator = vw_meta::Find("Windows.Foundation.Collections.IIterator`1<" + element->name + ">");
    if (!iterable || !view || !vector || !iterator) return nullptr;
    auto* v = new HostVector;
    v->vt_[0] = IterableTable();
    v->vt_[1] = ViewTable();
    v->vt_[2] = VectorTable();
    v->ops_ = ops;
    v->iids_[0] = iterable->iid;
    v->iids_[1] = view->iid;
    v->iids_[2] = vector->iid;
    v->iterator_ = iterator;
    v->name_ = vector->name;
    CoCreateFreeThreadedMarshaler(v->Identity(), &v->ftm_);
    return v;
  }

  IUnknown* Identity() { return reinterpret_cast<IUnknown*>(&vt_[0]); }
  void* As(int which) { return &vt_[which]; }
  // Takes |v| (already retained).
  void Add(uintptr_t v) {
    Srw hold(&lock_);
    items_.push_back(v);
  }
  const ElementOps& ops() const { return ops_; }
  const Type* iterator() const { return iterator_; }

  bool At(uint32_t index, uintptr_t* out) {
    Srw hold(&lock_);
    if (index >= items_.size()) return false;
    *out = ops_.Retain(items_[index]);
    return true;
  }
  uint32_t Size() {
    Srw hold(&lock_);
    return static_cast<uint32_t>(items_.size());
  }
  ULONG AddRefImpl() { return InterlockedIncrement(&refs_); }
  ULONG ReleaseImpl() {
    ULONG n = InterlockedDecrement(&refs_);
    if (!n) {
      for (uintptr_t v : items_) ops_.Drop(v);
      if (ftm_) ftm_->Release();
      delete this;
    }
    return n;
  }

 private:
  template <int K>
  static HostVector* Self(void* p) {
    return reinterpret_cast<HostVector*>(static_cast<void**>(p) - K);
  }
  template <int K>
  static HRESULT STDMETHODCALLTYPE QI(void* p, REFIID iid, void** out) {
    static const GUID kAgile = {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};
    HostVector* self = Self<K>(p);
    if (!out) return E_POINTER;
    *out = nullptr;
    if (IsEqualGUID(iid, IID_IUnknown) || IsEqualGUID(iid, __uuidof(IInspectable)) || IsEqualGUID(iid, kAgile) ||
        IsEqualGUID(iid, self->iids_[0])) {
      *out = self->As(0);
    } else if (IsEqualGUID(iid, self->iids_[1])) {
      *out = self->As(1);
    } else if (IsEqualGUID(iid, self->iids_[2])) {
      *out = self->As(2);
    } else if (IsEqualGUID(iid, __uuidof(IMarshal)) && self->ftm_) {
      return self->ftm_->QueryInterface(iid, out);
    } else {
      return E_NOINTERFACE;
    }
    self->AddRefImpl();
    return S_OK;
  }
  template <int K>
  static ULONG STDMETHODCALLTYPE AddRefT(void* p) { return Self<K>(p)->AddRefImpl(); }
  template <int K>
  static ULONG STDMETHODCALLTYPE ReleaseT(void* p) { return Self<K>(p)->ReleaseImpl(); }
  template <int K>
  static HRESULT STDMETHODCALLTYPE GetIids(void* p, ULONG* count, IID** iids) {
    HostVector* self = Self<K>(p);
    *iids = static_cast<IID*>(CoTaskMemAlloc(sizeof(IID) * 3));
    if (!*iids) return E_OUTOFMEMORY;
    memcpy(*iids, self->iids_, sizeof(IID) * 3);
    *count = 3;
    return S_OK;
  }
  template <int K>
  static HRESULT STDMETHODCALLTYPE ClassName(void* p, HSTRING* name) {
    std::wstring w = Wide(Self<K>(p)->name_);
    return WindowsCreateString(w.c_str(), static_cast<UINT32>(w.size()), name);
  }
  static HRESULT STDMETHODCALLTYPE Trust(void*, TrustLevel* level) {
    *level = BaseTrust;
    return S_OK;
  }

  // IIterable<T>
  static HRESULT STDMETHODCALLTYPE First(void* p, void** out);
  // IVectorView<T> and IVector<T>
  template <int K>
  static HRESULT STDMETHODCALLTYPE GetAt(void* p, uint32_t index, void* item) {
    HostVector* self = Self<K>(p);
    uintptr_t v = 0;
    if (!self->At(index, &v)) return E_BOUNDS;
    memcpy(item, &v, self->ops_.Pointer() ? sizeof(void*) : self->ops_.type->size);
    return S_OK;
  }
  template <int K>
  static HRESULT STDMETHODCALLTYPE GetSize(void* p, uint32_t* size) {
    *size = Self<K>(p)->Size();
    return S_OK;
  }
  template <int K>
  static HRESULT STDMETHODCALLTYPE IndexOfT(void* p, uintptr_t value, uint32_t* index, boolean* found) {
    HostVector* self = Self<K>(p);
    Srw hold(&self->lock_);
    for (size_t i = 0; i < self->items_.size(); ++i) {
      if (self->ops_.Equal(self->items_[i], value)) {
        *index = static_cast<uint32_t>(i);
        *found = 1;
        return S_OK;
      }
    }
    *index = 0;
    *found = 0;
    return S_OK;
  }
  template <int K>
  static HRESULT STDMETHODCALLTYPE GetMany(void* p, uint32_t start, uint32_t capacity, uint8_t* items,
                                           uint32_t* actual) {
    HostVector* self = Self<K>(p);
    Srw hold(&self->lock_);
    uint32_t size = self->ops_.Pointer() ? sizeof(void*) : self->ops_.type->size;
    uint32_t n = 0;
    for (size_t i = start; i < self->items_.size() && n < capacity; ++i, ++n) {
      self->ops_.Write(items + n * size, self->items_[i]);
    }
    *actual = n;
    return S_OK;
  }
  static HRESULT STDMETHODCALLTYPE GetView(void* p, void** view) {
    HostVector* self = Self<2>(p);
    self->AddRefImpl();
    *view = self->As(1);
    return S_OK;
  }
  static HRESULT STDMETHODCALLTYPE SetAt(void* p, uint32_t index, uintptr_t value) {
    HostVector* self = Self<2>(p);
    Srw hold(&self->lock_);
    if (index >= self->items_.size()) return E_BOUNDS;
    self->ops_.Drop(self->items_[index]);
    self->items_[index] = self->ops_.Retain(self->ops_.Trim(value));
    return S_OK;
  }
  static HRESULT STDMETHODCALLTYPE InsertAt(void* p, uint32_t index, uintptr_t value) {
    HostVector* self = Self<2>(p);
    Srw hold(&self->lock_);
    if (index > self->items_.size()) return E_BOUNDS;
    self->items_.insert(self->items_.begin() + index, self->ops_.Retain(self->ops_.Trim(value)));
    return S_OK;
  }
  static HRESULT STDMETHODCALLTYPE RemoveAt(void* p, uint32_t index) {
    HostVector* self = Self<2>(p);
    Srw hold(&self->lock_);
    if (index >= self->items_.size()) return E_BOUNDS;
    self->ops_.Drop(self->items_[index]);
    self->items_.erase(self->items_.begin() + index);
    return S_OK;
  }
  static HRESULT STDMETHODCALLTYPE Append(void* p, uintptr_t value) {
    HostVector* self = Self<2>(p);
    Srw hold(&self->lock_);
    self->items_.push_back(self->ops_.Retain(self->ops_.Trim(value)));
    return S_OK;
  }
  static HRESULT STDMETHODCALLTYPE RemoveAtEnd(void* p) {
    HostVector* self = Self<2>(p);
    Srw hold(&self->lock_);
    if (self->items_.empty()) return E_BOUNDS;
    self->ops_.Drop(self->items_.back());
    self->items_.pop_back();
    return S_OK;
  }
  static HRESULT STDMETHODCALLTYPE Clear(void* p) {
    HostVector* self = Self<2>(p);
    Srw hold(&self->lock_);
    for (uintptr_t v : self->items_) self->ops_.Drop(v);
    self->items_.clear();
    return S_OK;
  }
  static HRESULT STDMETHODCALLTYPE ReplaceAll(void* p, uint32_t count, const uint8_t* items) {
    HostVector* self = Self<2>(p);
    Srw hold(&self->lock_);
    for (uintptr_t v : self->items_) self->ops_.Drop(v);
    self->items_.clear();
    uint32_t size = self->ops_.Pointer() ? sizeof(void*) : self->ops_.type->size;
    for (uint32_t i = 0; i < count; ++i) {
      uintptr_t v = 0;
      memcpy(&v, items + i * size, size);
      self->items_.push_back(self->ops_.Retain(v));
    }
    return S_OK;
  }

  static void** IterableTable() {
    static void* t[] = {(void*)&QI<0>, (void*)&AddRefT<0>, (void*)&ReleaseT<0>, (void*)&GetIids<0>,
                        (void*)&ClassName<0>, (void*)&Trust, (void*)&First};
    return t;
  }
  static void** ViewTable() {
    static void* t[] = {(void*)&QI<1>, (void*)&AddRefT<1>, (void*)&ReleaseT<1>, (void*)&GetIids<1>,
                        (void*)&ClassName<1>, (void*)&Trust, (void*)&GetAt<1>, (void*)&GetSize<1>,
                        (void*)&IndexOfT<1>, (void*)&GetMany<1>};
    return t;
  }
  static void** VectorTable() {
    static void* t[] = {(void*)&QI<2>,      (void*)&AddRefT<2>,   (void*)&ReleaseT<2>,  (void*)&GetIids<2>,
                        (void*)&ClassName<2>, (void*)&Trust,      (void*)&GetAt<2>,     (void*)&GetSize<2>,
                        (void*)&GetView,     (void*)&IndexOfT<2>, (void*)&SetAt,        (void*)&InsertAt,
                        (void*)&RemoveAt,    (void*)&Append,      (void*)&RemoveAtEnd,  (void*)&Clear,
                        (void*)&GetMany<2>,  (void*)&ReplaceAll};
    return t;
  }

  HostVector() = default;
  void** vt_[3] = {};
  LONG refs_ = 1;
  SRWLOCK lock_ = SRWLOCK_INIT;
  ElementOps ops_{nullptr};
  GUID iids_[3] = {};
  const Type* iterator_ = nullptr;
  std::string name_;
  std::vector<uintptr_t> items_;
  IUnknown* ftm_ = nullptr;
};

class HostIterator {
 public:
  static HostIterator* Make(HostVector* vector) {
    auto* it = new HostIterator;
    it->vt_ = Table();
    it->vector_ = vector;
    vector->AddRefImpl();
    CoCreateFreeThreadedMarshaler(reinterpret_cast<IUnknown*>(it), &it->ftm_);
    return it;
  }

 private:
  static HostIterator* Self(void* p) { return static_cast<HostIterator*>(p); }
  static HRESULT STDMETHODCALLTYPE QI(void* p, REFIID iid, void** out) {
    static const GUID kAgile = {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};
    HostIterator* self = Self(p);
    if (!out) return E_POINTER;
    *out = nullptr;
    if (IsEqualGUID(iid, IID_IUnknown) || IsEqualGUID(iid, __uuidof(IInspectable)) || IsEqualGUID(iid, kAgile) ||
        IsEqualGUID(iid, self->vector_->iterator()->iid)) {
      *out = self;
      AddRef(self);
      return S_OK;
    }
    if (IsEqualGUID(iid, __uuidof(IMarshal)) && self->ftm_) return self->ftm_->QueryInterface(iid, out);
    return E_NOINTERFACE;
  }
  static ULONG STDMETHODCALLTYPE AddRef(void* p) { return InterlockedIncrement(&Self(p)->refs_); }
  static ULONG STDMETHODCALLTYPE Release(void* p) {
    HostIterator* self = Self(p);
    ULONG n = InterlockedDecrement(&self->refs_);
    if (!n) {
      self->vector_->ReleaseImpl();
      if (self->ftm_) self->ftm_->Release();
      delete self;
    }
    return n;
  }
  static HRESULT STDMETHODCALLTYPE GetIids(void* p, ULONG* count, IID** iids) {
    *iids = static_cast<IID*>(CoTaskMemAlloc(sizeof(IID)));
    if (!*iids) return E_OUTOFMEMORY;
    **iids = Self(p)->vector_->iterator()->iid;
    *count = 1;
    return S_OK;
  }
  static HRESULT STDMETHODCALLTYPE ClassName(void* p, HSTRING* name) {
    std::wstring w = Wide(Self(p)->vector_->iterator()->name);
    return WindowsCreateString(w.c_str(), static_cast<UINT32>(w.size()), name);
  }
  static HRESULT STDMETHODCALLTYPE Trust(void*, TrustLevel* level) {
    *level = BaseTrust;
    return S_OK;
  }
  static HRESULT STDMETHODCALLTYPE Current(void* p, void* item) {
    HostIterator* self = Self(p);
    uintptr_t v = 0;
    if (!self->vector_->At(self->index_, &v)) return E_BOUNDS;
    const ElementOps& ops = self->vector_->ops();
    memcpy(item, &v, ops.Pointer() ? sizeof(void*) : ops.type->size);
    return S_OK;
  }
  static HRESULT STDMETHODCALLTYPE HasCurrent(void* p, boolean* has) {
    HostIterator* self = Self(p);
    *has = self->index_ < self->vector_->Size();
    return S_OK;
  }
  static HRESULT STDMETHODCALLTYPE MoveNext(void* p, boolean* has) {
    HostIterator* self = Self(p);
    uint32_t size = self->vector_->Size();
    if (self->index_ < size) ++self->index_;
    *has = self->index_ < size;
    return S_OK;
  }
  static HRESULT STDMETHODCALLTYPE GetMany(void* p, uint32_t capacity, uint8_t* items, uint32_t* actual) {
    HostIterator* self = Self(p);
    const ElementOps& ops = self->vector_->ops();
    uint32_t size = ops.Pointer() ? sizeof(void*) : ops.type->size;
    uint32_t n = 0;
    uintptr_t v = 0;
    while (n < capacity && self->vector_->At(self->index_, &v)) {
      memcpy(items + n * size, &v, size);
      ++n;
      ++self->index_;
    }
    *actual = n;
    return S_OK;
  }
  static void** Table() {
    static void* t[] = {(void*)&QI,      (void*)&AddRef,     (void*)&Release,  (void*)&GetIids, (void*)&ClassName,
                        (void*)&Trust,   (void*)&Current,    (void*)&HasCurrent, (void*)&MoveNext, (void*)&GetMany};
    return t;
  }

  HostIterator() = default;
  void** vt_ = nullptr;
  LONG refs_ = 1;
  HostVector* vector_ = nullptr;
  uint32_t index_ = 0;
  IUnknown* ftm_ = nullptr;
};

HRESULT STDMETHODCALLTYPE HostVector::First(void* p, void** out) {
  HostVector* self = Self<0>(p);
  *out = HostIterator::Make(self);
  return *out ? S_OK : E_OUTOFMEMORY;
}

// A JSON array as a collection interface of |iface|'s (IIterable`1,
// IVectorView`1, IVector`1).
ComPtr<IUnknown> VectorFrom(const Value& array, const Type* iface, int32_t realm, Cleanup* c, std::string* error) {
  ComPtr<IUnknown> out;
  if (iface->args.size() != 1) return out;
  const Type* element = iface->args[0];
  HostVector* vector = HostVector::Make(element);
  if (!vector) {
    *error = "a list of " + element->name + " is not something the bridge can make";
    return out;
  }
  for (const Value& item : array.items()) {
    uint64_t storage[4] = {};
    Cleanup scratch;
    if (!ToNative(item, element, reinterpret_cast<uint8_t*>(storage), realm, &scratch, error)) {
      vector->ReleaseImpl();
      return out;
    }
    uintptr_t raw = 0;
    memcpy(&raw, storage, vector->ops().Pointer() ? sizeof(void*) : element->size);
    vector->Add(vector->ops().Retain(raw));
  }
  int which = iface->def == "Windows.Foundation.Collections.IVector`1"       ? 2
              : iface->def == "Windows.Foundation.Collections.IVectorView`1" ? 1
                                                                            : 0;
  out = reinterpret_cast<IUnknown*>(vector->As(which));
  vector->ReleaseImpl();  // |out| holds it
  return out;
}

// --- JSON to the ABI --------------------------------------------------------------

const Value* Field(const Value& object, const std::string& name) {
  if (const Value* v = object.Find(Camel(name).c_str())) return v;
  return object.Find(name.c_str());
}

bool ToNative(const Value& v, const Type* t, uint8_t* out, int32_t realm, Cleanup* c, std::string* error) {
  switch (t->kind) {
    case Kind::kVoid:
      return true;
    case Kind::kBool:
      Put<uint8_t>(out, v.is_bool() ? v.boolean() : NumberOf(v) != 0);
      return true;
    case Kind::kChar16: {
      std::wstring w = Wide(v.is_string() ? v.string() : std::string());
      Put<uint16_t>(out, w.empty() ? static_cast<uint16_t>(NumberOf(v)) : w[0]);
      return true;
    }
    case Kind::kUInt8: Put<uint8_t>(out, static_cast<uint8_t>(Int64Of(v))); return true;
    case Kind::kInt16: Put<int16_t>(out, static_cast<int16_t>(Int64Of(v))); return true;
    case Kind::kUInt16: Put<uint16_t>(out, static_cast<uint16_t>(Int64Of(v))); return true;
    case Kind::kInt32: Put<int32_t>(out, static_cast<int32_t>(Int64Of(v))); return true;
    case Kind::kUInt32: Put<uint32_t>(out, static_cast<uint32_t>(Int64Of(v))); return true;
    case Kind::kInt64: Put<int64_t>(out, Int64Of(v)); return true;
    case Kind::kUInt64: Put<uint64_t>(out, static_cast<uint64_t>(Int64Of(v))); return true;
    case Kind::kFloat: Put<float>(out, static_cast<float>(NumberOf(v))); return true;
    case Kind::kDouble: Put<double>(out, NumberOf(v)); return true;
    case Kind::kEnum:
      if (t->is_flags) Put<uint32_t>(out, static_cast<uint32_t>(Int64Of(v)));
      else Put<int32_t>(out, static_cast<int32_t>(Int64Of(v)));
      return true;
    case Kind::kString: {
      HSTRING h = nullptr;
      if (!v.is_null()) {
        std::string s = v.is_string() ? v.string() : vw_json::Write(v);
        std::wstring w = Wide(s);
        if (FAILED(WindowsCreateString(w.c_str(), static_cast<UINT32>(w.size()), &h))) return false;
        if (h) c->strings.push_back(h);
      }
      Put<HSTRING>(out, h);
      return true;
    }
    case Kind::kGuid: {
      GUID g = {};
      if (v.is_string() && !vw_meta::ParseGuid(v.string(), &g)) {
        *error = "not a GUID: " + v.string();
        return false;
      }
      memcpy(out, &g, sizeof(g));
      return true;
    }
    case Kind::kStruct: {
      if (t->name == "Windows.Foundation.DateTime") {
        Put<int64_t>(out, static_cast<int64_t>(NumberOf(v) * 10000.0) + kTicksTo1970);
        return true;
      }
      if (t->name == "Windows.Foundation.TimeSpan") {
        Put<int64_t>(out, static_cast<int64_t>(NumberOf(v) * 10000.0));
        return true;
      }
      memset(out, 0, t->size);
      if (!v.is_object()) return true;
      for (const vw_meta::Field& f : t->fields) {
        const Value* fv = Field(v, f.name);
        if (fv && !ToNative(*fv, f.type, out + f.offset, realm, c, error)) return false;
      }
      return true;
    }
    case Kind::kObject:
    case Kind::kInterface:
    case Kind::kClass:
    case Kind::kDelegate: {
      Put<void*>(out, nullptr);
      if (v.is_null()) return true;
      ComPtr<IUnknown> object;
      if (v.is_object() && v.Find("$o")) {
        uint32_t id = static_cast<uint32_t>(v.NumberAt("$o"));
        Srw hold(&g_lock);
        auto it = g_objects.find(id);
        if (it == g_objects.end() || it->second.realm != realm) {
          *error = "an object the page no longer has";
          return false;
        }
        object = it->second.object;
      } else if (t->kind == Kind::kDelegate && v.is_object() && v.Find("$f")) {
        object = PageFunction(t, realm, v.NumberAt("$f"));
        if (!object) {
          *error = "a function for " + t->name + " could not be made";
          return false;
        }
      } else if (t->kind == Kind::kObject) {
        ComPtr<IInspectable> boxed;
        if (v.is_array()) {
          ComPtr<IUnknown> list =
              VectorFrom(v, vw_meta::Find("Windows.Foundation.Collections.IVector`1<Object>"), realm, c, error);
          if (list) list.As(&boxed);
        } else {
          boxed = Box(v, nullptr, c);
        }
        object = boxed;
      } else if (t->def == "Windows.Foundation.IReference`1" && !t->args.empty()) {
        ComPtr<IInspectable> boxed = Box(v, t->args[0], c);
        if (!boxed) {
          *error = "a value for " + t->name + " could not be made";
          return false;
        }
        object = boxed;
      } else if (v.is_array() && (t->def == "Windows.Foundation.Collections.IIterable`1" ||
                                  t->def == "Windows.Foundation.Collections.IVectorView`1" ||
                                  t->def == "Windows.Foundation.Collections.IVector`1")) {
        object = VectorFrom(v, t, realm, c, error);
        if (!object) return false;
      } else if (v.is_string() && t->name == "Windows.Foundation.Uri") {
        ComPtr<WF::IUriRuntimeClassFactory> uris;
        RoGetActivationFactory(Microsoft::WRL::Wrappers::HStringReference(RuntimeClass_Windows_Foundation_Uri).Get(),
                               IID_PPV_ARGS(&uris));
        std::wstring w = Wide(v.string());
        ComPtr<WF::IUriRuntimeClass> uri;
        if (!uris || FAILED(uris->CreateUri(Microsoft::WRL::Wrappers::HStringReference(w.c_str(),
                                                                                       static_cast<UINT32>(w.size()))
                                                  .Get(),
                                              &uri))) {
          *error = "not a URI: " + v.string();
          return false;
        }
        object = uri;
      } else {
        *error = "a " + t->name + " was wanted, the page gave " + Clip(vw_json::Write(v), 80);
        return false;
      }
      if (!object) return true;
      // The parameter's own interface (a class's: its default one).
      GUID iid = __uuidof(IInspectable);
      if (t->kind == Kind::kInterface || t->kind == Kind::kDelegate) iid = t->iid;
      else if (t->kind == Kind::kClass && vw_meta::DefaultInterface(t)) iid = vw_meta::DefaultInterface(t)->iid;
      ComPtr<IUnknown> typed;
      HRESULT hr = object->QueryInterface(iid, reinterpret_cast<void**>(typed.GetAddressOf()));
      if (FAILED(hr)) {
        *error = "the object is not a " + t->name + ": " + HrText(hr);
        return false;
      }
      c->refs.push_back(typed);
      Put<void*>(out, typed.Get());
      return true;
    }
    case Kind::kArray:
      *error = "an array inside a value";
      return false;
  }
  return false;
}

// --- the ABI to JSON ----------------------------------------------------------------

Value FromNative(const Type* t, const uint8_t* p, int32_t realm, bool owned) {
  switch (t->kind) {
    case Kind::kVoid: return Value();
    case Kind::kBool: return Value::Bool(Get<uint8_t>(p) != 0);
    case Kind::kChar16: {
      wchar_t w = Get<wchar_t>(p);
      return Value::String(Utf8(&w, 1));
    }
    case Kind::kUInt8: return Value::Number(Get<uint8_t>(p));
    case Kind::kInt16: return Value::Number(Get<int16_t>(p));
    case Kind::kUInt16: return Value::Number(Get<uint16_t>(p));
    case Kind::kInt32: return Value::Number(Get<int32_t>(p));
    case Kind::kUInt32: return Value::Number(Get<uint32_t>(p));
    case Kind::kInt64: return Value::Number(static_cast<double>(Get<int64_t>(p)));
    case Kind::kUInt64: return Value::Number(static_cast<double>(Get<uint64_t>(p)));
    case Kind::kFloat: return Value::Number(Get<float>(p));
    case Kind::kDouble: return Value::Number(Get<double>(p));
    case Kind::kEnum: return Value::Number(t->is_flags ? static_cast<double>(Get<uint32_t>(p)) : Get<int32_t>(p));
    case Kind::kString: {
      HSTRING h = Get<HSTRING>(p);
      Value v = Value::String(HstringText(h));
      if (owned && h) WindowsDeleteString(h);
      return v;
    }
    case Kind::kGuid: {
      GUID g;
      memcpy(&g, p, sizeof(g));
      std::string text = vw_meta::GuidText(g);
      return Value::String(text.substr(1, text.size() - 2));
    }
    case Kind::kStruct: {
      if (t->name == "Windows.Foundation.DateTime") {
        Value d = Value::Object();
        d.Set("$d", Value::Number(static_cast<double>((Get<int64_t>(p) - kTicksTo1970) / 10000)));
        return d;
      }
      if (t->name == "Windows.Foundation.TimeSpan") return Value::Number(Get<int64_t>(p) / 10000.0);
      if (t->fields.size() == 1 && (t->name == "Windows.Foundation.EventRegistrationToken" ||
                                    t->name == "Windows.Foundation.HResult")) {
        return FromNative(t->fields[0].type, p, realm, owned);
      }
      Value o = Value::Object();
      for (const vw_meta::Field& f : t->fields) o.Set(Camel(f.name), FromNative(f.type, p + f.offset, realm, owned));
      return o;
    }
    case Kind::kObject:
    case Kind::kInterface:
    case Kind::kClass: {
      IUnknown* raw = Get<IUnknown*>(p);
      Value v = Project(realm, raw, t);
      if (owned && raw) raw->Release();
      return v;
    }
    case Kind::kDelegate: {
      IUnknown* raw = Get<IUnknown*>(p);
      if (owned && raw) raw->Release();
      return Value();
    }
    case Kind::kArray:
      return Value();
  }
  return Value();
}

Value FromArray(const Type* element, uint32_t count, const uint8_t* items, int32_t realm, bool owned) {
  Value list = Value::Array();
  uint32_t size = element->size ? element->size : sizeof(void*);
  for (uint32_t i = 0; items && i < count && i < 1000000; ++i) {
    list.Push(FromNative(element, items + i * size, realm, owned));
  }
  if (owned && items) CoTaskMemFree(const_cast<uint8_t*>(items));
  return list;
}

// An object for the page: its entry (one per object and document), the
// reference counted.
Value Project(int32_t realm, IUnknown* raw, const Type* declared) {
  if (!raw) return Value();
  ComPtr<IInspectable> object;
  if (FAILED(raw->QueryInterface(IID_PPV_ARGS(&object)))) return Value();
  if (declared && declared->def == "Windows.Foundation.IReference`1") {
    Value v;
    if (Unbox(object.Get(), &v)) return v;
  }
  if (!declared || declared->kind == Kind::kObject) {
    Value v;
    if (Unbox(object.Get(), &v)) return v;
  }
  ComPtr<IUnknown> identity;
  object.As(&identity);
  const Type* type = RuntimeType(object.Get());
  if (!type && declared && (declared->kind == Kind::kInterface || declared->kind == Kind::kClass)) type = declared;
  if (!type) type = vw_meta::Basic(Kind::kObject);
  uint32_t id = 0;
  {
    Srw hold(&g_lock);
    if (!g_realms.count(realm)) return Value();
    auto key = std::make_pair(realm, identity.Get());
    auto it = g_identities.find(key);
    if (it != g_identities.end()) {
      id = it->second;
      Entry& e = g_objects[id];
      ++e.handed;
      if (e.type->kind == Kind::kObject && type->kind != Kind::kObject) e.type = type;
      type = e.type;
    } else {
      id = g_next_object++;
      Entry& e = g_objects[id];
      e.object = object;
      e.identity = identity.Get();
      e.type = type;
      e.realm = realm;
      e.handed = 1;
      g_identities[key] = id;
    }
  }
  Value v = Value::Object();
  v.Set("$o", Value::Number(id));
  v.Set("$t", Value::String(type->name));
  if (type->kind != Kind::kObject && IndexOf(type)->async) v.Set("$p", Value::Bool(true));
  return v;
}

// --- calls ------------------------------------------------------------------------

struct Outcome {
  Value value;
  HRESULT hr = S_OK;
  std::string error;
};

uint32_t InCount(const Method* m) {
  uint32_t n = 0;
  for (const Param& p : m->params) {
    if (!p.out || (p.type->kind == Kind::kArray && !p.by_ref)) ++n;
  }
  return n;
}

// Calls |member| of |object| with the page's arguments.
Outcome Invoke(int32_t realm, IInspectable* object, const Member& member, const std::vector<Value>& args) {
  Outcome result;
  const Method* m = member.method;
  ComPtr<IUnknown> iface;
  HRESULT hr = object->QueryInterface(member.iface->iid, reinterpret_cast<void**>(iface.GetAddressOf()));
  if (FAILED(hr)) {
    result.hr = hr;
    result.error = "the object has no " + member.iface->name + ": " + HrText(hr);
    return result;
  }
  Cleanup cleanup;
  std::vector<vw_meta::Abi> abi;
  std::vector<const void*> values;
  // Storage for every argument, 8-byte aligned, kept until the call is over.
  std::vector<std::shared_ptr<std::vector<uint64_t>>> storage;
  auto slot = [&storage](size_t bytes) -> uint8_t* {
    storage.push_back(std::make_shared<std::vector<uint64_t>>((bytes + 7) / 8 + 1, 0));
    return reinterpret_cast<uint8_t*>(storage.back()->data());
  };
  struct OutArg {
    const Param* param;
    uint8_t* value;
    uint8_t* count;  // arrays
  };
  std::vector<OutArg> outs;
  size_t next = 0;
  static const Value kNull;
  for (const Param& p : m->params) {
    if (p.type->kind == Kind::kArray) {
      const Type* element = p.type->element;
      uint32_t esize = element->size ? element->size : sizeof(void*);
      if (p.by_ref) {  // receive array
        uint8_t* count = slot(4);
        uint8_t* items = slot(sizeof(void*));
        abi.push_back(vw_meta::AbiPointer());
        abi.push_back(vw_meta::AbiPointer());
        uint8_t** pc = reinterpret_cast<uint8_t**>(slot(sizeof(void*)));
        uint8_t** pi = reinterpret_cast<uint8_t**>(slot(sizeof(void*)));
        *pc = count;
        *pi = items;
        values.push_back(pc);
        values.push_back(pi);
        outs.push_back({&p, items, count});
        continue;
      }
      const Value& a = next < args.size() ? args[next++] : kNull;
      uint32_t n = a.is_array() ? static_cast<uint32_t>(a.items().size())
                                : static_cast<uint32_t>(a.is_number() ? a.number() : 0);
      uint8_t* items = slot(static_cast<size_t>(n) * esize + 8);
      if (!p.out) {  // pass array
        for (uint32_t i = 0; i < n; ++i) {
          if (!ToNative(a.items()[i], element, items + i * esize, realm, &cleanup, &result.error)) {
            result.hr = E_INVALIDARG;
            return result;
          }
        }
      }
      uint32_t* count = reinterpret_cast<uint32_t*>(slot(4));
      *count = n;
      uint8_t** pi = reinterpret_cast<uint8_t**>(slot(sizeof(void*)));
      *pi = items;
      abi.push_back(vw_meta::AbiUInt32());
      abi.push_back(vw_meta::AbiPointer());
      values.push_back(count);
      values.push_back(pi);
      if (p.out) outs.push_back({&p, items, reinterpret_cast<uint8_t*>(count)});  // fill array
      continue;
    }
    if (p.out) {
      uint8_t* value = slot(p.type->size ? p.type->size : sizeof(void*));
      uint8_t** pv = reinterpret_cast<uint8_t**>(slot(sizeof(void*)));
      *pv = value;
      abi.push_back(vw_meta::AbiPointer());
      values.push_back(pv);
      outs.push_back({&p, value, nullptr});
      continue;
    }
    const Value& a = next < args.size() ? args[next++] : kNull;
    uint8_t* value = slot(p.type->size ? p.type->size : sizeof(void*));
    if (!ToNative(a, p.type, value, realm, &cleanup, &result.error)) {
      result.hr = E_INVALIDARG;
      if (result.error.empty()) result.error = "argument " + p.name + " could not be converted";
      return result;
    }
    abi.push_back(vw_meta::AbiOf(p.type, p.by_ref));
    if (p.by_ref) {
      uint8_t** pv = reinterpret_cast<uint8_t**>(slot(sizeof(void*)));
      *pv = value;
      values.push_back(pv);
    } else {
      values.push_back(value);
    }
  }
  hr = vw_meta::Call(iface.Get(), m->slot, abi, values);
  result.hr = hr;
  if (FAILED(hr)) {
    result.error = member.iface->name + "." + m->name + ": " + HrText(hr);
    return result;
  }
  std::vector<std::pair<std::string, Value>> got;
  for (const OutArg& o : outs) {
    Value v;
    if (o.param->type->kind == Kind::kArray) {
      uint32_t count = Get<uint32_t>(o.count);
      if (o.param->by_ref) {
        v = FromArray(o.param->type->element, count, Get<const uint8_t*>(o.value), realm, true);
      } else {
        // A fill array: the callee wrote into ours (strings and objects in
        // it are the caller's to free).
        Value list = Value::Array();
        uint32_t esize = o.param->type->element->size ? o.param->type->element->size : sizeof(void*);
        for (uint32_t i = 0; i < count; ++i) {
          list.Push(FromNative(o.param->type->element, o.value + i * esize, realm, true));
        }
        v = list;
      }
    } else {
      v = FromNative(o.param->type, o.value, realm, true);
    }
    bool is_return = m->returns && o.param == &m->params.back();
    got.emplace_back(is_return ? "returnValue" : Camel(o.param->name), std::move(v));
  }
  if (got.size() == 1) {
    result.value = std::move(got[0].second);
  } else if (got.size() > 1) {
    result.value = Value::Object();
    for (auto& g : got) result.value.Set(g.first, std::move(g.second));
  }
  return result;
}

// --- asynchronous operations and events --------------------------------------------------

const int32_t kCompleted = 1, kCanceled = 2;

void Complete(int32_t realm, uint32_t id, ComPtr<IInspectable> op, const Type* type, int32_t status) {
  const TypeIndex* index = IndexOf(type);
  Value message = Value::Object();
  message.Set("k", Value::String("done"));
  message.Set("o", Value::Number(id));
  if (status == kCompleted) {
    auto it = index->abi.find("GetResults");
    Outcome out;
    if (it != index->abi.end()) out = Invoke(realm, op.Get(), it->second, {});
    if (FAILED(out.hr)) {
      message.Set("ok", Value::Bool(false));
      message.Set("e", Value::String(out.error));
      message.Set("h", Value::Number(static_cast<double>(out.hr)));
    } else {
      message.Set("ok", Value::Bool(true));
      message.Set("v", std::move(out.value));
    }
  } else {
    HRESULT error = status == kCanceled ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : E_FAIL;
    if (status != kCanceled) {
      ComPtr<WF::IAsyncInfo> info;
      if (SUCCEEDED(op.As(&info))) info->get_ErrorCode(&error);
    }
    message.Set("ok", Value::Bool(false));
    message.Set("e", Value::String(status == kCanceled ? std::string("Canceled") : HrText(error)));
    message.Set("h", Value::Number(static_cast<double>(error)));
  }
  Post(realm, message);
}

Outcome Await(int32_t realm, uint32_t id) {
  Outcome result;
  ComPtr<IInspectable> op;
  const Type* type = nullptr;
  {
    Srw hold(&g_lock);
    auto it = g_objects.find(id);
    if (it == g_objects.end() || it->second.realm != realm) {
      result.hr = E_INVALIDARG;
      result.error = "no such operation";
      return result;
    }
    op = it->second.object;
    type = it->second.type;
  }
  const TypeIndex* index = IndexOf(type);
  auto completed = index->abi.find("put_Completed");
  if (completed == index->abi.end() || completed->second.method->params.empty()) {
    result.hr = E_NOINTERFACE;
    result.error = type->name + " is not an asynchronous operation";
    return result;
  }
  auto progress = index->abi.find("put_Progress");
  if (progress != index->abi.end() && !progress->second.method->params.empty()) {
    const Type* handler_type = progress->second.method->params[0].type;
    HostDelegate* d = HostDelegate::Make(
        handler_type,
        [realm, id, handler_type](const std::vector<std::vector<uint8_t>>& args) -> HRESULT {
          const Method* invoke = nullptr;
          for (const Method& m : vw_meta::Methods(handler_type)) {
            if (m.name == "Invoke") invoke = &m;
          }
          if (!invoke || invoke->params.size() < 2 || args.size() < 2) return S_OK;
          Value message = Value::Object();
          message.Set("k", Value::String("progress"));
          message.Set("o", Value::Number(id));
          message.Set("v", FromNative(invoke->params[1].type, args[1].data(), realm, false));
          Post(realm, message);
          return S_OK;
        },
        nullptr);
    if (d) {
      ComPtr<IUnknown> handler;
      handler.Attach(d->AsUnknown());
      ComPtr<IUnknown> iface;
      if (SUCCEEDED(op->QueryInterface(progress->second.iface->iid, reinterpret_cast<void**>(iface.GetAddressOf())))) {
        IUnknown* p = handler.Get();
        vw_meta::Call(iface.Get(), progress->second.method->slot, {vw_meta::AbiPointer()}, {&p});
      }
    }
  }
  const Type* handler_type = completed->second.method->params[0].type;
  // The operation comes with the call (its first argument): the handler
  // holds no reference to it, which would make a cycle with the operation's
  // own to the handler.
  HostDelegate* d = HostDelegate::Make(
      handler_type,
      [realm, id, type](const std::vector<std::vector<uint8_t>>& args) -> HRESULT {
        if (args.size() < 2) return S_OK;
        IUnknown* raw = Get<IUnknown*>(args[0].data());
        ComPtr<IInspectable> op;
        if (!raw || FAILED(raw->QueryInterface(IID_PPV_ARGS(&op)))) return S_OK;
        Complete(realm, id, op, type, Get<int32_t>(args[1].data()));
        return S_OK;
      },
      nullptr);
  if (!d) {
    result.hr = E_FAIL;
    result.error = "no completion handler for " + handler_type->name;
    return result;
  }
  ComPtr<IUnknown> handler;
  handler.Attach(d->AsUnknown());
  ComPtr<IUnknown> iface;
  HRESULT hr = op->QueryInterface(completed->second.iface->iid, reinterpret_cast<void**>(iface.GetAddressOf()));
  if (SUCCEEDED(hr)) {
    IUnknown* p = handler.Get();
    hr = vw_meta::Call(iface.Get(), completed->second.method->slot, {vw_meta::AbiPointer()}, {&p});
  }
  if (FAILED(hr)) {
    result.hr = hr;
    result.error = "put_Completed: " + HrText(hr);
  }
  return result;
}

void Unlisten(EventHook& hook, IInspectable* object) {
  if (!hook.remove || !hook.iface) return;
  ComPtr<IUnknown> iface;
  if (SUCCEEDED(object->QueryInterface(hook.iface->iid, reinterpret_cast<void**>(iface.GetAddressOf())))) {
    vw_meta::Abi token = vw_meta::AbiOf(hook.remove->params.empty() ? nullptr : hook.remove->params[0].type, false);
    vw_meta::Call(iface.Get(), hook.remove->slot, {token}, {&hook.token});
  }
  hook.delegate.Reset();
}

Outcome Listen(int32_t realm, uint32_t id, const std::string& name, bool on) {
  Outcome result;
  ComPtr<IInspectable> object;
  const Type* type = nullptr;
  EventHook old;
  bool had = false;
  {
    Srw hold(&g_lock);
    auto it = g_objects.find(id);
    if (it == g_objects.end() || it->second.realm != realm) {
      result.hr = E_INVALIDARG;
      result.error = "no such object";
      return result;
    }
    object = it->second.object;
    type = it->second.type;
    auto hook = it->second.events.find(name);
    if (on && hook != it->second.events.end()) return result;
    if (!on && hook != it->second.events.end()) {
      old = hook->second;
      had = true;
      it->second.events.erase(hook);
    }
  }
  if (!on) {
    if (had) Unlisten(old, object.Get());
    return result;
  }
  const TypeIndex* index = IndexOf(type);
  auto ev = index->events.find(name);
  if (ev == index->events.end() || !ev->second.first.method || ev->second.first.method->params.empty()) {
    result.hr = E_INVALIDARG;
    result.error = type->name + " has no event " + name;
    return result;
  }
  const Member add = ev->second.first;
  const Type* handler_type = add.method->params[0].type;
  HostDelegate* d = HostDelegate::Make(
      handler_type,
      [realm, id, name, handler_type](const std::vector<std::vector<uint8_t>>& args) -> HRESULT {
        const Method* invoke = nullptr;
        for (const Method& m : vw_meta::Methods(handler_type)) {
          if (m.name == "Invoke") invoke = &m;
        }
        Value message = Value::Object();
        message.Set("k", Value::String("event"));
        message.Set("o", Value::Number(id));
        message.Set("n", Value::String(name));
        message.Set("a", invoke ? DelegateArgs(invoke, args, realm) : Value::Array());
        Post(realm, message);
        return S_OK;
      },
      nullptr);
  if (!d) {
    result.hr = E_FAIL;
    result.error = "no handler for " + handler_type->name;
    return result;
  }
  ComPtr<IUnknown> handler;
  handler.Attach(d->AsUnknown());
  ComPtr<IUnknown> iface;
  HRESULT hr = object->QueryInterface(add.iface->iid, reinterpret_cast<void**>(iface.GetAddressOf()));
  int64_t token = 0;
  if (SUCCEEDED(hr)) {
    IUnknown* p = handler.Get();
    int64_t* pt = &token;
    hr = vw_meta::Call(iface.Get(), add.method->slot, {vw_meta::AbiPointer(), vw_meta::AbiPointer()}, {&p, &pt});
  }
  if (FAILED(hr)) {
    result.hr = hr;
    result.error = "add_" + name + ": " + HrText(hr);
    return result;
  }
  Srw hold(&g_lock);
  auto it = g_objects.find(id);
  if (it == g_objects.end()) return result;
  EventHook& hook = it->second.events[name];
  hook.token = token;
  hook.delegate = handler;
  hook.iface = ev->second.second.iface;
  hook.remove = ev->second.second.method;
  return result;
}

// Drops an entry (g_lock held); its events are let go of after the lock.
void Drop(std::map<uint32_t, Entry>::iterator it, std::vector<std::pair<ComPtr<IInspectable>, EventHook>>* hooks) {
  for (auto& h : it->second.events) hooks->push_back({it->second.object, h.second});
  g_identities.erase(std::make_pair(it->second.realm, it->second.identity));
  g_objects.erase(it);
}

// --- requests ---------------------------------------------------------------------

Outcome Handle(int32_t realm, const Value& request) {
  Outcome result;
  const std::string op = request.StringAt("op");
  if (op == "globals") {
    std::vector<Allowed> allowed;
    {
      Srw hold(&g_lock);
      allowed = g_allowed;
    }
    result.value = Value::Array();
    for (const Allowed& a : allowed) {
      Value item = Value::Object();
      item.Set("n", Value::String(a.name));
      item.Set("v", Project(realm, a.object.Get(), nullptr));
      result.value.Push(std::move(item));
    }
    return result;
  }
  if (op == "type") {
    const Type* type = vw_meta::Find(request.StringAt("t"));
    if (!type || (type->kind != Kind::kClass && type->kind != Kind::kInterface)) {
      Value d = Value::Object();
      d.Set("n", Value::String(request.StringAt("t")));
      d.Set("m", Value::Array());
      d.Set("p", Value::Array());
      d.Set("e", Value::Array());
      result.value = d;
      return result;
    }
    vw_json::Parse(IndexOf(type)->description.data(), IndexOf(type)->description.size(), &result.value);
    return result;
  }
  const uint32_t id = static_cast<uint32_t>(request.NumberAt("o"));
  if (op == "release") {
    std::vector<std::pair<ComPtr<IInspectable>, EventHook>> hooks;
    {
      Srw hold(&g_lock);
      auto it = g_objects.find(id);
      if (it != g_objects.end() && it->second.realm == realm) {
        uint32_t n = static_cast<uint32_t>(request.NumberAt("n", 1));
        it->second.handed = it->second.handed > n ? it->second.handed - n : 0;
        if (!it->second.handed) Drop(it, &hooks);
      }
    }
    for (auto& h : hooks) Unlisten(h.second, h.first.Get());
    return result;
  }
  if (op == "await") return Await(realm, id);
  if (op == "listen") {
    const Value* on = request.Find("on");
    return Listen(realm, id, request.StringAt("n"), on && on->is_bool() && on->boolean());
  }
  ComPtr<IInspectable> object;
  const Type* type = nullptr;
  {
    Srw hold(&g_lock);
    auto it = g_objects.find(id);
    if (it == g_objects.end() || it->second.realm != realm) {
      result.hr = E_INVALIDARG;
      result.error = "an object the page no longer has";
      return result;
    }
    object = it->second.object;
    type = it->second.type;
  }
  if (op == "cancel") {
    ComPtr<WF::IAsyncInfo> info;
    if (SUCCEEDED(object.As(&info))) info->Cancel();
    return result;
  }
  if (type->kind == Kind::kObject) {
    result.hr = E_NOTIMPL;
    result.error = "an object whose type the metadata does not have";
    return result;
  }
  const TypeIndex* index = IndexOf(type);
  const std::string name = request.StringAt("n");
  if (op == "get") {
    auto it = index->getters.find(name);
    if (it == index->getters.end()) {
      result.hr = E_INVALIDARG;
      result.error = type->name + " has no property " + name;
      return result;
    }
    return Invoke(realm, object.Get(), it->second, {});
  }
  if (op == "set") {
    auto it = index->setters.find(name);
    if (it == index->setters.end()) {
      result.hr = E_INVALIDARG;
      result.error = type->name + "." + name + " cannot be set";
      return result;
    }
    const Value* v = request.Find("v");
    return Invoke(realm, object.Get(), it->second, {v ? *v : Value()});
  }
  if (op == "call") {
    auto it = index->methods.find(name);
    if (it == index->methods.end()) {
      result.hr = E_INVALIDARG;
      result.error = type->name + " has no method " + name;
      return result;
    }
    std::vector<Value> args;
    if (const Value* a = request.Find("a")) {
      if (a->is_array()) args = a->items();
    }
    // An overload by the number of arguments; the default one among equals.
    const Member* chosen = nullptr;
    for (const Member& m : it->second) {
      if (InCount(m.method) != args.size()) continue;
      if (!chosen || m.method->default_overload) chosen = &m;
    }
    if (!chosen) {
      // None takes exactly that many: the one with the fewest more.
      for (const Member& m : it->second) {
        if (InCount(m.method) >= args.size() && (!chosen || InCount(m.method) < InCount(chosen->method))) {
          chosen = &m;
        }
      }
    }
    if (!chosen) chosen = &it->second.front();
    return Invoke(realm, object.Get(), *chosen, args);
  }
  result.hr = E_INVALIDARG;
  result.error = "unknown request " + op;
  return result;
}

thread_local bool t_initialized = false;

}  // namespace

void SetPost(void (*post)(int32_t, const char*, uint32_t)) { g_post = post; }

void AddObject(const std::wstring& wname, IInspectable* object) {
  std::string name = Utf8(wname.c_str(), static_cast<int>(wname.size()));
  HSTRING cls = nullptr;
  std::string class_name;
  if (object && SUCCEEDED(object->GetRuntimeClassName(&cls))) {
    class_name = HstringText(cls);
    WindowsDeleteString(cls);
  }
  Line("bridge: AddWebAllowedObject %s = %s", name.c_str(), class_name.c_str());
  Srw hold(&g_lock);
  for (Allowed& a : g_allowed) {
    if (a.name == name) {
      a.object = object;
      return;
    }
  }
  g_allowed.push_back({name, object});
}

void SetHtmlHost(bool html) { g_html_host = html; }

void Call(int32_t realm, const char* request, uint32_t size,
          void (*answer)(void* context, const char* text, uint32_t size), void* context) {
  if (!t_initialized) {
    t_initialized = true;
    RoInitialize(RO_INIT_MULTITHREADED);  // RPC_E_CHANGED_MODE leaves the thread as it is
  }
  Value req;
  std::string text(request ? request : "", size);
  if (!vw_json::Parse(text.data(), text.size(), &req) || !req.is_object()) {
    if (answer) answer(context, "{\"e\":\"not JSON\",\"h\":-2147024809}", 34);
    return;
  }
  const std::string op = req.StringAt("op");
  if (op == "start") {
    std::string url = req.StringAt("url");
    bool any;
    {
      Srw hold(&g_lock);
      any = !g_allowed.empty();
    }
    const bool extras = g_html_host || Lower(url).rfind("ms-local-stream:", 0) == 0;
    // Without objects the page has nobody to talk to: a function that listens
    // to nothing, and no realm to keep.
    auto only_extras = [&]() {
      if (!extras || !answer) return;
      const std::string script = std::string(Extras()) + "(function(){return function(){};})";
      answer(context, script.data(), static_cast<uint32_t>(script.size()));
    };
    if (!any) return only_extras();
    if (!MayHaveObjects(url)) {
      Line("bridge %d: %s does not get the app's objects (not the app's content)", realm, Clip(url.substr(0, url.find_first_of("?#")), 200).c_str());
      return only_extras();
    }
    {
      Srw hold(&g_lock);
      g_realms.insert(realm);
    }
    Line("bridge %d: %s gets the app's objects", realm, Clip(url.substr(0, url.find_first_of("?#")), 200).c_str());
    const std::string script = extras ? std::string(Extras()) + Script() : Script();
    if (answer) answer(context, script.data(), static_cast<uint32_t>(script.size()));
    return;
  }
  if (op == "end") {
    std::vector<std::pair<ComPtr<IInspectable>, EventHook>> hooks;
    size_t dropped = 0;
    {
      Srw hold(&g_lock);
      if (!g_realms.erase(realm)) return;
      for (auto it = g_objects.begin(); it != g_objects.end();) {
        auto next = std::next(it);
        if (it->second.realm == realm) {
          Drop(it, &hooks);
          ++dropped;
        }
        it = next;
      }
    }
    for (auto& h : hooks) Unlisten(h.second, h.first.Get());
    Line("bridge %d: the document is gone, %u object(s) let go", realm, static_cast<unsigned>(dropped));
    return;
  }
  {
    Srw hold(&g_lock);
    if (!g_realms.count(realm)) {
      if (answer) answer(context, "{\"e\":\"the document is gone\",\"h\":-2147483618}", 46);
      return;
    }
  }
  const bool log = op != "release" && Logging();
  if (log) Line("bridge %d -> %s", realm, Clip(text).c_str());
  Outcome out = Handle(realm, req);
  Value reply = Value::Object();
  if (FAILED(out.hr)) {
    reply.Set("e", Value::String(out.error.empty() ? HrText(out.hr) : out.error));
    reply.Set("h", Value::Number(static_cast<double>(out.hr)));
  } else {
    reply.Set("v", std::move(out.value));
  }
  std::string written = vw_json::Write(reply);
  if (log || FAILED(out.hr)) Line("bridge %d    = %s", realm, Clip(written).c_str());
  if (answer) answer(context, written.data(), static_cast<uint32_t>(written.size()));
}

}  // namespace vw_bridge
