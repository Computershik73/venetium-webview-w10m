// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).

#include "winrt_meta.h"

#include <roapi.h>
#include <winstring.h>

#include <stdio.h>
#include <string.h>

#include <map>
#include <memory>

namespace vw_meta {
namespace {

// --- the metadata reader ------------------------------------------------------
// RoGetMetaDataFile hands out an IMetaDataImport2 (cor.h, which the Windows
// 10 SDK no longer has): its first 65 slots are IMetaDataImport's, of which
// these are called; the others only keep their places.

typedef ULONG32 mdToken;
typedef void* HCORENUM;

#define VW_UNUSED(n) virtual void STDMETHODCALLTYPE Unused##n() = 0;
struct IMetaDataImportVw : public IUnknown {
  virtual void STDMETHODCALLTYPE CloseEnum(HCORENUM e) = 0;  // 3
  VW_UNUSED(4) VW_UNUSED(5) VW_UNUSED(6)
  virtual HRESULT STDMETHODCALLTYPE EnumInterfaceImpls(HCORENUM* e, mdToken td, mdToken* impls, ULONG max,
                                                       ULONG* count) = 0;  // 7
  VW_UNUSED(8) VW_UNUSED(9) VW_UNUSED(10) VW_UNUSED(11)
  virtual HRESULT STDMETHODCALLTYPE GetTypeDefProps(mdToken td, LPWSTR name, ULONG size, ULONG* length, DWORD* flags,
                                                    mdToken* extends) = 0;  // 12
  virtual HRESULT STDMETHODCALLTYPE GetInterfaceImplProps(mdToken impl, mdToken* type, mdToken* iface) = 0;  // 13
  virtual HRESULT STDMETHODCALLTYPE GetTypeRefProps(mdToken tr, mdToken* scope, LPWSTR name, ULONG size,
                                                    ULONG* length) = 0;  // 14
  VW_UNUSED(15) VW_UNUSED(16) VW_UNUSED(17)
  virtual HRESULT STDMETHODCALLTYPE EnumMethods(HCORENUM* e, mdToken td, mdToken* methods, ULONG max,
                                                ULONG* count) = 0;  // 18
  VW_UNUSED(19)
  virtual HRESULT STDMETHODCALLTYPE EnumFields(HCORENUM* e, mdToken td, mdToken* fields, ULONG max,
                                               ULONG* count) = 0;  // 20
  VW_UNUSED(21)
  virtual HRESULT STDMETHODCALLTYPE EnumParams(HCORENUM* e, mdToken method, mdToken* params, ULONG max,
                                               ULONG* count) = 0;  // 22
  VW_UNUSED(23) VW_UNUSED(24) VW_UNUSED(25) VW_UNUSED(26) VW_UNUSED(27) VW_UNUSED(28) VW_UNUSED(29)
  virtual HRESULT STDMETHODCALLTYPE GetMethodProps(mdToken method, mdToken* type, LPWSTR name, ULONG size,
                                                   ULONG* length, DWORD* attr, const uint8_t** sig, ULONG* sig_size,
                                                   ULONG* rva, DWORD* impl) = 0;  // 30
  VW_UNUSED(31) VW_UNUSED(32) VW_UNUSED(33) VW_UNUSED(34) VW_UNUSED(35) VW_UNUSED(36) VW_UNUSED(37)
  VW_UNUSED(38) VW_UNUSED(39) VW_UNUSED(40) VW_UNUSED(41) VW_UNUSED(42) VW_UNUSED(43)
  virtual HRESULT STDMETHODCALLTYPE GetTypeSpecFromToken(mdToken spec, const uint8_t** sig,
                                                         ULONG* sig_size) = 0;  // 44
  VW_UNUSED(45) VW_UNUSED(46) VW_UNUSED(47) VW_UNUSED(48) VW_UNUSED(49) VW_UNUSED(50) VW_UNUSED(51)
  VW_UNUSED(52) VW_UNUSED(53) VW_UNUSED(54) VW_UNUSED(55) VW_UNUSED(56)
  virtual HRESULT STDMETHODCALLTYPE GetFieldProps(mdToken field, mdToken* type, LPWSTR name, ULONG size,
                                                  ULONG* length, DWORD* attr, const uint8_t** sig, ULONG* sig_size,
                                                  DWORD* value_type, const void** value,
                                                  ULONG* value_size) = 0;  // 57
  VW_UNUSED(58)
  virtual HRESULT STDMETHODCALLTYPE GetParamProps(mdToken param, mdToken* method, ULONG* sequence, LPWSTR name,
                                                  ULONG size, ULONG* length, DWORD* attr, DWORD* value_type,
                                                  const void** value, ULONG* value_size) = 0;  // 59
  virtual HRESULT STDMETHODCALLTYPE GetCustomAttributeByName(mdToken owner, LPCWSTR name, const void** data,
                                                             ULONG* size) = 0;  // 60
};
#undef VW_UNUSED

using GetMetaDataFileFn = HRESULT(WINAPI*)(HSTRING name, IUnknown* dispenser, HSTRING* path, IUnknown** import,
                                           mdToken* token);

GetMetaDataFileFn MetaDataFile() {
  static GetMetaDataFileFn fn = []() -> GetMetaDataFileFn {
    HMODULE module = LoadLibraryExW(L"api-ms-win-ro-typeresolution-l1-1-0.dll", nullptr, 0);
    if (!module) module = LoadLibraryExW(L"wintypes.dll", nullptr, 0);
    return module ? reinterpret_cast<GetMetaDataFileFn>(GetProcAddress(module, "RoGetMetaDataFile")) : nullptr;
  }();
  return fn;
}

constexpr DWORD kTdInterface = 0x20;
constexpr DWORD kFdStatic = 0x10;
constexpr DWORD kPdOut = 0x2;

// A type definition in a .winmd: where it is and what it is.
enum class DefKind { kInterface, kClass, kStruct, kEnum, kDelegate, kOther };
struct Def {
  std::string name;
  IMetaDataImportVw* scope = nullptr;  // kept for the process
  mdToken token = 0;
  DefKind kind = DefKind::kOther;
  GUID guid = {};
  bool has_guid = false;
  std::string base;  // a class's base class, if not System.Object
  mdToken base_token = 0;
};

CRITICAL_SECTION* Lock() {
  static CRITICAL_SECTION* lock = []() {
    auto* cs = new CRITICAL_SECTION;
    InitializeCriticalSectionEx(cs, 0, 0);
    return cs;
  }();
  return lock;
}
struct Hold {
  Hold() { EnterCriticalSection(Lock()); }
  ~Hold() { LeaveCriticalSection(Lock()); }
};

std::map<std::string, Def*>& Defs() {
  static auto* defs = new std::map<std::string, Def*>();
  return *defs;
}
std::map<std::string, Type*>& Types() {
  static auto* types = new std::map<std::string, Type*>();
  return *types;
}
std::string& Error() {
  static auto* error = new std::string();
  return *error;
}

std::string Narrow(const wchar_t* w, int n = -1) {
  if (!w) return std::string();
  int size = WideCharToMultiByte(CP_UTF8, 0, w, n, nullptr, 0, nullptr, nullptr);
  if (size <= 0) return std::string();
  std::string out(size, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, n, &out[0], size, nullptr, nullptr);
  if (n < 0 && !out.empty()) out.pop_back();
  return out;
}
std::wstring Widen(const std::string& s) {
  if (s.empty()) return std::wstring();
  int size = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring out(size, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &out[0], size);
  return out;
}

std::string TypeDefName(IMetaDataImportVw* scope, mdToken token, DWORD* flags, mdToken* extends) {
  wchar_t name[1024] = {};
  ULONG length = 0;
  DWORD f = 0;
  mdToken e = 0;
  if (FAILED(scope->GetTypeDefProps(token, name, 1024, &length, &f, &e))) return std::string();
  if (flags) *flags = f;
  if (extends) *extends = e;
  return Narrow(name);
}

std::string TypeRefName(IMetaDataImportVw* scope, mdToken token) {
  wchar_t name[1024] = {};
  ULONG length = 0;
  mdToken resolution = 0;
  if (FAILED(scope->GetTypeRefProps(token, &resolution, name, 1024, &length))) return std::string();
  return Narrow(name);
}

std::string TokenName(IMetaDataImportVw* scope, mdToken token) {
  switch (token >> 24) {
    case 0x02: return TypeDefName(scope, token, nullptr, nullptr);
    case 0x01: return TypeRefName(scope, token);
    default: return std::string();
  }
}

bool ReadGuidAttribute(IMetaDataImportVw* scope, mdToken token, GUID* guid) {
  const void* data = nullptr;
  ULONG size = 0;
  if (scope->GetCustomAttributeByName(token, L"Windows.Foundation.Metadata.GuidAttribute", &data, &size) != S_OK ||
      size < 18) {
    return false;
  }
  memcpy(guid, static_cast<const uint8_t*>(data) + 2, 16);
  return true;
}

bool HasAttribute(IMetaDataImportVw* scope, mdToken token, const wchar_t* name) {
  const void* data = nullptr;
  ULONG size = 0;
  return scope->GetCustomAttributeByName(token, name, &data, &size) == S_OK;
}

Def* MakeDef(const std::string& name, IMetaDataImportVw* scope, mdToken token) {
  auto it = Defs().find(name);
  if (it != Defs().end()) return it->second;
  DWORD flags = 0;
  mdToken extends = 0;
  if (TypeDefName(scope, token, &flags, &extends).empty()) return nullptr;
  Def* def = new Def;
  def->name = name;
  def->scope = scope;
  scope->AddRef();
  def->token = token;
  std::string base = extends ? TokenName(scope, extends) : std::string();
  if (flags & kTdInterface) def->kind = DefKind::kInterface;
  else if (base == "System.Enum") def->kind = DefKind::kEnum;
  else if (base == "System.ValueType") def->kind = DefKind::kStruct;
  else if (base == "System.MulticastDelegate") def->kind = DefKind::kDelegate;
  else if (base == "System.Attribute") def->kind = DefKind::kOther;
  else def->kind = DefKind::kClass;
  if (def->kind == DefKind::kClass && !base.empty() && base != "System.Object") {
    def->base = base;
    def->base_token = extends;
  }
  def->has_guid = ReadGuidAttribute(scope, token, &def->guid);
  Defs()[name] = def;
  return def;
}

// A definition by name: from the scope that refers to it when it is there
// (a package's private interfaces are not found by name), else wherever
// RoGetMetaDataFile finds it.
Def* FindDef(const std::string& name, IMetaDataImportVw* scope = nullptr, mdToken token = 0) {
  auto it = Defs().find(name);
  if (it != Defs().end()) return it->second;
  if (scope && (token >> 24) == 0x02) return MakeDef(name, scope, token);
  GetMetaDataFileFn fn = MetaDataFile();
  if (!fn) {
    Error() = "RoGetMetaDataFile is missing";
    return nullptr;
  }
  std::wstring wide = Widen(name);
  HSTRING hname = nullptr;
  if (FAILED(WindowsCreateString(wide.c_str(), static_cast<UINT32>(wide.size()), &hname))) return nullptr;
  IUnknown* import = nullptr;
  mdToken td = 0;
  HRESULT hr = fn(hname, nullptr, nullptr, &import, &td);
  WindowsDeleteString(hname);
  if (FAILED(hr) || !import) {
    char text[64];
    snprintf(text, sizeof(text), " (0x%08lx)", hr);
    Error() = "no metadata for " + name + text;
    return nullptr;
  }
  Def* def = MakeDef(name, static_cast<IMetaDataImportVw*>(import), td);
  import->Release();
  return def;
}

// --- SHA-1 and the IIDs of generic instances ------------------------------------

struct Sha1 {
  uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
  uint8_t block[64];
  size_t used = 0;
  uint64_t total = 0;

