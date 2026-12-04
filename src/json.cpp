#include "acme/json.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace acme {

namespace {

struct Parser {
  const std::string& s;
  size_t pos = 0;
  std::string error;

  explicit Parser(const std::string& text) : s(text) {}

  [[noreturn]] void fail(const char* msg) {
    error = std::string(msg) + " at offset " + std::to_string(pos);
    throw ParseError{};
  }

  struct ParseError {};

  char peek() const { return pos < s.size() ? s[pos] : '\0'; }
  char get() { return pos < s.size() ? s[pos++] : '\0'; }
  bool eof() const { return pos >= s.size(); }

  void skipWs() {
    while (pos < s.size()) {
      char c = s[pos];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ++pos;
      else break;
    }
  }

  bool consumeLiteral(const char* lit) {
    size_t n = std::strlen(lit);
    if (s.compare(pos, n, lit) != 0) return false;
    pos += n;
    return true;
  }

  static int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  }

  unsigned readHex4() {
    unsigned value = 0;
    for (int i = 0; i < 4; ++i) {
      char c = get();
      int h = hexValue(c);
      if (h < 0) fail("invalid unicode escape");
      value = (value << 4) | static_cast<unsigned>(h);
    }
    return value;
  }

  static void appendUtf8(std::string& out, unsigned cp) {
    if (cp <= 0x7F) {
      out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }

  std::string parseString() {
    if (get() != '"') fail("expected string");
    std::string out;
    while (true) {
      char c = get();
      if (c == '\0') fail("unterminated string");
      if (c == '"') break;
      if (c == '\\') {
        char esc = get();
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
            unsigned cp = readHex4();
            if (cp >= 0xD800 && cp <= 0xDBFF) {
              if (get() != '\\' || get() != 'u') fail("invalid surrogate pair");
              unsigned lo = readHex4();
              if (lo < 0xDC00 || lo > 0xDFFF) fail("invalid low surrogate");
              cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
              fail("unpaired low surrogate");
            }
            appendUtf8(out, cp);
            break;
          }
          default: fail("invalid escape");
        }
      } else if (static_cast<unsigned char>(c) < 0x20) {
        fail("unescaped control character in string");
      } else {
        out.push_back(c);
      }
    }
    return out;
  }

  Json parseNumber() {
    size_t start = pos;
    bool isInteger = true;
    if (peek() == '-') get();
    if (peek() == '0') {
      get();
      if (std::isdigit(static_cast<unsigned char>(peek()))) fail("leading zero in number");
    } else if (peek() >= '1' && peek() <= '9') {
      while (std::isdigit(static_cast<unsigned char>(peek()))) get();
    } else {
      fail("invalid number");
    }
    if (peek() == '.') {
      isInteger = false;
      get();
      if (!std::isdigit(static_cast<unsigned char>(peek()))) fail("invalid fraction");
      while (std::isdigit(static_cast<unsigned char>(peek()))) get();
    }
    if (peek() == 'e' || peek() == 'E') {
      isInteger = false;
      get();
      if (peek() == '+' || peek() == '-') get();
      if (!std::isdigit(static_cast<unsigned char>(peek()))) fail("invalid exponent");
      while (std::isdigit(static_cast<unsigned char>(peek()))) get();
    }
    std::string token = s.substr(start, pos - start);
    if (isInteger) {
      try {
        size_t used = 0;
        long long v = std::stoll(token, &used, 10);
        if (used != token.size()) fail("invalid integer");
        return Json(static_cast<int64_t>(v));
      } catch (...) {
        return Json(std::stod(token));
      }
    }
    return Json(std::stod(token));
  }

  Json parseValue() {
    skipWs();
    char c = peek();
    if (c == '"') return Json(parseString());
    if (c == '{') return parseObject();
    if (c == '[') return parseArray();
    if (c == 't') {
      if (!consumeLiteral("true")) fail("invalid literal");
      return Json(true);
    }
    if (c == 'f') {
      if (!consumeLiteral("false")) fail("invalid literal");
      return Json(false);
    }
    if (c == 'n') {
      if (!consumeLiteral("null")) fail("invalid literal");
      return Json();
    }
    if (c == '-' || (c >= '0' && c <= '9')) return parseNumber();
    fail("unexpected character");
  }

  Json parseObject() {
    get();  // '{'
    Json obj = Json::object();
    skipWs();
    if (peek() == '}') { get(); return obj; }
    while (true) {
      skipWs();
      if (peek() != '"') fail("expected object key string");
      std::string key = parseString();
      skipWs();
      if (get() != ':') fail("expected ':' after object key");
      Json value = parseValue();
      obj.set(std::move(key), std::move(value));
      skipWs();
      char sep = get();
      if (sep == ',') continue;
      if (sep == '}') break;
      fail("expected ',' or '}' in object");
    }
    return obj;
  }

  Json parseArray() {
    get();  // '['
    Json arr = Json::array();
    skipWs();
    if (peek() == ']') { get(); return arr; }
    while (true) {
      arr.push(parseValue());
      skipWs();
      char sep = get();
      if (sep == ',') continue;
      if (sep == ']') break;
      fail("expected ',' or ']' in array");
    }
    return arr;
  }
};

void appendEscaped(std::string& out, const std::string& s) {
  out.push_back('"');
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[7];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out.push_back(static_cast<char>(c));
        }
    }
  }
  out.push_back('"');
}

}  // namespace

