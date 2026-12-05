#include "gnap/json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace gnap::json {
namespace {

void appendEscaped(std::string& out, const std::string& s) {
  out.push_back('"');
  for (std::size_t i = 0; i < s.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out.push_back(static_cast<char>(c));
        }
    }
  }
  out.push_back('"');
}

void serialize(const Value& v, std::string& out, int indent, int level) {
  const int pad = indent > 0 ? level * indent : 0;
  const int child_pad = indent > 0 ? (level + 1) * indent : 0;
  switch (v.type) {
    case Type::Null:
      out += "null";
      break;
    case Type::Bool:
      out += v.boolValue() ? "true" : "false";
      break;
    case Type::Number:
      if (v.isIntegerNumber()) {
        out += std::to_string(v.intValue());
      } else {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.17g", v.numberValue());
        out += buf;
      }
      break;
    case Type::String:
      appendEscaped(out, v.stringValue());
      break;
    case Type::Array: {
      const auto& items = v.arrayItems();
      if (items.empty()) {
        out += "[]";
        break;
      }
      out.push_back('[');
      for (std::size_t i = 0; i < items.size(); ++i) {
        if (indent > 0) {
          out.push_back('\n');
          out.append(child_pad, ' ');
        }
        serialize(items[i], out, indent, level + 1);
        if (i + 1 < items.size()) out.push_back(',');
      }
      if (indent > 0) {
        out.push_back('\n');
        out.append(pad, ' ');
      }
      out.push_back(']');
      break;
    }
    case Type::Object: {
      const auto& members = v.objectMembers();
      if (members.empty()) {
        out += "{}";
        break;
      }
      out.push_back('{');
      for (std::size_t i = 0; i < members.size(); ++i) {
        if (indent > 0) {
          out.push_back('\n');
          out.append(child_pad, ' ');
        }
        appendEscaped(out, members[i].first);
        out.push_back(':');
        if (indent > 0) out.push_back(' ');
        serialize(members[i].second, out, indent, level + 1);
        if (i + 1 < members.size()) out.push_back(',');
      }
      if (indent > 0) {
        out.push_back('\n');
        out.append(pad, ' ');
      }
      out.push_back('}');
      break;
    }
  }
}

class Parser {
public:
  Parser(const std::string& text) : text_(text) {}

