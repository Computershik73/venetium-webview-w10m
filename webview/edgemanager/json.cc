// Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).

#include "json.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace vw_json {

Value Value::Bool(bool b) {
  Value v;
  v.type_ = kBool;
  v.b_ = b;
  return v;
}
Value Value::Number(double n) {
  Value v;
  v.type_ = kNumber;
  v.n_ = n;
  return v;
}
Value Value::String(std::string s) {
  Value v;
  v.type_ = kString;
  v.s_ = std::move(s);
  return v;
}
Value Value::Array() {
  Value v;
  v.type_ = kArray;
  return v;
}
Value Value::Object() {
  Value v;
  v.type_ = kObject;
  return v;
}

const Value* Value::Find(const char* key) const {
  if (type_ != kObject) return nullptr;
  for (const auto& member : o_) {
    if (member.first == key) return &member.second;
  }
  return nullptr;
}

double Value::NumberAt(const char* key, double otherwise) const {
  const Value* v = Find(key);
  return v && v->is_number() ? v->number() : otherwise;
}

std::string Value::StringAt(const char* key) const {
  const Value* v = Find(key);
  return v && v->is_string() ? v->string() : std::string();
}

Value& Value::Set(std::string key, Value value) {
  type_ = kObject;
  for (auto& member : o_) {
    if (member.first == key) {
      member.second = std::move(value);
      return member.second;
    }
  }
  o_.emplace_back(std::move(key), std::move(value));
  return o_.back().second;
}

Value& Value::Push(Value value) {
  type_ = kArray;
  a_.push_back(std::move(value));
  return a_.back();
}

namespace {

struct Parser {
  const char* p;
  const char* end;
  int depth = 0;

  void Space() {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
  }