  static uint32_t Rol(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }
  void Compress() {
    uint32_t w[80];
    for (int i = 0; i < 16; ++i) {
      w[i] = (uint32_t(block[i * 4]) << 24) | (uint32_t(block[i * 4 + 1]) << 16) | (uint32_t(block[i * 4 + 2]) << 8) |
             block[i * 4 + 3];
    }
    for (int i = 16; i < 80; ++i) w[i] = Rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; ++i) {
      uint32_t f, k;
      if (i < 20) {
        f = (b & c) | (~b & d);
        k = 0x5A827999;
      } else if (i < 40) {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1;
      } else if (i < 60) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDC;
      } else {
        f = b ^ c ^ d;
        k = 0xCA62C1D6;
      }
      uint32_t t = Rol(a, 5) + f + e + k + w[i];
      e = d;
      d = c;
      c = Rol(b, 30);
      b = a;
      a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
  }
  void Add(const void* data, size_t size) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    total += size;
    while (size--) {
      block[used++] = *p++;
      if (used == 64) {
        Compress();
        used = 0;
      }
    }
  }
  void Finish(uint8_t out[20]) {
    uint64_t bits = total * 8;
    uint8_t pad = 0x80;
    Add(&pad, 1);
    pad = 0;
    while (used != 56) Add(&pad, 1);
    uint8_t length[8];
    for (int i = 0; i < 8; ++i) length[i] = static_cast<uint8_t>(bits >> (56 - i * 8));
    Add(length, 8);
    for (int i = 0; i < 5; ++i) {
      out[i * 4] = static_cast<uint8_t>(h[i] >> 24);
      out[i * 4 + 1] = static_cast<uint8_t>(h[i] >> 16);
      out[i * 4 + 2] = static_cast<uint8_t>(h[i] >> 8);
      out[i * 4 + 3] = static_cast<uint8_t>(h[i]);
    }
  }
};

