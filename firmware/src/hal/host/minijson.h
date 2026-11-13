// Tiny JSON reader/writer helpers for the host HALs (kv file, net fixtures). Host only.
// ponytail: small tolerant parser, no \u surrogate pairs and no depth limit; fine for test fixtures, swap for ArduinoJson if inputs become untrusted.
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>

namespace minijson {

struct Value {
  enum Type { Null, Bool, Num, Str, Arr, Obj } t = Null;
  bool b = false;
  double n = 0;
  std::string s;
  std::vector<Value> a;           // Arr items, or Obj values
  std::vector<std::string> keys;  // Obj keys, parallel to a
  const Value* get(const std::string& k) const {
    for (size_t i = 0; i < keys.size(); i++)
      if (keys[i] == k) return &a[i];
    return nullptr;
  }
};

struct Parser {
  const std::string& x;
  size_t i = 0;
  explicit Parser(const std::string& text) : x(text) {}
  void ws() {
    while (i < x.size() && (x[i] == ' ' || x[i] == '\t' || x[i] == '\n' || x[i] == '\r')) i++;
  }
  static void utf8(std::string& o, unsigned c) {
    if (c < 0x80) {
      o += (char)c;
    } else if (c < 0x800) {
      o += (char)(0xC0 | (c >> 6));
      o += (char)(0x80 | (c & 0x3F));
    } else {
      o += (char)(0xE0 | (c >> 12));
      o += (char)(0x80 | ((c >> 6) & 0x3F));
      o += (char)(0x80 | (c & 0x3F));
    }
  }
  bool str(std::string& o) {
    if (i >= x.size() || x[i] != '"') return false;
    i++;
    while (i < x.size() && x[i] != '"') {
      char c = x[i++];
      if (c != '\\') {
        o += c;
        continue;
      }
      if (i >= x.size()) return false;
      char e = x[i++];
      switch (e) {
        case 'n': o += '\n'; break;
        case 't': o += '\t'; break;
        case 'r': o += '\r'; break;
        case 'b': o += '\b'; break;
        case 'f': o += '\f'; break;
        case 'u': {
          if (i + 4 > x.size()) return false;
          unsigned v = (unsigned)strtoul(x.substr(i, 4).c_str(), nullptr, 16);
          i += 4;
          utf8(o, v);
          break;
        }
        default: o += e; break;  // " \ /
      }
    }
    if (i >= x.size()) return false;
    i++;
    return true;
  }
  bool value(Value& v) {
    ws();
    if (i >= x.size()) return false;
    char c = x[i];
    if (c == '{') {
      v.t = Value::Obj;
      i++;
      ws();
      if (i < x.size() && x[i] == '}') return i++, true;
      for (;;) {
        ws();
        std::string k;
        if (!str(k)) return false;
        ws();
        if (i >= x.size() || x[i] != ':') return false;
        i++;
        Value child;
        if (!value(child)) return false;
        v.keys.push_back(k);
        v.a.push_back(child);
        ws();
        if (i < x.size() && x[i] == ',') {
          i++;
          continue;
        }
        if (i < x.size() && x[i] == '}') return i++, true;
        return false;
      }
    }
    if (c == '[') {
      v.t = Value::Arr;
      i++;
      ws();
      if (i < x.size() && x[i] == ']') return i++, true;
      for (;;) {
        Value child;
        if (!value(child)) return false;
        v.a.push_back(child);
        ws();
        if (i < x.size() && x[i] == ',') {
          i++;
          continue;
        }
        if (i < x.size() && x[i] == ']') return i++, true;
        return false;
      }
    }
    if (c == '"') {
      v.t = Value::Str;
      return str(v.s);
    }
    if (x.compare(i, 4, "true") == 0) return v.t = Value::Bool, v.b = true, i += 4, true;
    if (x.compare(i, 5, "false") == 0) return v.t = Value::Bool, v.b = false, i += 5, true;
    if (x.compare(i, 4, "null") == 0) return v.t = Value::Null, i += 4, true;
    char* end = nullptr;
    v.n = strtod(x.c_str() + i, &end);
    if (end == x.c_str() + i) return false;
    v.t = Value::Num;
    i = (size_t)(end - x.c_str());
    return true;
  }
};

inline bool parse(const std::string& text, Value& out) {
  Parser p(text);
  if (!p.value(out)) return false;
  p.ws();
  return p.i == text.size();
}

inline std::string quote(const std::string& s) {
  std::string o = "\"";
  for (char c : s) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\t': o += "\\t"; break;
      case '\r': o += "\\r"; break;
      default:
        if ((unsigned char)c < 0x20) {
          char b[8];
          snprintf(b, sizeof b, "\\u%04x", (unsigned)(unsigned char)c);
          o += b;
        } else {
          o += c;
        }
    }
  }
  return o + "\"";
}

}  // namespace minijson
