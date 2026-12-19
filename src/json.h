// Minimal JSON reader/writer helpers for the plugin (no third-party deps).
#ifndef RIME_AI_CANDIDATE_JSON_H_
#define RIME_AI_CANDIDATE_JSON_H_

#include <map>
#include <string>
#include <vector>

namespace aic {

struct JsonValue {
  enum class Type { kNull, kBool, kNumber, kString, kArray, kObject };

  Type type = Type::kNull;
  bool bool_value = false;
  double number_value = 0.0;
  std::string string_value;
  std::vector<JsonValue> array_value;
  std::map<std::string, JsonValue> object_value;

  bool IsNull() const { return type == Type::kNull; }
  bool IsString() const { return type == Type::kString; }
  bool IsArray() const { return type == Type::kArray; }
  bool IsObject() const { return type == Type::kObject; }

  // Object member lookup; returns nullptr when this is not an object or the
  // key is missing.
  const JsonValue* Find(const std::string& key) const;

  // Convenience accessors for nested object paths ("choices/0/message/content"
  // uses numeric segments for arrays).
  const JsonValue* FindPath(const std::string& slash_path) const;

  // Returns a string member, or `fallback` if absent / not a string.
  std::string GetString(const std::string& key,
                        const std::string& fallback = std::string()) const;
};

// Parses a complete JSON document. On failure returns false and fills `error`.
bool ParseJson(const std::string& text,
               JsonValue* out,
               std::string* error = nullptr);

// Escapes `raw` (UTF-8) into the contents of a JSON string literal (without
// the surrounding quotes).
std::string JsonEscape(const std::string& raw);

// Serializes a JsonValue back to JSON text (used for the local memory file).
std::string JsonStringify(const JsonValue& value, int indent = 2);

}  // namespace aic

#endif  // RIME_AI_CANDIDATE_JSON_H_