// WinRT's IID of a generic instance: a version 5 UUID of its signature in
// the namespace {11f47ad5-7b73-42c0-abae-878b1e16adee}.
GUID SignatureIid(const std::string& signature) {
  static const uint8_t kNamespace[16] = {0x11, 0xf4, 0x7a, 0xd5, 0x7b, 0x73, 0x42, 0xc0,
                                         0xab, 0xae, 0x87, 0x8b, 0x1e, 0x16, 0xad, 0xee};
  Sha1 sha;
  sha.Add(kNamespace, 16);
  sha.Add(signature.data(), signature.size());
  uint8_t hash[20];
  sha.Finish(hash);
  hash[6] = static_cast<uint8_t>((hash[6] & 0x0F) | 0x50);
  hash[8] = static_cast<uint8_t>((hash[8] & 0x3F) | 0x80);
  GUID g;
  g.Data1 = (uint32_t(hash[0]) << 24) | (uint32_t(hash[1]) << 16) | (uint32_t(hash[2]) << 8) | hash[3];
  g.Data2 = static_cast<uint16_t>((hash[4] << 8) | hash[5]);
  g.Data3 = static_cast<uint16_t>((hash[6] << 8) | hash[7]);
  memcpy(g.Data4, hash + 8, 8);
  return g;
}

// --- types ----------------------------------------------------------------------

struct BasicInfo {
  Kind kind;
  const char* name;
  const char* signature;
  uint32_t size;
};
const BasicInfo kBasics[] = {
    {Kind::kVoid, "Void", "", 0},
    {Kind::kBool, "Boolean", "b1", 1},
    {Kind::kChar16, "Char16", "c2", 2},
    {Kind::kUInt8, "UInt8", "u1", 1},
    {Kind::kInt16, "Int16", "i2", 2},
    {Kind::kUInt16, "UInt16", "u2", 2},
    {Kind::kInt32, "Int32", "i4", 4},
    {Kind::kUInt32, "UInt32", "u4", 4},
    {Kind::kInt64, "Int64", "i8", 8},
    {Kind::kUInt64, "UInt64", "u8", 8},
    {Kind::kFloat, "Single", "f4", 4},
    {Kind::kDouble, "Double", "f8", 8},
    {Kind::kString, "String", "string", sizeof(void*)},
    {Kind::kGuid, "Guid", "g16", 16},
    {Kind::kObject, "Object", "cinterface(IInspectable)", sizeof(void*)},
};

const Type* BasicByName(const std::string& name) {
  for (const BasicInfo& b : kBasics) {
    if (name == b.name) return Basic(b.kind);
  }
  if (name == "System.Guid") return Basic(Kind::kGuid);
  if (name == "System.Object") return Basic(Kind::kObject);
  if (name == "System.String") return Basic(Kind::kString);
  return nullptr;
}

