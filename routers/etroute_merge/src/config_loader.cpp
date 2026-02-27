#include "config_loader.h"

#include <cctype>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <utility>

namespace {
class Parser {
 public:
  explicit Parser(const std::string& text) : text_(text) {}

  bool Parse(ConfigLoader::Value* out, std::string* error) {
    SkipWhitespace();
    if (!ParseValue(out, error)) {
      return false;
    }
    SkipWhitespace();
    if (pos_ != text_.size()) {
      return SetError("Trailing characters", error);
    }
    return true;
  }

 private:
  bool ParseValue(ConfigLoader::Value* out, std::string* error) {
    SkipWhitespace();
    if (pos_ >= text_.size()) {
      return SetError("Unexpected end of input", error);
    }
    char c = text_[pos_];
    if (c == '{') {
      return ParseObject(out, error);
    }
    if (c == '"') {
      out->type = ConfigLoader::Value::Type::kString;
      return ParseString(&out->string_value, error);
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
      out->type = ConfigLoader::Value::Type::kNumber;
      return ParseNumber(&out->number_value, error);
    }
    if (StartsWith("true")) {
      out->type = ConfigLoader::Value::Type::kBool;
      out->bool_value = true;
      pos_ += 4;
      return true;
    }
    if (StartsWith("false")) {
      out->type = ConfigLoader::Value::Type::kBool;
      out->bool_value = false;
      pos_ += 5;
      return true;
    }
    if (StartsWith("null")) {
      out->type = ConfigLoader::Value::Type::kNull;
      pos_ += 4;
      return true;
    }
    return SetError("Unexpected character", error);
  }

  bool ParseObject(ConfigLoader::Value* out, std::string* error) {
  if (!Consume('{')) {
      return SetError("Expected '{'", error);
    }
    out->type = ConfigLoader::Value::Type::kObject;
    out->object_values.clear();

    SkipWhitespace();
    if (Consume('}')) {
      return true;
    }

    while (true) {
      SkipWhitespace();
      if (pos_ >= text_.size() || text_[pos_] != '"') {
        return SetError("Expected object key string", error);
      }
      std::string key;
      if (!ParseString(&key, error)) {
        return false;
      }
      SkipWhitespace();
      if (!Consume(':')) {
        return SetError("Expected ':' after key", error);
      }
      SkipWhitespace();
      ConfigLoader::Value value;
      if (!ParseValue(&value, error)) {
        return false;
      }
      ConfigLoader::Value::Entry entry;
      entry.key = std::move(key);
      entry.value = std::make_unique<ConfigLoader::Value>(std::move(value));
      out->object_values.push_back(std::move(entry));
      SkipWhitespace();
      if (Consume('}')) {
        return true;
      }
      if (!Consume(',')) {
        return SetError("Expected ',' or '}'", error);
      }
    }
  }

  bool ParseString(std::string* out, std::string* error) {
    if (!Consume('"')) {
      return SetError("Expected '\"'", error);
    }
    std::string result;
    while (pos_ < text_.size()) {
      char c = text_[pos_++];
      if (c == '"') {
        *out = std::move(result);
        return true;
      }
      if (c == '\\') {
        if (pos_ >= text_.size()) {
          return SetError("Incomplete escape sequence", error);
        }
        char esc = text_[pos_++];
        switch (esc) {
          case '"':
            result.push_back('"');
            break;
          case '\\':
            result.push_back('\\');
            break;
          case '/':
            result.push_back('/');
            break;
          case 'b':
            result.push_back('\b');
            break;
          case 'f':
            result.push_back('\f');
            break;
          case 'n':
            result.push_back('\n');
            break;
          case 'r':
            result.push_back('\r');
            break;
          case 't':
            result.push_back('\t');
            break;
          case 'u': {
            if (pos_ + 4 > text_.size()) {
              return SetError("Invalid unicode escape", error);
            }
            int code = 0;
            for (int i = 0; i < 4; ++i) {
              char h = text_[pos_++];
              int v = 0;
              if (h >= '0' && h <= '9') {
                v = h - '0';
              } else if (h >= 'a' && h <= 'f') {
                v = 10 + (h - 'a');
              } else if (h >= 'A' && h <= 'F') {
                v = 10 + (h - 'A');
              } else {
                return SetError("Invalid unicode escape", error);
              }
              code = (code << 4) | v;
            }
            if (code > 0x7F) {
              return SetError("Unicode escape out of ASCII range", error);
            }
            result.push_back(static_cast<char>(code));
            break;
          }
          default:
            return SetError("Invalid escape character", error);
        }
      } else {
        result.push_back(c);
      }
    }
    return SetError("Unterminated string", error);
  }