  bool parseDocument(Value& out, std::string& error) {
    skipWhitespace();
    if (pos_ >= text_.size()) {
      error = "empty JSON document";
      return false;
    }
    Value v;
    if (!parseValue(v, error)) return false;
    skipWhitespace();
    if (pos_ != text_.size()) {
      error = "trailing characters at offset " + std::to_string(pos_);
      return false;
    }
    out = std::move(v);
    return true;
  }

private:
  void skipWhitespace() {
    while (pos_ < text_.size()) {
      const char c = text_[pos_];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  bool fail(std::string& error, const std::string& msg) {
    error = msg + " at offset " + std::to_string(pos_);
    return false;
  }

  bool parseValue(Value& out, std::string& error) {
    skipWhitespace();
    if (pos_ >= text_.size()) return fail(error, "unexpected end of input");
    const char c = text_[pos_];
    if (c == '{') return parseObject(out, error);
    if (c == '[') return parseArray(out, error);
    if (c == '"') {
      std::string s;
      if (!parseString(s, error)) return false;
      out = Value::string(std::move(s));
      return true;
    }
    if (c == 't' || c == 'f') return parseBool(out, error);
    if (c == 'n') return parseNull(out, error);
    if (c == '-' || (c >= '0' && c <= '9')) return parseNumber(out, error);
    return fail(error, std::string("unexpected character '") + c + "'");
  }

  bool parseBool(Value& out, std::string& error) {
    if (text_.compare(pos_, 4, "true") == 0) {
      pos_ += 4;
      out = Value::boolean(true);
      return true;
    }
    if (text_.compare(pos_, 5, "false") == 0) {
      pos_ += 5;
      out = Value::boolean(false);
      return true;
    }
    return fail(error, "invalid boolean literal");
  }

  bool parseNull(Value& out, std::string& error) {
    if (text_.compare(pos_, 4, "null") == 0) {
      pos_ += 4;
      out = Value::null();
      return true;
    }
    return fail(error, "invalid null literal");
  }

  bool parseNumber(Value& out, std::string& error) {
    const std::size_t start = pos_;
    if (text_[pos_] == '-') ++pos_;
    while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
      ++pos_;
    }
    bool is_float = false;
    if (pos_ < text_.size() && text_[pos_] == '.') {
      is_float = true;
      ++pos_;
      if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') {
        return fail(error, "invalid fractional number");
      }
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
        ++pos_;
      }
    }
    if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
      is_float = true;
      ++pos_;
      if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) {
        ++pos_;
      }
      if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') {
        return fail(error, "invalid exponent");
      }
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
        ++pos_;
      }
    }
    const std::string token = text_.substr(start, pos_ - start);
    if (!is_float) {
      try {
        std::size_t consumed = 0;
        const long long v = std::stoll(token, &consumed, 10);
        if (consumed != token.size()) return fail(error, "invalid integer");
        out = Value::integer(static_cast<std::int64_t>(v));
        return true;
      } catch (...) {
        // Fall through to double for out-of-range integers.
      }
    }
    try {
      out = Value::number(std::stod(token));
      return true;
    } catch (...) {
      return fail(error, "invalid number " + token);
    }
  }

  static int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  }

  bool parseString(std::string& out, std::string& error) {
    ++pos_;  // opening quote
    while (pos_ < text_.size()) {
      const char c = text_[pos_++];
      if (c == '"') return true;
      if (c == '\\') {
        if (pos_ >= text_.size()) return fail(error, "unterminated escape");
        const char esc = text_[pos_++];
        switch (esc) {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'b': out.push_back('\b'); break;
          case 'f': out.push_back('\f'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          case 'u': {
            if (pos_ + 4 > text_.size()) {
              return fail(error, "invalid \\u escape");
            }
            int code = 0;
            for (int i = 0; i < 4; ++i) {
              const int h = hexValue(text_[pos_++]);
              if (h < 0) return fail(error, "invalid hex in \\u escape");
              code = (code << 4) | h;
            }
            if (code >= 0xd800 && code <= 0xdbff) {
              // High surrogate: expect \u low surrogate.
              if (pos_ + 6 <= text_.size() && text_[pos_] == '\\' &&
                  text_[pos_ + 1] == 'u') {
                pos_ += 2;
                int low = 0;
                for (int i = 0; i < 4; ++i) {
                  const int h = hexValue(text_[pos_++]);
                  if (h < 0) return fail(error, "invalid low surrogate");
                  low = (low << 4) | h;
                }
                if (low < 0xdc00 || low > 0xdfff) {
                  return fail(error, "invalid surrogate pair");
                }
                const unsigned cp =
                    0x10000 + ((static_cast<unsigned>(code) - 0xd800u) << 10) +
                    (static_cast<unsigned>(low) - 0xdc00u);
                appendUtf8(out, cp);
              } else {
                return fail(error, "missing low surrogate");
              }
            } else if (code >= 0xdc00 && code <= 0xdfff) {
              return fail(error, "unexpected low surrogate");
            } else {
              appendUtf8(out, static_cast<unsigned>(code));
            }
            break;
          }
          default:
            return fail(error, std::string("invalid escape '\\") + esc + "'");
        }
      } else {
        out.push_back(c);
      }
    }
    return fail(error, "unterminated string");
  }

  static void appendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else if (cp < 0x10000) {
      out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else {
      out.push_back(static_cast<char>(0xf0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    }
  }

  bool parseArray(Value& out, std::string& error) {
    ++pos_;  // [
    Value arr = Value::array();
    skipWhitespace();
    if (pos_ < text_.size() && text_[pos_] == ']') {
      ++pos_;
      out = std::move(arr);
      return true;
    }
    while (true) {
      Value item;
      if (!parseValue(item, error)) return false;
      arr.push(std::move(item));
      skipWhitespace();
      if (pos_ >= text_.size()) return fail(error, "unterminated array");
      if (text_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (text_[pos_] == ']') {
        ++pos_;
        out = std::move(arr);
        return true;
      }
      return fail(error, "expected ',' or ']' in array");
    }
  }

  bool parseObject(Value& out, std::string& error) {
    ++pos_;  // {
    Value obj = Value::object();
    skipWhitespace();
    if (pos_ < text_.size() && text_[pos_] == '}') {
      ++pos_;
      out = std::move(obj);
      return true;
    }
    while (true) {
      skipWhitespace();
      if (pos_ >= text_.size() || text_[pos_] != '"') {
        return fail(error, "expected string key in object");
      }
      std::string key;
      if (!parseString(key, error)) return false;
      skipWhitespace();
      if (pos_ >= text_.size() || text_[pos_] != ':') {
        return fail(error, "expected ':' after object key");
      }
      ++pos_;
      Value val;
      if (!parseValue(val, error)) return false;
      obj.set(std::move(key), std::move(val));
      skipWhitespace();
      if (pos_ >= text_.size()) return fail(error, "unterminated object");
      if (text_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (text_[pos_] == '}') {
        ++pos_;
        out = std::move(obj);
        return true;
      }
      return fail(error, "expected ',' or '}' in object");
    }
  }

  const std::string& text_;
  std::size_t pos_ = 0;
};

}  // namespace

Value Value::null() {
  Value v;
  v.type = Type::Null;
  return v;
}

Value Value::boolean(bool v) {
  Value out;
  out.type = Type::Bool;
  out.bool_ = v;
  return out;
}

Value Value::integer(std::int64_t v) {
  Value out;
  out.type = Type::Number;
  out.integer_ = true;
  out.int_ = v;
  return out;
}

Value Value::number(double v) {
  Value out;
  out.type = Type::Number;
  out.integer_ = false;
  out.double_ = v;
  return out;
}

Value Value::string(std::string v) {
  Value out;
  out.type = Type::String;
  out.string_ = std::move(v);
  return out;
}

Value Value::array() {
  Value out;
  out.type = Type::Array;
  return out;
}

Value Value::object() {
  Value out;
  out.type = Type::Object;
  return out;
}

bool Value::boolValue(bool fallback) const {
  return type == Type::Bool ? bool_ : fallback;
}

std::int64_t Value::intValue(std::int64_t fallback) const {
  if (type != Type::Number) return fallback;
  return integer_ ? int_ : static_cast<std::int64_t>(double_);
}

double Value::numberValue(double fallback) const {
  if (type != Type::Number) return fallback;
  return integer_ ? static_cast<double>(int_) : double_;
}

const std::string& Value::stringValue() const {
  static const std::string empty;
  return type == Type::String ? string_ : empty;
}

std::string Value::asString(const std::string& fallback) const {
  if (type == Type::String) return string_;
  if (type == Type::Bool) return bool_ ? "true" : "false";
  if (type == Type::Number) {
    return integer_ ? std::to_string(int_) : std::to_string(double_);
  }
  return fallback;
}

void Value::push(Value v) {
  if (type != Type::Array) {
    type = Type::Array;
    items_.clear();
  }
  items_.push_back(std::move(v));
}

void Value::set(const std::string& key, Value v) {
  if (type != Type::Object) {
    type = Type::Object;
    members_.clear();
  }
  for (auto& member : members_) {
    if (member.first == key) {
      member.second = std::move(v);
      return;
    }
  }
  members_.emplace_back(key, std::move(v));
}

bool Value::has(const std::string& key) const {
  return find(key) != nullptr;
}

const Value* Value::find(const std::string& key) const {
  if (type != Type::Object) return nullptr;
  for (const auto& member : members_) {
    if (member.first == key) return &member.second;
  }
  return nullptr;
}

Value* Value::find(const std::string& key) {
  return const_cast<Value*>(static_cast<const Value*>(this)->find(key));
}

const Value* Value::at(std::size_t index) const {
  if (type != Type::Array || index >= items_.size()) return nullptr;
  return &items_[index];
}

std::string Value::dump() const {
  std::string out;
  serialize(*this, out, 0, 0);
  return out;
}

std::string Value::dumpPretty(int indent) const {
  std::string out;
  serialize(*this, out, indent, 0);
  return out;
}

bool Value::parse(const std::string& text, Value& out, std::string& error) {
  Parser parser(text);
  return parser.parseDocument(out, error);
}

Value parseOrNull(const std::string& text, std::string* error) {
  Value v;
  std::string local_error;
  if (!Value::parse(text, v, local_error)) {
    if (error) *error = local_error;
    return Value::null();
  }
  return v;
}

std::string percentDecode(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (c == '+') {
      out.push_back(' ');
    } else if (c == '%' && i + 2 < s.size()) {
      auto hex = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
      };
      const int hi = hex(s[i + 1]);
      const int lo = hex(s[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
      } else {
        out.push_back(c);
      }
    } else {
      out.push_back(c);
    }
  }
  return out;
}

std::string percentEncode(const std::string& s) {
  static const char* hex_digits = "0123456789ABCDEF";
  std::string out;
  out.reserve(s.size() * 3);
  for (unsigned char c : s) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
        c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(hex_digits[(c >> 4) & 0x0f]);
      out.push_back(hex_digits[c & 0x0f]);
    }
  }
  return out;
}

std::vector<std::pair<std::string, std::string>> parseQuery(
    const std::string& query) {
  std::vector<std::pair<std::string, std::string>> params;
  std::size_t start = 0;
  while (start <= query.size()) {
    const std::size_t amp = query.find('&', start);
    const std::string pair =
        query.substr(start, amp == std::string::npos ? std::string::npos
                                                       : amp - start);
    if (!pair.empty()) {
      const std::size_t eq = pair.find('=');
      const std::string key = percentDecode(
          eq == std::string::npos ? pair : pair.substr(0, eq));
      const std::string value =
          eq == std::string::npos ? std::string()
                                  : percentDecode(pair.substr(eq + 1));
      params.emplace_back(key, value);
    }
    if (amp == std::string::npos) break;
    start = amp + 1;
  }
  return params;
}

}  // namespace gnap::json