uint32_t AlignUp(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

// A struct's leaves for the HFA test: how many, and whether all are floats
// or all doubles.
void Leaves(const Type* t, int* floats, int* doubles, int* others) {
  if (t->kind == Kind::kStruct) {
    for (const Field& f : t->fields) Leaves(f.type, floats, doubles, others);
  } else if (t->kind == Kind::kFloat) {
    ++*floats;
  } else if (t->kind == Kind::kDouble) {
    ++*doubles;
  } else {
    ++*others;
  }
}

const Type* ParseType(IMetaDataImportVw* scope, const uint8_t*& p, const uint8_t* end,
                      const std::vector<const Type*>& context, bool* by_ref);
const Type* Instantiate(Def* def, const std::vector<const Type*>& args);

uint32_t Compressed(const uint8_t*& p, const uint8_t* end) {
  if (p >= end) return 0;
  uint8_t b = *p++;
  if ((b & 0x80) == 0) return b;
  if ((b & 0xC0) == 0x80) {
    if (p >= end) return 0;
    return ((b & 0x3Fu) << 8) | *p++;
  }
  if (end - p < 3) return 0;
  uint32_t v = ((b & 0x1Fu) << 24) | (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | p[2];
  p += 3;
  return v;
}

mdToken TypeDefOrRef(const uint8_t*& p, const uint8_t* end) {
  uint32_t v = Compressed(p, end);
  static const mdToken kTables[] = {0x02000000, 0x01000000, 0x1b000000, 0};
  return kTables[v & 3] | (v >> 2);
}

// The type a TypeDef, TypeRef or TypeSpec token of |scope| stands for.
const Type* ResolveToken(IMetaDataImportVw* scope, mdToken token, const std::vector<const Type*>& context) {
  switch (token >> 24) {
    case 0x02: {
      std::string name = TypeDefName(scope, token, nullptr, nullptr);
      if (const Type* basic = BasicByName(name)) return basic;
      Def* def = FindDef(name, scope, token);
      return def ? Instantiate(def, {}) : nullptr;
    }
    case 0x01: {
      std::string name = TypeRefName(scope, token);
      if (const Type* basic = BasicByName(name)) return basic;
      Def* def = FindDef(name);
      return def ? Instantiate(def, {}) : nullptr;
    }
    case 0x1b: {
      const uint8_t* sig = nullptr;
      ULONG size = 0;
      if (FAILED(scope->GetTypeSpecFromToken(token, &sig, &size))) return nullptr;
      const uint8_t* p = sig;
      bool by_ref = false;
      return ParseType(scope, p, sig + size, context, &by_ref);
    }
  }
  return nullptr;
}

const Type* ParseType(IMetaDataImportVw* scope, const uint8_t*& p, const uint8_t* end,
                      const std::vector<const Type*>& context, bool* by_ref) {
  while (p < end && (*p == 0x1f || *p == 0x20)) {  // custom modifiers
    ++p;
    TypeDefOrRef(p, end);
  }
  if (p < end && *p == 0x10) {
    *by_ref = true;
    ++p;
  }
  if (p >= end) return nullptr;
  uint8_t e = *p++;
  switch (e) {
    case 0x01: return Basic(Kind::kVoid);
    case 0x02: return Basic(Kind::kBool);
    case 0x03: return Basic(Kind::kChar16);
    case 0x05: return Basic(Kind::kUInt8);
    case 0x06: return Basic(Kind::kInt16);
    case 0x07: return Basic(Kind::kUInt16);
    case 0x08: return Basic(Kind::kInt32);
    case 0x09: return Basic(Kind::kUInt32);
    case 0x0a: return Basic(Kind::kInt64);
    case 0x0b: return Basic(Kind::kUInt64);
    case 0x0c: return Basic(Kind::kFloat);
    case 0x0d: return Basic(Kind::kDouble);
    case 0x0e: return Basic(Kind::kString);
    case 0x1c: return Basic(Kind::kObject);
    case 0x11:
    case 0x12:
      return ResolveToken(scope, TypeDefOrRef(p, end), context);
    case 0x13: {
      uint32_t n = Compressed(p, end);
      return n < context.size() ? context[n] : nullptr;
    }
    case 0x15: {
      if (p >= end) return nullptr;
      ++p;  // CLASS or VALUETYPE
      mdToken generic = TypeDefOrRef(p, end);
      uint32_t count = Compressed(p, end);
      std::vector<const Type*> args;
      for (uint32_t i = 0; i < count; ++i) {
        bool ignored = false;
        const Type* arg = ParseType(scope, p, end, context, &ignored);
        if (!arg) return nullptr;
        args.push_back(arg);
      }
      std::string name = TokenName(scope, generic);
      Def* def = FindDef(name, scope, generic);
      return def ? Instantiate(def, args) : nullptr;
    }
    case 0x1d: {
      bool ignored = false;
      const Type* element = ParseType(scope, p, end, context, &ignored);
      return element ? ArrayOf(element) : nullptr;
    }
  }
  Error() = "a signature element this bridge does not know";
  return nullptr;
}

std::string JoinArgs(const std::vector<const Type*>& args, bool signatures) {
  std::string out;
  for (size_t i = 0; i < args.size(); ++i) {
    if (i) out += signatures ? ";" : ",";
    out += signatures ? args[i]->signature : args[i]->name;
  }
  return out;
}

const Type* Instantiate(Def* def, const std::vector<const Type*>& args) {
  std::string name = def->name;
  if (!args.empty()) name += "<" + JoinArgs(args, false) + ">";
  auto it = Types().find(name);
  if (it != Types().end()) return it->second;
  Type* t = new Type;
  t->name = name;
  t->def = def->name;
  t->args = args;
  t->def_info = def;
  // In the table before its members are worked out: a struct or an
  // interface may refer to itself.
  Types()[name] = t;
  switch (def->kind) {
    case DefKind::kInterface:
    case DefKind::kDelegate: {
      t->kind = def->kind == DefKind::kInterface ? Kind::kInterface : Kind::kDelegate;
      t->size = t->align = sizeof(void*);
      std::string guid = GuidText(def->guid);
      if (args.empty()) {
        t->iid = def->guid;
        t->signature = def->kind == DefKind::kInterface ? guid : "delegate(" + guid + ")";
      } else {
        t->signature = "pinterface(" + guid + ";" + JoinArgs(args, true) + ")";
        t->iid = SignatureIid(t->signature);
      }
      break;
    }
    case DefKind::kClass: {
      t->kind = Kind::kClass;
      t->size = t->align = sizeof(void*);
      const Type* iface = DefaultInterface(t);
      t->iid = iface ? iface->iid : GUID{};
      t->signature = "rc(" + name + ";" + (iface ? iface->signature : std::string()) + ")";
      break;
    }
    case DefKind::kEnum: {
      t->kind = Kind::kEnum;
      t->element = Basic(Kind::kInt32);
      HCORENUM e = nullptr;
      mdToken fields[64];
      ULONG count = 0;
      if (SUCCEEDED(def->scope->EnumFields(&e, def->token, fields, 64, &count))) {
        for (ULONG i = 0; i < count; ++i) {
          DWORD attr = 0;
          const uint8_t* sig = nullptr;
          ULONG sig_size = 0;
          wchar_t fname[256];
          ULONG flen = 0;
          if (FAILED(def->scope->GetFieldProps(fields[i], nullptr, fname, 256, &flen, &attr, &sig, &sig_size,
                                               nullptr, nullptr, nullptr)) ||
              (attr & kFdStatic)) {
            continue;
          }
          if (sig_size >= 2 && sig[1] == 0x09) t->element = Basic(Kind::kUInt32);
        }
      }
      if (e) def->scope->CloseEnum(e);
      t->is_flags = t->element->kind == Kind::kUInt32;
      t->size = t->align = 4;
      t->signature = "enum(" + name + ";" + (t->is_flags ? "u4" : "i4") + ")";
      break;
    }
    case DefKind::kStruct: {
      t->kind = Kind::kStruct;
      HCORENUM e = nullptr;
      mdToken fields[64];
      ULONG count = 0;
      uint32_t offset = 0, align = 1;
      std::string sigs;
      if (SUCCEEDED(def->scope->EnumFields(&e, def->token, fields, 64, &count))) {
        for (ULONG i = 0; i < count; ++i) {
          DWORD attr = 0;
          const uint8_t* sig = nullptr;
          ULONG sig_size = 0;
          wchar_t fname[256];
          ULONG flen = 0;
          if (FAILED(def->scope->GetFieldProps(fields[i], nullptr, fname, 256, &flen, &attr, &sig, &sig_size,
                                               nullptr, nullptr, nullptr)) ||
              (attr & kFdStatic) || sig_size < 2) {
            continue;
          }
          const uint8_t* p = sig + 1;  // FIELD
          bool by_ref = false;
          const Type* ft = ParseType(def->scope, p, sig + sig_size, args, &by_ref);
          if (!ft) continue;
          offset = AlignUp(offset, ft->align);
          t->fields.push_back({Narrow(fname), ft, offset});
          offset += ft->size;
          if (ft->align > align) align = ft->align;
          sigs += ";" + ft->signature;
        }
      }
      if (e) def->scope->CloseEnum(e);
      t->align = align;
      t->size = AlignUp(offset ? offset : 1, align);
      t->signature = "struct(" + name + sigs + ")";
      int floats = 0, doubles = 0, others = 0;
      Leaves(t, &floats, &doubles, &others);
      if (!others && (floats == 0) != (doubles == 0) && floats + doubles <= 4) {
        t->hfa = static_cast<uint8_t>(floats + doubles);
        t->hfa_double = doubles != 0;
      }
      break;
    }
    case DefKind::kOther:
      t->kind = Kind::kObject;
      t->size = t->align = sizeof(void*);
      t->signature = "cinterface(IInspectable)";
      break;
  }
  return t;
}

// "Windows.Foundation.Collections.IMap`2<String, Object>" into its parts.
bool SplitName(const std::string& name, std::string* def, std::vector<std::string>* args) {
  size_t open = name.find('<');
  if (open == std::string::npos) {
    *def = name;
    return true;
  }
  if (name.back() != '>') return false;
  *def = name.substr(0, open);
  int depth = 0;
  std::string current;
  for (size_t i = open + 1; i + 1 < name.size(); ++i) {
    char c = name[i];
    if (c == '<') ++depth;
    if (c == '>') --depth;
    if (c == ',' && depth == 0) {
      args->push_back(current);
      current.clear();
      continue;
    }
    if (c == ' ' && current.empty()) continue;
    current += c;
  }
  while (!current.empty() && current.back() == ' ') current.pop_back();
  if (!current.empty()) args->push_back(current);
  return depth == 0;
}

const Type* FindLocked(const std::string& name) {
  auto it = Types().find(name);
  if (it != Types().end()) return it->second;
  if (const Type* basic = BasicByName(name)) return basic;
  if (name.size() > 2 && name.compare(name.size() - 2, 2, "[]") == 0) {
    const Type* element = FindLocked(name.substr(0, name.size() - 2));
    return element ? ArrayOf(element) : nullptr;
  }
  std::string def_name;
  std::vector<std::string> arg_names;
  if (!SplitName(name, &def_name, &arg_names)) return nullptr;
  std::vector<const Type*> args;
  for (const std::string& a : arg_names) {
    const Type* arg = FindLocked(a);
    if (!arg) return nullptr;
    args.push_back(arg);
  }
  Def* def = FindDef(def_name);
  return def ? Instantiate(def, args) : nullptr;
}

void LoadMembers(const Type* t) {
  if (t->loaded) return;
  t->loaded = true;
  Def* def = static_cast<Def*>(t->def_info);
  if (!def) return;
  IMetaDataImportVw* scope = def->scope;
  if (t->kind == Kind::kInterface || t->kind == Kind::kDelegate) {
    HCORENUM e = nullptr;
    mdToken methods[256];
    ULONG count = 0;
    uint32_t index = 0;
    if (SUCCEEDED(scope->EnumMethods(&e, def->token, methods, 256, &count))) {
      for (ULONG i = 0; i < count; ++i) {
        wchar_t mname[512];
        ULONG mlen = 0;
        DWORD attr = 0, impl = 0;
        const uint8_t* sig = nullptr;
        ULONG sig_size = 0, rva = 0;
        mdToken owner = 0;
        if (FAILED(scope->GetMethodProps(methods[i], &owner, mname, 512, &mlen, &attr, &sig, &sig_size, &rva,
                                         &impl))) {
          continue;
        }
        Method m;
        m.name = Narrow(mname);
        if (m.name == ".ctor") continue;
        m.slot = (t->kind == Kind::kInterface ? 6 : 3) + index++;
        m.default_overload =
            HasAttribute(scope, methods[i], L"Windows.Foundation.Metadata.DefaultOverloadAttribute");
        // Which parameters are [out]: the Param rows, by sequence.
        std::vector<bool> out_flags;
        std::vector<std::string> names;
        HCORENUM pe = nullptr;
        mdToken params[64];
        ULONG pcount = 0;
        if (SUCCEEDED(scope->EnumParams(&pe, methods[i], params, 64, &pcount))) {
          for (ULONG j = 0; j < pcount; ++j) {
            ULONG seq = 0;
            DWORD pattr = 0;
            wchar_t pname[256];
            ULONG plen = 0;
            if (FAILED(scope->GetParamProps(params[j], nullptr, &seq, pname, 256, &plen, &pattr, nullptr, nullptr,
                                            nullptr))) {
              continue;
            }
            if (seq == 0) continue;
            if (out_flags.size() < seq) {
              out_flags.resize(seq, false);
              names.resize(seq);
            }
            out_flags[seq - 1] = (pattr & kPdOut) != 0;
            names[seq - 1] = Narrow(pname);
          }
        }
        if (pe) scope->CloseEnum(pe);
        const uint8_t* p = sig;
        const uint8_t* end = sig + sig_size;
        if (p >= end) continue;
        ++p;  // calling convention
        uint32_t nparams = Compressed(p, end);
        bool ret_ref = false;
        const Type* ret = ParseType(scope, p, end, t->args, &ret_ref);
        bool ok = ret != nullptr;
        for (uint32_t j = 0; ok && j < nparams; ++j) {
          Param param;
          param.by_ref = false;
          param.type = ParseType(scope, p, end, t->args, &param.by_ref);
          if (!param.type) {
            ok = false;
            break;
          }
          param.out = j < out_flags.size() ? out_flags[j] : false;
          param.name = j < names.size() ? names[j] : std::string();
          m.params.push_back(param);
        }
        if (!ok) {
          // A method whose types are not all known keeps its slot; the
          // bridge refuses a call to it.
          m.params.clear();
          m.name = "?" + m.name;
          t->methods.push_back(m);
          continue;
        }
        if (ret->kind != Kind::kVoid) {
          Param r;
          r.name = "result";
          r.type = ret;
          r.out = true;
          r.by_ref = true;
          m.params.push_back(r);
          m.returns = true;
        }
        t->methods.push_back(m);
      }
    }
    if (e) scope->CloseEnum(e);
  }
  if (t->kind == Kind::kInterface || t->kind == Kind::kClass) {
    HCORENUM e = nullptr;
    mdToken impls[128];
    ULONG count = 0;
    std::vector<const Type*> others;
    if (SUCCEEDED(scope->EnumInterfaceImpls(&e, def->token, impls, 128, &count))) {
      for (ULONG i = 0; i < count; ++i) {
        mdToken owner = 0, iface = 0;
        if (FAILED(scope->GetInterfaceImplProps(impls[i], &owner, &iface))) continue;
        const Type* it = ResolveToken(scope, iface, t->args);
        if (!it) continue;
        if (t->kind == Kind::kClass &&
            HasAttribute(scope, impls[i], L"Windows.Foundation.Metadata.DefaultAttribute")) {
          t->default_interface = it;
          t->interfaces.insert(t->interfaces.begin(), it);
        } else {
          t->interfaces.push_back(it);
        }
      }
    }
    if (e) scope->CloseEnum(e);
    if (t->kind == Kind::kClass && !def->base.empty()) {
      if (Def* base = FindDef(def->base, scope, def->base_token)) {
        const Type* bt = Instantiate(base, {});
        LoadMembers(bt);
        for (const Type* i : bt->interfaces) t->interfaces.push_back(i);
      }
    }
  }
}

}  // namespace

const Type* Basic(Kind kind) {
  static Type* basics[16] = {};
  static bool made = false;
  if (!made) {
    Hold hold;
    if (!made) {
      for (const BasicInfo& b : kBasics) {
        Type* t = new Type;
        t->kind = b.kind;
        t->name = t->def = b.name;
        t->signature = b.signature;
        t->size = b.size;
        t->align = b.kind == Kind::kGuid ? 4 : (b.size ? b.size : 1);
        t->loaded = true;
        basics[static_cast<int>(b.kind)] = t;
      }
      made = true;
    }
  }
  return static_cast<int>(kind) < 16 ? basics[static_cast<int>(kind)] : nullptr;
}

const Type* ArrayOf(const Type* element) {
  Hold hold;
  std::string name = element->name + "[]";
  auto it = Types().find(name);
  if (it != Types().end()) return it->second;
  Type* t = new Type;
  t->kind = Kind::kArray;
  t->name = t->def = name;
  t->element = element;
  t->size = t->align = sizeof(void*);
  t->loaded = true;
  Types()[name] = t;
  return t;
}

const Type* Find(const std::string& name) {
  Hold hold;
  return FindLocked(name);
}

const std::vector<Method>& Methods(const Type* type) {
  Hold hold;
  LoadMembers(type);
  return type->methods;
}

const std::vector<const Type*>& Interfaces(const Type* type) {
  Hold hold;
  LoadMembers(type);
  return type->interfaces;
}

const Type* DefaultInterface(const Type* type) {
  Hold hold;
  LoadMembers(type);
  return type->default_interface;
}

std::string LastError() {
  Hold hold;
  return Error();
}

std::string GuidText(const GUID& g) {
  char text[48];
  snprintf(text, sizeof(text), "{%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}", static_cast<unsigned long>(g.Data1),
           g.Data2, g.Data3, g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6],
           g.Data4[7]);
  return text;
}