  bool ParseNumber(double* out, std::string* error) {
    const char* start = text_.c_str() + pos_;
    char* end = nullptr;
    double value = std::strtod(start, &end);
    if (end == start) {
      return SetError("Invalid number", error);
    }
    pos_ = static_cast<std::size_t>(end - text_.c_str());
    if (!std::isfinite(value)) {
      return SetError("Non-finite number", error);
    }
    *out = value;
    return true;
  }

  void SkipWhitespace() {
    while (pos_ < text_.size()) {
      char c = text_[pos_];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++pos_;
        continue;
      }
      break;
    }
  }

  bool Consume(char c) {
    if (pos_ < text_.size() && text_[pos_] == c) {
      ++pos_;
      return true;
    }
    return false;
  }

  bool StartsWith(const char* literal) const {
    std::size_t len = std::strlen(literal);
    return text_.compare(pos_, len, literal) == 0;
  }

  bool SetError(const std::string& message, std::string* error) {
    if (error) {
      *error = message + " at position " + std::to_string(pos_);
    }
    return false;
  }

  const std::string& text_;
  std::size_t pos_ = 0;
};

const char* TypeName(ConfigLoader::Value::Type type) {
  switch (type) {
    case ConfigLoader::Value::Type::kNull:
      return "null";
    case ConfigLoader::Value::Type::kBool:
      return "bool";
    case ConfigLoader::Value::Type::kNumber:
      return "number";
    case ConfigLoader::Value::Type::kString:
      return "string";
    case ConfigLoader::Value::Type::kObject:
      return "object";
  }
  return "unknown";
}

bool IsIntegral(double value) {
  return std::fabs(value - std::round(value)) < 1e-9;
}
}  // namespace

bool ConfigLoader::Parse(const std::string& text, std::string* error) {
  warnings_.clear();
  root_ = Value();
  Parser parser(text);
  return parser.Parse(&root_, error);
}