  static void Utf8(uint32_t c, std::string* out) {
    if (c < 0x80) {
      out->push_back(static_cast<char>(c));
    } else if (c < 0x800) {
      out->push_back(static_cast<char>(0xC0 | (c >> 6)));
      out->push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else if (c < 0x10000) {
      out->push_back(static_cast<char>(0xE0 | (c >> 12)));
      out->push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
      out->push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else {
      out->push_back(static_cast<char>(0xF0 | (c >> 18)));
      out->push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
      out->push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
      out->push_back(static_cast<char>(0x80 | (c & 0x3F)));
    }
  }

  bool Hex4(uint32_t* out) {
    if (end - p < 4) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
      char c = *p++;
      v <<= 4;
      if (c >= '0' && c <= '9') v |= c - '0';
      else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
      else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
      else return false;
    }
    *out = v;
    return true;
  }

  bool String(std::string* out) {
    ++p;  // "
    while (p < end && *p != '"') {
      char c = *p++;
      if (c != '\\') {
        out->push_back(c);
        continue;
      }
      if (p >= end) return false;
      char e = *p++;
      switch (e) {
        case '"': out->push_back('"'); break;
        case '\\': out->push_back('\\'); break;
        case '/': out->push_back('/'); break;
        case 'b': out->push_back('\b'); break;
        case 'f': out->push_back('\f'); break;
        case 'n': out->push_back('\n'); break;
        case 'r': out->push_back('\r'); break;
        case 't': out->push_back('\t'); break;
        case 'u': {
          uint32_t c1 = 0;
          if (!Hex4(&c1)) return false;
          if (c1 >= 0xD800 && c1 < 0xDC00 && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
            const char* save = p;
            p += 2;
            uint32_t c2 = 0;
            if (Hex4(&c2) && c2 >= 0xDC00 && c2 < 0xE000) {
              c1 = 0x10000 + ((c1 - 0xD800) << 10) + (c2 - 0xDC00);
            } else {
              p = save;
            }
          }
          Utf8(c1, out);
          break;
        }
        default:
          return false;
      }
    }
    if (p >= end) return false;
    ++p;  // "
    return true;
  }

  bool Literal(const char* word) {
    size_t n = strlen(word);
    if (static_cast<size_t>(end - p) < n || memcmp(p, word, n) != 0) return false;
    p += n;
    return true;
  }

  bool Parse(Value* out) {
    if (++depth > 200) return false;
    Space();
    if (p >= end) return false;
    bool ok = true;
    switch (*p) {
      case '{': {
        ++p;
        *out = Value::Object();
        Space();
        if (p < end && *p == '}') {
          ++p;
          break;
        }
        for (;;) {
          Space();
          if (p >= end || *p != '"') return false;
          std::string key;
          if (!String(&key)) return false;
          Space();
          if (p >= end || *p != ':') return false;
          ++p;
          Value v;
          if (!Parse(&v)) return false;
          out->Set(std::move(key), std::move(v));
          Space();
          if (p < end && *p == ',') {
            ++p;
            continue;
          }
          if (p < end && *p == '}') {
            ++p;
            break;
          }
          return false;
        }
        break;
      }
      case '[': {
        ++p;
        *out = Value::Array();
        Space();
        if (p < end && *p == ']') {
          ++p;
          break;
        }
        for (;;) {
          Value v;
          if (!Parse(&v)) return false;
          out->Push(std::move(v));
          Space();
          if (p < end && *p == ',') {
            ++p;
            continue;
          }
          if (p < end && *p == ']') {
            ++p;
            break;
          }
          return false;
        }
        break;
      }
      case '"': {
        std::string s;
        ok = String(&s);
        *out = Value::String(std::move(s));
        break;
      }
      case 't':
        ok = Literal("true");
        *out = Value::Bool(true);
        break;
      case 'f':
        ok = Literal("false");
        *out = Value::Bool(false);
        break;
      case 'n':
        ok = Literal("null");
        *out = Value();
        break;
      default: {
        char buffer[64];
        size_t n = 0;
        while (p < end && n < sizeof(buffer) - 1 &&
               (strchr("+-.eE", *p) || (*p >= '0' && *p <= '9'))) {
          buffer[n++] = *p++;
        }
        buffer[n] = 0;
        if (!n) return false;
        char* stop = nullptr;
        double d = strtod(buffer, &stop);
        if (stop != buffer + n) return false;
        *out = Value::Number(d);
        break;
      }
    }
    --depth;
    return ok;
  }
};

}  // namespace

bool Parse(const char* text, size_t size, Value* out) {
  Parser parser{text, text + size};
  if (!parser.Parse(out)) return false;
  parser.Space();
  return parser.p == parser.end;
}

void Quote(const std::string& s, std::string* out) {
  out->push_back('"');
  for (unsigned char c : s) {
    switch (c) {
      case '"': out->append("\\\""); break;
      case '\\': out->append("\\\\"); break;
      case '\n': out->append("\\n"); break;
      case '\r': out->append("\\r"); break;
      case '\t': out->append("\\t"); break;
      default:
        if (c < 0x20) {
          char buffer[8];
          snprintf(buffer, sizeof(buffer), "\\u%04x", c);
          out->append(buffer);
        } else {
          out->push_back(static_cast<char>(c));
        }
    }
  }
  out->push_back('"');
}

void Write(const Value& value, std::string* out) {
  switch (value.type()) {
    case Value::kNull:
      out->append("null");
      break;
    case Value::kBool:
      out->append(value.boolean() ? "true" : "false");
      break;
    case Value::kNumber: {
      double d = value.number();
      char buffer[40];
      if (!isfinite(d)) {
        out->append("null");
      } else if (d == floor(d) && fabs(d) < 9007199254740992.0) {
        snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(d));
        out->append(buffer);
      } else {
        snprintf(buffer, sizeof(buffer), "%.17g", d);
        out->append(buffer);
      }
      break;
    }
    case Value::kString:
      Quote(value.string(), out);
      break;
    case Value::kArray: {
      out->push_back('[');
      bool first = true;
      for (const Value& item : value.items()) {
        if (!first) out->push_back(',');
        first = false;
        Write(item, out);
      }
      out->push_back(']');
      break;
    }
    case Value::kObject: {
      out->push_back('{');
      bool first = true;
      for (const auto& member : value.members()) {
        if (!first) out->push_back(',');
        first = false;
        Quote(member.first, out);
        out->push_back(':');
        Write(member.second, out);
      }
      out->push_back('}');
      break;
    }
  }
}

std::string Write(const Value& value) {
  std::string out;
  Write(value, &out);
  return out;
}

}  // namespace vw_json