bool ParseGuid(const std::string& text, GUID* out) {
  std::string s = text;
  if (!s.empty() && s.front() == '{') s = s.substr(1);
  if (!s.empty() && s.back() == '}') s.pop_back();
  unsigned long d1;
  unsigned int d2, d3, b[8];
  if (s.size() != 36 ||
      sscanf(s.c_str(), "%8lx-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x", &d1, &d2, &d3, &b[0], &b[1], &b[2], &b[3], &b[4],
             &b[5], &b[6], &b[7]) != 11) {
    return false;
  }
  out->Data1 = d1;
  out->Data2 = static_cast<unsigned short>(d2);
  out->Data3 = static_cast<unsigned short>(d3);
  for (int i = 0; i < 8; ++i) out->Data4[i] = static_cast<unsigned char>(b[i]);
  return true;
}

// --- the calling convention -----------------------------------------------------

Abi AbiPointer() {
  Abi a;
  a.cls = Abi::kInt;
  a.size = a.align = sizeof(void*);
  return a;
}

Abi AbiUInt32() {
  Abi a;
  a.cls = Abi::kInt;
  a.size = a.align = 4;
  return a;
}

Abi AbiOf(const Type* type, bool pointer) {
  if (pointer || !type) return AbiPointer();
  Abi a;
  a.size = type->size;
  a.align = type->align;
  switch (type->kind) {
    case Kind::kFloat:
      a.cls = Abi::kFloat;
      break;
    case Kind::kDouble:
      a.cls = Abi::kDouble;
      break;
    case Kind::kStruct:
      if (type->hfa) {
        a.cls = Abi::kHfa;
        a.hfa = type->hfa;
        a.hfa_double = type->hfa_double;
      } else {
        a.cls = Abi::kComposite;
      }
      break;
    case Kind::kGuid:
      a.cls = Abi::kComposite;
      break;
    default:
      a.cls = Abi::kInt;
      if (!a.size) a.size = a.align = sizeof(void*);
      break;
  }
  return a;
}