Json::Json() : type_(Type::Null) {}
Json::Json(bool value) : type_(Type::Bool), bool_(value) {}
Json::Json(int value) : type_(Type::Number), integer_(true), int_(value) {}
Json::Json(int64_t value) : type_(Type::Number), integer_(true), int_(value) {}
Json::Json(uint64_t value)
    : type_(Type::Number),
      integer_(value <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max())),
      int_(static_cast<int64_t>(value)) {}
Json::Json(double value) : type_(Type::Number), integer_(false), number_(value) {}
Json::Json(const char* value) : type_(Type::String), string_(value ? value : "") {}
Json::Json(std::string value) : type_(Type::String), string_(std::move(value)) {}
Json::Json(Array values) : type_(Type::Array), array_(std::move(values)) {}
Json::Json(Object members) : type_(Type::Object), object_(std::move(members)) {}

Json Json::object() { return Json(Object{}); }
Json Json::array() { return Json(Array{}); }

bool Json::asBool(bool fallback) const {
  return type_ == Type::Bool ? bool_ : fallback;
}

int64_t Json::asInt(int64_t fallback) const {
  if (type_ != Type::Number) return fallback;
  return integer_ ? int_ : static_cast<int64_t>(number_);
}

double Json::asDouble(double fallback) const {
  if (type_ != Type::Number) return fallback;
  return integer_ ? static_cast<double>(int_) : number_;
}

const std::string& Json::asString() const {
  static const std::string empty;
  return type_ == Type::String ? string_ : empty;
}

std::string Json::asStringOr(const std::string& fallback) const {
  return type_ == Type::String ? string_ : fallback;
}

const Json::Array& Json::asArray() const {
  static const Array empty;
  return type_ == Type::Array ? array_ : empty;
}
Json::Array& Json::asArray() {
  static Array empty;
  return type_ == Type::Array ? array_ : empty;
}

const Json::Object& Json::asObject() const {
  static const Object empty;
  return type_ == Type::Object ? object_ : empty;
}
Json::Object& Json::asObject() {
  static Object empty;
  return type_ == Type::Object ? object_ : empty;
}

bool Json::contains(const std::string& key) const { return find(key) != nullptr; }

const Json* Json::find(const std::string& key) const {
  if (type_ != Type::Object) return nullptr;
  for (const auto& member : object_) {
    if (member.first == key) return &member.second;
  }
  return nullptr;
}

Json* Json::find(const std::string& key) {
  return const_cast<Json*>(static_cast<const Json*>(this)->find(key));
}

Json& Json::set(const std::string& key, Json value) {
  if (type_ != Type::Object) {
    type_ = Type::Object;
    object_.clear();
  }
  for (auto& member : object_) {
    if (member.first == key) {
      member.second = std::move(value);
      return member.second;
    }
  }
  object_.emplace_back(key, std::move(value));
  return object_.back().second;
}

Json& Json::operator[](const std::string& key) {
  if (type_ != Type::Object) {
    type_ = Type::Object;
    object_.clear();
  }
  for (auto& member : object_) {
    if (member.first == key) return member.second;
  }
  object_.emplace_back(key, Json());
  return object_.back().second;
}

void Json::push(Json value) {
  if (type_ != Type::Array) {
    type_ = Type::Array;
    array_.clear();
  }
  array_.push_back(std::move(value));
}

void Json::writeTo(std::string& out, bool canonical) const {
  switch (type_) {
    case Type::Null: out += "null"; break;
    case Type::Bool: out += bool_ ? "true" : "false"; break;
    case Type::Number:
      if (integer_) {
        out += std::to_string(int_);
      } else {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.17g", number_);
        out += buf;
      }
      break;
    case Type::String: appendEscaped(out, string_); break;
    case Type::Array: {
      out.push_back('[');
      for (size_t i = 0; i < array_.size(); ++i) {
        if (i) out.push_back(',');
        array_[i].writeTo(out, canonical);
      }
      out.push_back(']');
      break;
    }
    case Type::Object: {
      out.push_back('{');
      if (canonical) {
        std::vector<const std::pair<std::string, Json>*> members;
        members.reserve(object_.size());
        for (const auto& m : object_) members.push_back(&m);
        std::sort(members.begin(), members.end(),
                  [](const auto* a, const auto* b) { return a->first < b->first; });
        for (size_t i = 0; i < members.size(); ++i) {
          if (i) out.push_back(',');
          appendEscaped(out, members[i]->first);
          out.push_back(':');
          members[i]->second.writeTo(out, true);
        }
      } else {
        for (size_t i = 0; i < object_.size(); ++i) {
          if (i) out.push_back(',');
          appendEscaped(out, object_[i].first);
          out.push_back(':');
          object_[i].second.writeTo(out, false);
        }
      }
      out.push_back('}');
      break;
    }
  }
}

std::string Json::dump() const {
  std::string out;
  out.reserve(64);
  writeTo(out, false);
  return out;
}

std::string Json::canonicalDump() const {
  std::string out;
  out.reserve(64);
  writeTo(out, true);
  return out;
}

Result<Json> Json::parse(const std::string& text) {
  Parser parser(text);
  try {
    Json value = parser.parseValue();
    parser.skipWs();
    if (!parser.eof()) {
      return Result<Json>::failure(fail(Err::MalformedJson, "trailing data after JSON value"));
    }
    return Result<Json>::success(std::move(value));
  } catch (const Parser::ParseError&) {
    return Result<Json>::failure(fail(Err::MalformedJson, parser.error));
  } catch (const std::exception& ex) {
    return Result<Json>::failure(fail(Err::MalformedJson, ex.what()));
  }
}

}  // namespace acme
