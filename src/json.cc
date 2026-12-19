#include "json.h"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace aic {

const JsonValue* JsonValue::Find(const std::string& key) const {
  if (type != Type::kObject) {
    return nullptr;
  }
  auto it = object_value.find(key);
  return it == object_value.end() ? nullptr : &it->second;
}

const JsonValue* JsonValue::FindPath(const std::string& slash_path) const {
  const JsonValue* current = this;
  size_t start = 0;
  while (current && start <= slash_path.size()) {
    size_t slash = slash_path.find('/', start);
    std::string part = slash_path.substr(
        start, slash == std::string::npos ? std::string::npos : slash - start);
    if (current->type == Type::kObject) {
      current = current->Find(part);
    } else if (current->type == Type::kArray) {
      if (part.empty()) {
        return nullptr;
      }
      char* end = nullptr;
      long index = std::strtol(part.c_str(), &end, 10);
      if (!end || *end != '\0' || index < 0 ||
          static_cast<size_t>(index) >= current->array_value.size()) {
        return nullptr;
      }
      current = &current->array_value[static_cast<size_t>(index)];
    } else {
      return nullptr;
    }
    if (slash == std::string::npos) {
      break;
    }
    start = slash + 1;
  }
  return current;
}

std::string JsonValue::GetString(const std::string& key,
                                 const std::string& fallback) const {
  const JsonValue* value = Find(key);
  if (!value || !value->IsString()) {
    return fallback;
  }
  return value->string_value;
}

namespace {

constexpr int kMaxDepth = 64;
constexpr size_t kMaxInputSize = 8 * 1024 * 1024;

class Parser {
 public:
  explicit Parser(const std::string& text) : text_(text) {}

  bool Parse(JsonValue* out, std::string* error) {
    SkipWhitespace();
    if (!ParseValue(out, 0, error)) {
      return false;
    }
    SkipWhitespace();
    if (pos_ != text_.size()) {
      if (error) {
        *error = "trailing characters at offset " + std::to_string(pos_);
      }
      return false;
    }
    return true;
  }