namespace {

// Where a piece of an argument goes: a core register, a floating-point one
// (ARM64: v0-v7, the low 4 or 8 bytes; ARM32: s0-s15, a double in two), or
// the stack (a byte offset into the arguments the stack holds).
struct Piece {
  enum Where : uint8_t { kGpr, kFpr, kStack } where;
  uint16_t index;
  uint8_t size;
  uint16_t from;  // offset in the value
};
struct Placement {
  std::vector<Piece> pieces;
  bool indirect = false;  // ARM64: a copy's address goes in its place
};

// Each convention's placement is compiled on every architecture: the
// desktop test (webview/bridgetest) checks the phones' against the AAPCS.
namespace arm64 {
constexpr int kGprs = 8, kFprs = 8, kStackBytes = 192;
std::vector<Placement> Place(const std::vector<Abi>& args) {
  std::vector<Placement> out(args.size());
  int ngrn = 1, nsrn = 0;  // x0 is the object
  uint32_t nsaa = 0;
  for (size_t i = 0; i < args.size(); ++i) {
    const Abi& a = args[i];
    Placement& pl = out[i];
    auto stack = [&](uint32_t size, uint32_t align, uint16_t from) {
      nsaa = AlignUp(nsaa, align < 8 ? 8 : align);
      for (uint32_t off = 0; off < size; off += 8) {
        uint32_t n = size - off < 8 ? size - off : 8;
        pl.pieces.push_back({Piece::kStack, static_cast<uint16_t>(nsaa + off), static_cast<uint8_t>(n),
                             static_cast<uint16_t>(from + off)});
      }
      nsaa += AlignUp(size, 8);
    };
    switch (a.cls) {
      case Abi::kInt:
        if (ngrn < kGprs) pl.pieces.push_back({Piece::kGpr, static_cast<uint16_t>(ngrn++), static_cast<uint8_t>(a.size), 0});
        else stack(a.size, 8, 0);
        break;
      case Abi::kFloat:
      case Abi::kDouble:
        if (nsrn < kFprs) pl.pieces.push_back({Piece::kFpr, static_cast<uint16_t>(nsrn++), static_cast<uint8_t>(a.size), 0});
        else stack(a.size, 8, 0);
        break;
      case Abi::kHfa: {
        uint8_t member = a.hfa_double ? 8 : 4;
        if (nsrn + a.hfa <= kFprs) {
          for (int m = 0; m < a.hfa; ++m) {
            pl.pieces.push_back({Piece::kFpr, static_cast<uint16_t>(nsrn++), member, static_cast<uint16_t>(m * member)});
          }
        } else {
          nsrn = kFprs;
          stack(a.size, a.align, 0);
        }
        break;
      }
      case Abi::kComposite: {
        if (a.size > 16) {
          pl.indirect = true;
          if (ngrn < kGprs) pl.pieces.push_back({Piece::kGpr, static_cast<uint16_t>(ngrn++), 8, 0});
          else stack(8, 8, 0);
          break;
        }
        int words = static_cast<int>((a.size + 7) / 8);
        if (a.align == 16) ngrn = (ngrn + 1) & ~1;
        if (ngrn + words <= kGprs) {
          for (int w = 0; w < words; ++w) {
            uint32_t n = a.size - w * 8 < 8 ? a.size - w * 8 : 8;
            pl.pieces.push_back({Piece::kGpr, static_cast<uint16_t>(ngrn++), static_cast<uint8_t>(n),
                                 static_cast<uint16_t>(w * 8)});
          }
        } else {
          ngrn = kGprs;
          stack(a.size, a.align, 0);
        }
        break;
      }
    }
  }
  return out;
}

}  // namespace arm64

#if defined(_M_ARM64)
using arm64::kStackBytes;
using arm64::Place;
#define VW_S8 uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t
using Universal = HRESULT(STDMETHODCALLTYPE*)(VW_S8, double, double, double, double, double, double, double, double,
                                              VW_S8, VW_S8, VW_S8);
#undef VW_S8
#endif

namespace arm32 {  // hard float
constexpr int kGprs = 4, kFprs = 16, kStackBytes = 192;
std::vector<Placement> Place(const std::vector<Abi>& args) {
  std::vector<Placement> out(args.size());
  int ncrn = 1;  // r0 is the object
  uint32_t nsaa = 0;
  uint32_t vfp_used = 0;  // bit per s register
  bool vfp_done = false;
  // The lowest |count| free s registers in a row, |step|-aligned; -1 if none.
  auto vfp = [&](int count, int step) -> int {
    if (vfp_done) return -1;
    for (int r = 0; r + count <= kFprs; r += step) {
      uint32_t mask = ((1u << count) - 1) << r;
      if (!(vfp_used & mask)) {
        vfp_used |= mask;
        return r;
      }
    }
    vfp_done = true;
    return -1;
  };
  for (size_t i = 0; i < args.size(); ++i) {
    const Abi& a = args[i];
    Placement& pl = out[i];
    auto stack = [&](uint32_t size, uint32_t align, uint16_t from) {
      nsaa = AlignUp(nsaa, align < 4 ? 4 : (align > 8 ? 8 : align));
      for (uint32_t off = 0; off < size; off += 4) {
        uint32_t n = size - off < 4 ? size - off : 4;
        pl.pieces.push_back({Piece::kStack, static_cast<uint16_t>(nsaa + off), static_cast<uint8_t>(n),
                             static_cast<uint16_t>(from + off)});
      }
      nsaa += AlignUp(size, 4);
    };
    switch (a.cls) {
      case Abi::kInt:
        if (a.size <= 4) {
          if (ncrn < kGprs) pl.pieces.push_back({Piece::kGpr, static_cast<uint16_t>(ncrn++), static_cast<uint8_t>(a.size), 0});
          else stack(a.size, 4, 0);
        } else {
          ncrn = (ncrn + 1) & ~1;
          if (ncrn + 2 <= kGprs) {
            pl.pieces.push_back({Piece::kGpr, static_cast<uint16_t>(ncrn), 4, 0});
            pl.pieces.push_back({Piece::kGpr, static_cast<uint16_t>(ncrn + 1), 4, 4});
            ncrn += 2;
          } else {
            ncrn = kGprs;
            stack(8, 8, 0);
          }
        }
        break;
      case Abi::kFloat: {
        int r = vfp(1, 1);
        if (r >= 0) pl.pieces.push_back({Piece::kFpr, static_cast<uint16_t>(r), 4, 0});
        else stack(4, 4, 0);
        break;
      }
      case Abi::kDouble: {
        int r = vfp(2, 2);
        if (r >= 0) pl.pieces.push_back({Piece::kFpr, static_cast<uint16_t>(r), 8, 0});
        else stack(8, 8, 0);
        break;
      }
      case Abi::kHfa: {
        int per = a.hfa_double ? 2 : 1;
        int r = vfp(a.hfa * per, per);
        if (r >= 0) {
          for (int m = 0; m < a.hfa; ++m) {
            pl.pieces.push_back({Piece::kFpr, static_cast<uint16_t>(r + m * per), static_cast<uint8_t>(per * 4),
                                 static_cast<uint16_t>(m * per * 4)});
          }
        } else {
          stack(a.size, a.align, 0);
        }
        break;
      }
      case Abi::kComposite: {
        if (a.align >= 8) ncrn = (ncrn + 1) & ~1;
        uint32_t size = AlignUp(a.size, 4);
        uint32_t off = 0;
        if (ncrn < kGprs && (nsaa == 0 || ncrn + static_cast<int>(size / 4) <= kGprs)) {
          while (off < size && ncrn < kGprs) {
            uint32_t n = a.size - off < 4 ? a.size - off : 4;
            pl.pieces.push_back({Piece::kGpr, static_cast<uint16_t>(ncrn++), static_cast<uint8_t>(n),
                                 static_cast<uint16_t>(off)});
            off += 4;
          }
        }
        ncrn = kGprs > ncrn ? ncrn : kGprs;
        if (off < size) {
          if (off == 0) ncrn = kGprs;
          stack(a.size - off, off ? 4 : a.align, static_cast<uint16_t>(off));
        }
        break;
      }
    }
  }
  return out;
}

}  // namespace arm32

#if defined(_M_ARM)
using arm32::kStackBytes;
using arm32::Place;
#define VW_S8 uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t
using Universal = HRESULT(STDMETHODCALLTYPE*)(uint32_t, uint32_t, uint32_t, uint32_t, double, double, double, double,
                                              double, double, double, double, VW_S8, VW_S8, VW_S8, VW_S8, VW_S8,
                                              VW_S8);
#undef VW_S8

#elif defined(_M_X64)
// Windows x64, for testing the bridge on a desktop (webview/bridgetest):
// one 8-byte slot per argument, the first four in RCX, RDX, R8, R9 or
// XMM0-XMM3 by position, a value of other than 1, 2, 4 or 8 bytes by
// reference. Call passes every slot as a double through a variadic
// prototype, for which the caller puts the first four in both registers.
constexpr int kGprs = 4, kFprs = 4, kStackBytes = 224;
std::vector<Placement> Place(const std::vector<Abi>& args) {
  std::vector<Placement> out(args.size());
  int position = 1;  // the object is the first
  for (size_t i = 0; i < args.size(); ++i) {
    const Abi& a = args[i];
    Placement& pl = out[i];
    bool aggregate = a.cls == Abi::kHfa || a.cls == Abi::kComposite;
    pl.indirect = aggregate && a.size != 1 && a.size != 2 && a.size != 4 && a.size != 8;
    uint8_t size = static_cast<uint8_t>(pl.indirect ? 8 : a.size);
    bool fp = a.cls == Abi::kFloat || a.cls == Abi::kDouble;
    if (position < 4) {
      pl.pieces.push_back({fp ? Piece::kFpr : Piece::kGpr, static_cast<uint16_t>(position), size, 0});
    } else {
      pl.pieces.push_back({Piece::kStack, static_cast<uint16_t>((position - 4) * 8), size, 0});
    }
    ++position;
  }
  return out;
}
using Universal = HRESULT(STDMETHODCALLTYPE*)(void*, ...);
#elif !defined(_M_ARM64)  // ARM64's are above, before namespace arm32
#error "the bridge's calls are known for ARM64, ARM32 and (for tests) x64"
#endif

}  // namespace

