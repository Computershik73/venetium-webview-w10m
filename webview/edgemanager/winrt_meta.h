// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// winrt_meta.h -- what the WinRT bridge (bridge.cc) knows of a type: read
// from the system's and the app's .winmd files (RoGetMetaDataFile), with
// the IIDs of generic instances worked out as WinRT does (a SHA-1 of the
// type's signature), and a call through any method of an interface by its
// slot, its arguments placed as the ARM64 or ARM32 calling convention puts
// them.

#pragma once

#include <windows.h>

#include <stdint.h>

#include <string>
#include <vector>

namespace vw_meta {

enum class Kind : uint8_t {
  kVoid,
  kBool,
  kChar16,
  kUInt8,
  kInt16,
  kUInt16,
  kInt32,
  kUInt32,
  kInt64,
  kUInt64,
  kFloat,
  kDouble,
  kString,
  kGuid,
  kObject,
  kInterface,
  kClass,
  kDelegate,
  kEnum,
  kStruct,
  kArray,
};

struct Type;

struct Field {
  std::string name;
  const Type* type;
  uint32_t offset;
};

// A parameter as the ABI passes it. The metadata's return value is the last
// one, out and by reference. An array is one Param here and two on the
// wire: its length and its items (by reference: both pointers, a receive
// array; out without it: a fill array the caller provides).
struct Param {
  std::string name;
  const Type* type;
  bool out;
  bool by_ref;
};

struct Method {
  std::string name;  // as the metadata has it: "get_Size", "GetAt", "add_Changed"
  uint32_t slot;     // in the interface's vtable
  std::vector<Param> params;
  bool returns = false;  // the last param is the return value
  bool default_overload = false;
};

struct Type {
  Kind kind = Kind::kVoid;
  std::string name;  // "Windows.Foundation.IAsyncOperation`1<Boolean>"
  std::string def;   // the generic definition ("...IAsyncOperation`1"), or name
  std::vector<const Type*> args;
  const Type* element = nullptr;  // an array's items; an enum's integer
  GUID iid = {};                  // interface, delegate; a class: its default interface's
  std::string signature;          // WinRT's type signature
  uint32_t size = 0;              // a value's bytes and alignment in the ABI
  uint32_t align = 1;
  std::vector<Field> fields;      // struct
  uint8_t hfa = 0;                // struct of 1-4 floats or doubles only: how many
  bool hfa_double = false;
  bool is_flags = false;          // enum of UInt32

  // Loaded on first use (Methods, Interfaces).
  mutable bool loaded = false;
  mutable std::vector<Method> methods;
  mutable std::vector<const Type*> interfaces;
  mutable const Type* default_interface = nullptr;
  void* def_info = nullptr;  // winrt_meta.cc's
};

// A type by its WinRT name, generic instances included
// ("Windows.Foundation.Collections.IVector`1<String>", "Int32", "Object").
// Null when the metadata has no such type. Types live as long as the process.
const Type* Find(const std::string& name);
const Type* Basic(Kind kind);
const Type* ArrayOf(const Type* element);

// An interface's or a delegate's methods; a class's interfaces (its default
// one first, its base classes' after its own) or an interface's required
// ones (IVector`1<T>: IIterable`1<T>).
const std::vector<Method>& Methods(const Type* type);
const std::vector<const Type*>& Interfaces(const Type* type);
const Type* DefaultInterface(const Type* type);

// Why the last Find failed, for the log.
std::string LastError();
std::string GuidText(const GUID& guid);  // "{xxxxxxxx-...}", lower case
bool ParseGuid(const std::string& text, GUID* out);

// --- calls --------------------------------------------------------------------

// A value as the calling convention passes it.
struct Abi {
  enum Class : uint8_t { kInt, kFloat, kDouble, kHfa, kComposite } cls = kInt;
  uint32_t size = 0;
  uint32_t align = 1;
  uint8_t hfa = 0;
  bool hfa_double = false;
};
// How |type| is passed; |pointer|: an address in its place (by reference).
Abi AbiOf(const Type* type, bool pointer);
Abi AbiPointer();
Abi AbiUInt32();

// Calls slot |slot| of |object| with these arguments (|values|[i] points to
// the bytes of the i-th, |abi|[i].size of them) after the object itself.
HRESULT Call(void* object, uint32_t slot, const std::vector<Abi>& abi, const std::vector<const void*>& values);

// A delegate's Invoke as the caller set it up (see InvokeThunk in
// bridge.cc): the registers (the first holds the delegate itself) and the
// arguments on the stack.
struct Frame {
#if defined(_M_ARM64)
  uint64_t gpr[8];
  uint64_t fpr[8];
#elif defined(_M_ARM)
  uint32_t gpr[4];
  uint32_t fpr[16];  // s0-s15
#else  // x64 (tests): what floating-point registers held is not kept
  uint64_t gpr[4];
  uint64_t fpr[4];
#endif
  const uint8_t* stack;
};
// For the desktop test: where the ARM64 (64) or ARM32 (32) convention puts
// each argument after the object, as "x1 | v0 | sp+0,sp+8 | &x2" (& a copy's
// address; ARM32: r, s and d registers).
std::string DescribePlacement(int convention, const std::vector<Abi>& abi);

// The arguments' bytes, each |abi|[i].size of them, read from |frame|.
void ReadArgs(const Frame& frame, const std::vector<Abi>& abi, std::vector<std::vector<uint8_t>>* out);

}  // namespace vw_meta