 private:
  void SkipWhitespace() {
    while (pos_ < text_.size()) {
      char c = text_[pos_];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  bool Fail(std::string* error, const std::string& message) {
    if (error) {
      *error = message + " at offset " + std::to_string(pos_);
    }
    return false;
  }

  bool ParseValue(JsonValue* out, int depth, std::string* error) {
    if (depth > kMaxDepth) {
      return Fail(error, "nesting too deep");
    }
    if (pos_ >= text_.size()) {
      return Fail(error, "unexpected end of input");
    }
    char c = text_[pos_];
    if (c == '{') {
      return ParseObject(out, depth, error);
    }
    if (c == '[') {
      return ParseArray(out, depth, error);
    }
    if (c == '"') {
      out->type = JsonValue::Type::kString;
      return ParseString(&out->string_value, error);
    }
    if (c == 't') {
      return ParseLiteral("true", JsonValue::Type::kBool, true, out, error);
    }
    if (c == 'f') {
      return ParseLiteral("false", JsonValue::Type::kBool, false, out, error);
    }
    if (c == 'n') {
      return ParseLiteral("null", JsonValue::Type::kNull, false, out, error);
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
      return ParseNumber(out, error);
    }
    return Fail(error, "unexpected character");
  }

  bool ParseLiteral(const char* literal,
                    JsonValue::Type type,
                    bool bool_value,
                    JsonValue* out,
                    std::string* error) {
    size_t length = std::strlen(literal);
    if (text_.compare(pos_, length, literal) != 0) {
      return Fail(error, "invalid literal");
    }
    pos_ += length;
    out->type = type;
    out->bool_value = bool_value;
    return true;
  }

  bool ParseNumber(JsonValue* out, std::string* error) {
    const char* begin = text_.c_str() + pos_;
    char* end = nullptr;
    errno = 0;
    double value = std::strtod(begin, &end);
    if (end == begin || errno == ERANGE || !std::isfinite(value)) {
      return Fail(error, "invalid number");
    }
    pos_ += static_cast<size_t>(end - begin);
    out->type = JsonValue::Type::kNumber;
    out->number_value = value;
    return true;
  }

  static void AppendUtf8(unsigned int cp, std::string* out) {
    if (cp <= 0x7F) {
      out->push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
      out->push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
      out->push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out->push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out->push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }

  bool ParseHex4(unsigned int* value, std::string* error) {
    if (pos_ + 4 > text_.size()) {
      return Fail(error, "truncated unicode escape");
    }
    unsigned int result = 0;
    for (int i = 0; i < 4; ++i) {
      char c = text_[pos_++];
      result <<= 4;
      if (c >= '0' && c <= '9') {
        result |= static_cast<unsigned int>(c - '0');
      } else if (c >= 'a' && c <= 'f') {
        result |= static_cast<unsigned int>(c - 'a' + 10);
      } else if (c >= 'A' && c <= 'F') {
        result |= static_cast<unsigned int>(c - 'A' + 10);
      } else {
        return Fail(error, "invalid unicode escape");
      }
    }
    *value = result;
    return true;
  }

  bool ParseString(std::string* out, std::string* error) {
    if (pos_ >= text_.size() || text_[pos_] != '"') {
      return Fail(error, "expected string");
    }
    ++pos_;
    out->clear();
    while (pos_ < text_.size()) {
      unsigned char c = static_cast<unsigned char>(text_[pos_++]);
      if (c == '"') {
        return true;
      }
      if (c == '\\') {
        if (pos_ >= text_.size()) {
          return Fail(error, "truncated escape");
        }
        char e = text_[pos_++];
        switch (e) {
          case '"':
            out->push_back('"');
            break;
          case '\\':
            out->push_back('\\');
            break;
          case '/':
            out->push_back('/');
            break;
          case 'b':
            out->push_back('\b');
            break;
          case 'f':
            out->push_back('\f');
            break;
          case 'n':
            out->push_back('\n');
            break;
          case 'r':
            out->push_back('\r');
            break;
          case 't':
            out->push_back('\t');
            break;
          case 'u': {
            unsigned int cp = 0;
            if (!ParseHex4(&cp, error)) {
              return false;
            }
            if (cp >= 0xD800 && cp <= 0xDBFF) {
              if (pos_ + 2 <= text_.size() && text_[pos_] == '\\' &&
                  text_[pos_ + 1] == 'u') {
                pos_ += 2;
                unsigned int low = 0;
                if (!ParseHex4(&low, error)) {
                  return false;
                }
                if (low >= 0xDC00 && low <= 0xDFFF) {
                  cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                } else {
                  cp = 0xFFFD;
                }
              } else {
                cp = 0xFFFD;
              }
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
              cp = 0xFFFD;
            }
            AppendUtf8(cp, out);
            break;
          }
          default:
            return Fail(error, "invalid escape");
        }
      } else if (c < 0x20) {
        return Fail(error, "unescaped control character");
      } else {
        out->push_back(static_cast<char>(c));
      }
    }
    return Fail(error, "unterminated string");
  }

  bool ParseArray(JsonValue* out, int depth, std::string* error) {
    out->type = JsonValue::Type::kArray;
    ++pos_;  // '['
    SkipWhitespace();
    if (pos_ < text_.size() && text_[pos_] == ']') {
      ++pos_;
      return true;
    }
    while (true) {
      SkipWhitespace();
      JsonValue item;
      if (!ParseValue(&item, depth + 1, error)) {
        return false;
      }
      out->array_value.push_back(std::move(item));
      SkipWhitespace();
      if (pos_ >= text_.size()) {
        return Fail(error, "unterminated array");
      }
      char c = text_[pos_++];
      if (c == ']') {
        return true;
      }
      if (c != ',') {
        return Fail(error, "expected ',' or ']'");
      }
    }
  }

  bool ParseObject(JsonValue* out, int depth, std::string* error) {
    out->type = JsonValue::Type::kObject;
    ++pos_;  // '{'
    SkipWhitespace();
    if (pos_ < text_.size() && text_[pos_] == '}') {
      ++pos_;
      return true;
    }
    while (true) {
      SkipWhitespace();
      std::string key;
      if (!ParseString(&key, error)) {
        return false;
      }
      SkipWhitespace();
      if (pos_ >= text_.size() || text_[pos_] != ':') {
        return Fail(error, "expected ':'");
      }
      ++pos_;
      SkipWhitespace();
      JsonValue value;
      if (!ParseValue(&value, depth + 1, error)) {
        return false;
      }
      out->object_value[std::move(key)] = std::move(value);
      SkipWhitespace();
      if (pos_ >= text_.size()) {
        return Fail(error, "unterminated object");
      }
      char c = text_[pos_++];
      if (c == '}') {
        return true;
      }
      if (c != ',') {
        return Fail(error, "expected ',' or '}'");
      }
    }
  }

  const std::string& text_;
  size_t pos_ = 0;
};

}  // namespace

bool ParseJson(const std::string& text,
               JsonValue* out,
               std::string* error) {
  if (!out) {
    return false;
  }
  *out = JsonValue();
  if (text.size() > kMaxInputSize) {
    if (error) {
      *error = "document too large";
    }
    return false;
  }
  Parser parser(text);
  return parser.Parse(out, error);
}

namespace {

void StringifyInto(const JsonValue& value, int indent, int depth,
                   std::string* out) {
  const std::string pad((depth + 1) * indent, ' ');
  const std::string close_pad(depth * indent, ' ');
  switch (value.type) {
    case JsonValue::Type::kNull:
      *out += "null";
      break;
    case JsonValue::Type::kBool:
      *out += value.bool_value ? "true" : "false";
      break;
    case JsonValue::Type::kNumber: {
      char buffer[64];
      std::snprintf(buffer, sizeof(buffer), "%.12g", value.number_value);
      *out += buffer;
      break;
    }
    case JsonValue::Type::kString:
      *out += "\"";
      *out += JsonEscape(value.string_value);
      *out += "\"";
      break;
    case JsonValue::Type::kArray: {
      if (value.array_value.empty()) {
        *out += "[]";
        break;
      }
      *out += "[\n";
      for (size_t i = 0; i < value.array_value.size(); ++i) {
        *out += pad;
        StringifyInto(value.array_value[i], indent, depth + 1, out);
        if (i + 1 < value.array_value.size()) {
          *out += ",";
        }
        *out += "\n";
      }
      *out += close_pad + "]";
      break;
    }
    case JsonValue::Type::kObject: {
      if (value.object_value.empty()) {
        *out += "{}";
        break;
      }
      *out += "{\n";
      size_t index = 0;
      for (const auto& item : value.object_value) {
        *out += pad + "\"" + JsonEscape(item.first) + "\": ";
        StringifyInto(item.second, indent, depth + 1, out);
        if (++index < value.object_value.size()) {
          *out += ",";
        }
        *out += "\n";
      }
      *out += close_pad + "}";
      break;
    }
  }
}

}  // namespace

std::string JsonStringify(const JsonValue& value, int indent) {
  std::string out;
  StringifyInto(value, indent, 0, &out);
  return out;
}

std::string JsonEscape(const std::string& raw) {
  std::string out;
  out.reserve(raw.size() + 16);
  for (unsigned char c : raw) {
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
          char buffer[8];
          std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
          out += buffer;
        } else {
          out.push_back(static_cast<char>(c));
        }
    }
  }
  return out;
}

}  // namespace aic