std::string DescribePlacement(int convention, const std::vector<Abi>& abi) {
  std::vector<Placement> placed = convention == 64 ? arm64::Place(abi) : arm32::Place(abi);
  std::string out;
  for (size_t i = 0; i < placed.size(); ++i) {
    if (i) out += " | ";
    if (placed[i].indirect) out += "&";
    for (size_t j = 0; j < placed[i].pieces.size(); ++j) {
      const Piece& p = placed[i].pieces[j];
      char text[32];
      if (p.where == Piece::kGpr) snprintf(text, sizeof(text), "%s%d", convention == 64 ? "x" : "r", p.index);
      else if (p.where == Piece::kFpr) snprintf(text, sizeof(text), "%s%d", convention == 64 ? "v" : (p.size == 8 ? "d" : "s"), convention == 64 || p.size != 8 ? p.index : p.index / 2);
      else snprintf(text, sizeof(text), "sp+%d", p.index);
      if (j) out += ",";
      out += text;
    }
  }
  return out;
}

HRESULT Call(void* object, uint32_t slot, const std::vector<Abi>& abi, const std::vector<const void*>& values) {
  std::vector<Placement> placed = Place(abi);
  std::vector<std::unique_ptr<uint8_t[]>> copies;
#if defined(_M_ARM64)
  uint64_t gpr[8] = {reinterpret_cast<uint64_t>(object)};
  uint64_t fpr[8] = {};
  uint64_t stack[kStackBytes / 8] = {};
#elif defined(_M_ARM)
  uint32_t gpr[4] = {reinterpret_cast<uint32_t>(object)};
  uint32_t fpr[16] = {};
  uint32_t stack[kStackBytes / 4] = {};
#else
  uint64_t gpr[4] = {reinterpret_cast<uint64_t>(object)};
  uint64_t fpr[4] = {};
  uint64_t stack[kStackBytes / 8] = {};
#endif
  for (size_t i = 0; i < placed.size(); ++i) {
    const uint8_t* value = static_cast<const uint8_t*>(values[i]);
    uintptr_t address = 0;
    if (placed[i].indirect) {
      copies.emplace_back(new uint8_t[abi[i].size]);
      memcpy(copies.back().get(), value, abi[i].size);
      address = reinterpret_cast<uintptr_t>(copies.back().get());
      value = reinterpret_cast<const uint8_t*>(&address);
    }
    for (const Piece& piece : placed[i].pieces) {
      if (piece.where == Piece::kStack && piece.index + piece.size > kStackBytes) return E_INVALIDARG;
      uint8_t* to = piece.where == Piece::kGpr   ? reinterpret_cast<uint8_t*>(&gpr[piece.index])
                    : piece.where == Piece::kFpr ? reinterpret_cast<uint8_t*>(&fpr[piece.index])
                                                 : reinterpret_cast<uint8_t*>(stack) + piece.index;
      memcpy(to, value + piece.from, piece.size);
    }
  }
  Universal fn = (*reinterpret_cast<Universal**>(object))[slot];
#if defined(_M_ARM64)
  double d[8];
  memcpy(d, fpr, sizeof(d));
  const uint64_t* s = stack;
  return fn(gpr[0], gpr[1], gpr[2], gpr[3], gpr[4], gpr[5], gpr[6], gpr[7], d[0], d[1], d[2], d[3], d[4], d[5], d[6],
            d[7], s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], s[8], s[9], s[10], s[11], s[12], s[13], s[14],
            s[15], s[16], s[17], s[18], s[19], s[20], s[21], s[22], s[23]);
