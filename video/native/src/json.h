// 极简 JSON：解析 / 序列化，只服务启动器自身的配置与 IPC 数据。
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace qy {

class Json {
 public:
  enum class Type { Null, Bool, Number, String, Array, Object };

  Json() = default;
  Json(bool value) : type_(Type::Bool), bool_(value) {}
  Json(double value) : type_(Type::Number), num_(value) {}
  Json(int value) : type_(Type::Number), num_(value) {}
  Json(const char* value) : type_(Type::String), str_(value ? value : "") {}
  Json(std::string value) : type_(Type::String), str_(std::move(value)) {}

  static Json array() {
    Json value;
    value.type_ = Type::Array;
    return value;
  }

  static Json object() {
    Json value;
    value.type_ = Type::Object;
    return value;
  }

  Type type() const { return type_; }
  bool isNull() const { return type_ == Type::Null; }
  bool isObject() const { return type_ == Type::Object; }
  bool isArray() const { return type_ == Type::Array; }
  bool isString() const { return type_ == Type::String; }
  bool isNumber() const { return type_ == Type::Number; }

  // ---------------------------------------------------------------- 读取
  const Json* find(const std::string& key) const {
    if (type_ != Type::Object) return nullptr;
    for (const auto& pair : obj_) {
      if (pair.first == key) return &pair.second;
    }
    return nullptr;
  }

  Json* find(const std::string& key) {
    if (type_ != Type::Object) return nullptr;
    for (auto& pair : obj_) {
      if (pair.first == key) return &pair.second;
    }
    return nullptr;
  }

  std::string str(const std::string& fallback = std::string()) const {
    return type_ == Type::String ? str_ : fallback;
  }

  double num(double fallback = 0.0) const { return type_ == Type::Number ? num_ : fallback; }

  bool boolean(bool fallback = false) const { return type_ == Type::Bool ? bool_ : fallback; }

  bool has(const std::string& key) const { return find(key) != nullptr; }

  const std::vector<Json>& items() const { return arr_; }
  const std::vector<std::pair<std::string, Json>>& members() const { return obj_; }

  std::string strAt(const std::string& key, const std::string& fallback = std::string()) const {
    const Json* value = find(key);
    return value ? value->str(fallback) : fallback;
  }

  double numAt(const std::string& key, double fallback = 0.0) const {
    const Json* value = find(key);
    return value ? value->num(fallback) : fallback;
  }

  bool boolAt(const std::string& key, bool fallback = false) const {
    const Json* value = find(key);
    return value ? value->boolean(fallback) : fallback;
  }

  // ---------------------------------------------------------------- 写入
  Json& set(const std::string& key, Json value) {
    if (type_ != Type::Object) {
      type_ = Type::Object;
      obj_.clear();
    }
    for (auto& pair : obj_) {
      if (pair.first == key) {
        pair.second = std::move(value);
        return *this;
      }
    }
    obj_.emplace_back(key, std::move(value));
    return *this;
  }

  Json& setNull(const std::string& key) { return set(key, Json()); }

  Json& push(Json value) {
    if (type_ != Type::Array) {
      type_ = Type::Array;
      arr_.clear();
    }
    arr_.push_back(std::move(value));
    return *this;
  }

  // ---------------------------------------------------------------- 序列化
  std::string dump(int indent = 2) const {
    std::string out;
    write(out, indent, 0);
    return out;
  }

  // ---------------------------------------------------------------- 解析
  static Json parse(const std::string& text, bool* ok = nullptr) {
    Parser parser{text, 0};
    Json value = parser.parseValue();
    parser.skipSpace();
    bool good = !parser.error && parser.pos <= text.size();
    if (ok) *ok = good;
    if (!good) return Json();
    return value;
  }

 private:
  struct Parser {
    const std::string& text;
    size_t pos;
    bool error = false;

    void skipSpace() {
      while (pos < text.size()) {
        char c = text[pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
          ++pos;
        } else {
          break;
        }
      }
    }

    bool eat(char c) {
      skipSpace();
      if (pos < text.size() && text[pos] == c) {
        ++pos;
        return true;
      }
      return false;
    }

    Json parseValue() {
      skipSpace();
      if (pos >= text.size()) {
        error = true;
        return Json();
      }
      char c = text[pos];
      if (c == '{') return parseObject();
      if (c == '[') return parseArray();
      if (c == '"') return Json(parseString());
      if (c == 't') return parseLiteral("true", Json(true));
      if (c == 'f') return parseLiteral("false", Json(false));
      if (c == 'n') return parseLiteral("null", Json());
      return Json(parseNumber());
    }

    Json parseLiteral(const char* literal, Json value) {
      size_t length = std::string(literal).size();
      if (text.compare(pos, length, literal) != 0) {
        error = true;
        return Json();
      }
      pos += length;
      return value;
    }

    Json parseNumber() {
      skipSpace();
      size_t start = pos;
      while (pos < text.size()) {
        char c = text[pos];
        if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E') {
          ++pos;
        } else {
          break;
        }
      }
      if (start == pos) {
        error = true;
        return Json();
      }
      std::string token = text.substr(start, pos - start);
      return Json(std::strtod(token.c_str(), nullptr));
    }

    // \uXXXX 与代理对都转成 UTF-8
    static void appendUtf8(std::string& out, uint32_t code) {
      if (code < 0x80) {
        out.push_back(static_cast<char>(code));
      } else if (code < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (code >> 6)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
      } else if (code < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (code >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
      } else {
        out.push_back(static_cast<char>(0xF0 | (code >> 18)));
        out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
      }
    }

    uint32_t parseHex4() {
      uint32_t value = 0;
      for (int i = 0; i < 4; ++i) {
        if (pos >= text.size()) {
          error = true;
          return 0;
        }
        char c = text[pos++];
        value <<= 4;
        if (c >= '0' && c <= '9') {
          value |= static_cast<uint32_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
          value |= static_cast<uint32_t>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
          value |= static_cast<uint32_t>(c - 'A' + 10);
        } else {
          error = true;
          return 0;
        }
      }
      return value;
    }

    std::string parseString() {
      std::string out;
      if (!eat('"')) {
        error = true;
        return out;
      }
      while (pos < text.size()) {
        char c = text[pos++];
        if (c == '"') return out;
        if (c != '\\') {
          out.push_back(c);
          continue;
        }
        if (pos >= text.size()) break;
        char esc = text[pos++];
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
            uint32_t code = parseHex4();
            if (error) return out;
            if (code >= 0xD800 && code <= 0xDBFF && pos + 1 < text.size() && text[pos] == '\\' &&
                text[pos + 1] == 'u') {
              pos += 2;
              uint32_t low = parseHex4();
              if (error) return out;
              if (low >= 0xDC00 && low <= 0xDFFF) {
                /* 合法代理对：0x10000 + (high-0xD800)*0x400 + (low-0xDC00) */
                appendUtf8(out, 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00));
              } else {
                /* 高代理后面跟的不是低代理：不能对 low-0xDC00 做无符号减法（会下溢成垃圾字符），
                   原样输出两个码元 */
                appendUtf8(out, code);
                appendUtf8(out, low);
              }
            } else {
              appendUtf8(out, code);
            }
            break;
          }
          default: out.push_back(esc); break;
        }
      }
      error = true;
      return out;
    }

    Json parseObject() {
      Json value = Json::object();
      eat('{');
      skipSpace();
      if (eat('}')) return value;
      while (true) {
        skipSpace();
        std::string key = parseString();
        if (error) return Json();
        if (!eat(':')) {
          error = true;
          return Json();
        }
        value.set(key, parseValue());
        if (error) return Json();
        skipSpace();
        if (eat('}')) return value;
        if (!eat(',')) {
          error = true;
          return Json();
        }
      }
    }

    Json parseArray() {
      Json value = Json::array();
      eat('[');
      skipSpace();
      if (eat(']')) return value;
      while (true) {
        value.push(parseValue());
        if (error) return Json();
        skipSpace();
        if (eat(']')) return value;
        if (!eat(',')) {
          error = true;
          return Json();
        }
      }
    }
  };

  static std::string escape(const std::string& raw) {
    std::string out;
    out.reserve(raw.size() + 2);
    for (char c : raw) {
      switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        default:
          if (static_cast<unsigned char>(c) < 0x20) {
            char buffer[8];
            std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned>(c));
            out += buffer;
          } else {
            out.push_back(c);
          }
      }
    }
    return out;
  }

  static std::string numberText(double value) {
    if (std::isnan(value) || std::isinf(value)) return "null";
    if (value == static_cast<double>(static_cast<long long>(value)) && std::fabs(value) < 1e15) {
      char buffer[32];
      std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(value));
      return buffer;
    }
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%.10g", value);
    return buffer;
  }

  void write(std::string& out, int indent, int depth) const {
    const bool pretty = indent > 0;
    std::string pad = pretty ? std::string(static_cast<size_t>(indent) * depth, ' ') : std::string();
    std::string padInner =
        pretty ? std::string(static_cast<size_t>(indent) * (depth + 1), ' ') : std::string();

    switch (type_) {
      case Type::Null:
        out += "null";
        break;
      case Type::Bool:
        out += bool_ ? "true" : "false";
        break;
      case Type::Number:
        out += numberText(num_);
        break;
      case Type::String:
        out += "\"";
        out += escape(str_);
        out += "\"";
        break;
      case Type::Array: {
        if (arr_.empty()) {
          out += "[]";
          break;
        }
        out += "[";
        for (size_t i = 0; i < arr_.size(); ++i) {
          if (i) out += ",";
          if (pretty) out += "\n" + padInner;
          arr_[i].write(out, indent, depth + 1);
        }
        if (pretty) out += "\n" + pad;
        out += "]";
        break;
      }
      case Type::Object: {
        if (obj_.empty()) {
          out += "{}";
          break;
        }
        out += "{";
        for (size_t i = 0; i < obj_.size(); ++i) {
          if (i) out += ",";
          if (pretty) out += "\n" + padInner;
          out += "\"" + escape(obj_[i].first) + "\":" + (pretty ? " " : "");
          obj_[i].second.write(out, indent, depth + 1);
        }
        if (pretty) out += "\n" + pad;
        out += "}";
        break;
      }
    }
  }

  Type type_ = Type::Null;
  bool bool_ = false;
  double num_ = 0.0;
  std::string str_;
  std::vector<Json> arr_;
  std::vector<std::pair<std::string, Json>> obj_;
};

}  // namespace qy
