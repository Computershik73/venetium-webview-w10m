// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
//
// json.h -- the little JSON the WinRT bridge (bridge.cc) speaks with the
// page's script: parse, build, write. No exceptions; numbers are doubles.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <utility>
#include <vector>

namespace vw_json {

class Value {
 public:
  enum Type : uint8_t { kNull, kBool, kNumber, kString, kArray, kObject };

  Value() = default;
  static Value Bool(bool b);
  static Value Number(double n);
  static Value String(std::string s);
  static Value Array();
  static Value Object();

  Type type() const { return type_; }
  bool is_null() const { return type_ == kNull; }
  bool is_bool() const { return type_ == kBool; }
  bool is_number() const { return type_ == kNumber; }
  bool is_string() const { return type_ == kString; }
  bool is_array() const { return type_ == kArray; }
  bool is_object() const { return type_ == kObject; }

  bool boolean() const { return b_; }
  double number() const { return n_; }
  const std::string& string() const { return s_; }
  const std::vector<Value>& items() const { return a_; }
  std::vector<Value>& items() { return a_; }
  const std::vector<std::pair<std::string, Value>>& members() const { return o_; }

  // An object's member, or null.
  const Value* Find(const char* key) const;
  // The member as a number, a string ("" otherwise).
  double NumberAt(const char* key, double otherwise = 0) const;
  std::string StringAt(const char* key) const;

  Value& Set(std::string key, Value value);  // an object's member
  Value& Push(Value value);                  // an array's item

 private:
  Type type_ = kNull;
  bool b_ = false;
  double n_ = 0;
  std::string s_;
  std::vector<Value> a_;
  std::vector<std::pair<std::string, Value>> o_;
};

bool Parse(const char* text, size_t size, Value* out);
void Write(const Value& value, std::string* out);
std::string Write(const Value& value);
// |s| (UTF-8) as a JSON string, quotes included.
void Quote(const std::string& s, std::string* out);

}  // namespace vw_json