std::string ConfigLoader::NormalizeKey(const std::string& key) {
  std::string out;
  out.reserve(key.size());
  for (char c : key) {
    if (c == '_') {
      out.push_back('-');
    } else {
      out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
  }
  return out;
}

const ConfigLoader::Value* ConfigLoader::FindValue(const Value& obj,
                                                    const std::string& key,
                                                    std::string* matched_key) const {
  if (obj.type != Value::Type::kObject) {
    return nullptr;
  }
  std::string target = NormalizeKey(key);
  for (const auto& entry : obj.object_values) {
    if (NormalizeKey(entry.key) == target) {
      if (matched_key) {
        *matched_key = entry.key;
      }
      return entry.value.get();
    }
  }
  return nullptr;
}

bool ConfigLoader::GetObject(const Value& obj,
                             const std::string& key,
                             const Value** out,
                             const std::string& context) const {
  std::string matched;
  const Value* value = FindValue(obj, key, &matched);
  if (!value) {
    return false;
  }
  if (value->type != Value::Type::kObject) {
    std::string label = context.empty() ? matched : context;
    AddWarning("config type mismatch for " + label + ": expected object, got " +
               TypeName(value->type));
    return false;
  }
  if (out) {
    *out = value;
  }
  return true;
}

bool ConfigLoader::GetBool(const Value& obj,
                           const std::string& key,
                           bool* out,
                           const std::string& context) const {
  std::string matched;
  const Value* value = FindValue(obj, key, &matched);
  if (!value) {
    return false;
  }
  if (value->type == Value::Type::kBool) {
    if (out) *out = value->bool_value;
    return true;
  }
  if (value->type == Value::Type::kNumber && IsIntegral(value->number_value)) {
    if (std::fabs(value->number_value) < 1e-9) {
      if (out) *out = false;
      return true;
    }
    if (std::fabs(value->number_value - 1.0) < 1e-9) {
      if (out) *out = true;
      return true;
    }
  }
  std::string label = context.empty() ? matched : context;
  AddWarning("config type mismatch for " + label +
             ": expected bool (0/1), got " + TypeName(value->type));
  return false;
}

bool ConfigLoader::GetInt(const Value& obj,
                          const std::string& key,
                          int* out,
                          const std::string& context) const {
  std::string matched;
  const Value* value = FindValue(obj, key, &matched);
  if (!value) {
    return false;
  }
  if (value->type == Value::Type::kNumber && IsIntegral(value->number_value)) {
    double v = value->number_value;
    if (v >= static_cast<double>(std::numeric_limits<int>::min()) &&
        v <= static_cast<double>(std::numeric_limits<int>::max())) {
      if (out) *out = static_cast<int>(std::llround(v));
      return true;
    }
  }
  std::string label = context.empty() ? matched : context;
  AddWarning("config type mismatch for " + label + ": expected int, got " +
             TypeName(value->type));
  return false;
}

bool ConfigLoader::GetUInt32(const Value& obj,
                             const std::string& key,
                             std::uint32_t* out,
                             const std::string& context) const {
  std::string matched;
  const Value* value = FindValue(obj, key, &matched);
  if (!value) {
    return false;
  }
  if (value->type == Value::Type::kNumber && IsIntegral(value->number_value)) {
    double v = value->number_value;
    if (v >= 0.0 &&
        v <= static_cast<double>(std::numeric_limits<std::uint32_t>::max())) {
      if (out) *out = static_cast<std::uint32_t>(std::llround(v));
      return true;
    }
  }
  std::string label = context.empty() ? matched : context;
  AddWarning("config type mismatch for " + label + ": expected uint32, got " +
             TypeName(value->type));
  return false;
}

bool ConfigLoader::GetDouble(const Value& obj,
                             const std::string& key,
                             double* out,
                             const std::string& context) const {
  std::string matched;
  const Value* value = FindValue(obj, key, &matched);
  if (!value) {
    return false;
  }
  if (value->type == Value::Type::kNumber) {
    if (out) *out = value->number_value;
    return true;
  }
  std::string label = context.empty() ? matched : context;
  AddWarning("config type mismatch for " + label + ": expected number, got " +
             TypeName(value->type));
  return false;
}

bool ConfigLoader::GetString(const Value& obj,
                             const std::string& key,
                             std::string* out,
                             const std::string& context) const {
  std::string matched;
  const Value* value = FindValue(obj, key, &matched);
  if (!value) {
    return false;
  }
  if (value->type == Value::Type::kString) {
    if (out) *out = value->string_value;
    return true;
  }
  std::string label = context.empty() ? matched : context;
  AddWarning("config type mismatch for " + label + ": expected string, got " +
             TypeName(value->type));
  return false;
}

void ConfigLoader::WarnUnknownKeys(const Value& obj,
                                   const std::vector<std::string>& known_keys,
                                   const std::string& context) const {
  if (obj.type != Value::Type::kObject) {
    return;
  }
  std::vector<std::string> normalized;
  normalized.reserve(known_keys.size());
  for (const auto& key : known_keys) {
    normalized.push_back(NormalizeKey(key));
  }
  for (const auto& entry : obj.object_values) {
    std::string entry_norm = NormalizeKey(entry.key);
    bool known = false;
    for (const auto& key_norm : normalized) {
      if (entry_norm == key_norm) {
        known = true;
        break;
      }
    }
    if (!known) {
      std::string full_key = context.empty() ? entry.key : context + "." + entry.key;
      AddWarning("config unknown key: " + full_key);
    }
  }
}

void ConfigLoader::SelfCheckExample() {
  const char* kJson =
      "{"
      " \"flag\": true,"
      " \"count\": 3,"
      " \"ratio\": 1.25,"
      " \"name\": \"demo\","
      " \"nested\": {\"foo_bar\": 7}"
      "}";
  ConfigLoader loader;
  std::string error;
  if (!loader.Parse(kJson, &error)) {
    return;
  }
  bool flag = false;
  int count = 0;
  double ratio = 0.0;
  std::string name;
  const Value* nested = nullptr;
  loader.GetBool(loader.root(), "flag", &flag, "flag");
  loader.GetInt(loader.root(), "count", &count, "count");
  loader.GetDouble(loader.root(), "ratio", &ratio, "ratio");
  loader.GetString(loader.root(), "name", &name, "name");
  loader.GetObject(loader.root(), "nested", &nested, "nested");
  if (nested) {
    int foo = 0;
    loader.GetInt(*nested, "foo-bar", &foo, "nested.foo-bar");
    (void)foo;
  }
  (void)flag;
  (void)count;
  (void)ratio;
  (void)name;
  (void)nested;
}

void ConfigLoader::AddWarning(const std::string& message) const {
  warnings_.push_back(message);
}