#elif defined(_M_X64)
  // Each of the first three slots holds what its register gets, whichever
  // kind of register that is.
  for (int i = 1; i < 4; ++i) {
    if (fpr[i]) gpr[i] = fpr[i];
  }
  double v[3 + kStackBytes / 8];
  memcpy(v, gpr + 1, 3 * sizeof(uint64_t));
  memcpy(v + 3, stack, sizeof(stack));
  return fn(object, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11], v[12], v[13], v[14],
            v[15], v[16], v[17], v[18], v[19], v[20], v[21], v[22], v[23], v[24], v[25], v[26], v[27], v[28], v[29],
            v[30]);
#else
  double d[8];
  memcpy(d, fpr, sizeof(d));
  const uint32_t* s = stack;
  return fn(gpr[0], gpr[1], gpr[2], gpr[3], d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], s[0], s[1], s[2], s[3],
            s[4], s[5], s[6], s[7], s[8], s[9], s[10], s[11], s[12], s[13], s[14], s[15], s[16], s[17], s[18], s[19],
            s[20], s[21], s[22], s[23], s[24], s[25], s[26], s[27], s[28], s[29], s[30], s[31], s[32], s[33], s[34],
            s[35], s[36], s[37], s[38], s[39], s[40], s[41], s[42], s[43], s[44], s[45], s[46], s[47]);
#endif
}

void ReadArgs(const Frame& frame, const std::vector<Abi>& abi, std::vector<std::vector<uint8_t>>* out) {
  std::vector<Placement> placed = Place(abi);
  out->assign(abi.size(), std::vector<uint8_t>());
  for (size_t i = 0; i < placed.size(); ++i) {
    std::vector<uint8_t>& value = (*out)[i];
    uintptr_t address = 0;
    std::vector<uint8_t> scratch(placed[i].indirect ? sizeof(address) : abi[i].size);
    for (const Piece& piece : placed[i].pieces) {
      const uint8_t* from = piece.where == Piece::kGpr   ? reinterpret_cast<const uint8_t*>(&frame.gpr[piece.index])
                            : piece.where == Piece::kFpr ? reinterpret_cast<const uint8_t*>(&frame.fpr[piece.index])
                                                         : frame.stack + piece.index;
      if (piece.from + piece.size <= scratch.size()) memcpy(&scratch[piece.from], from, piece.size);
    }
    if (placed[i].indirect) {
      memcpy(&address, scratch.data(), sizeof(address));
      value.resize(abi[i].size);
      if (address) memcpy(value.data(), reinterpret_cast<const void*>(address), abi[i].size);
    } else {
      value = std::move(scratch);
    }
  }
}

}  // namespace vw_meta
