#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Minimal JSON loader for config files.
// Supports: object, bool, number, string, null (arrays are not supported).
class ConfigLoader {
 public:
  struct Value {
    enum class Type {
      kNull,
      kBool,
      kNumber,
      kString,
      kObject,
    };

    struct Entry {
      std::string key;
      std::unique_ptr<Value> value;
    };

    Type type = Type::kNull;
    bool bool_value = false;
    double number_value = 0.0;
    std::string string_value;
    std::vector<Entry> object_values;
  };

  bool Parse(const std::string& text, std::string* error);
  const Value& root() const { return root_; }
  const std::vector<std::string>& warnings() const { return warnings_; }

  static std::string NormalizeKey(const std::string& key);

  const Value* FindValue(const Value& obj,
                         const std::string& key,
                         std::string* matched_key) const;

  bool GetObject(const Value& obj,
                 const std::string& key,
                 const Value** out,
                 const std::string& context) const;
  bool GetBool(const Value& obj,
               const std::string& key,
               bool* out,
               const std::string& context) const;
  bool GetInt(const Value& obj,
              const std::string& key,
              int* out,
              const std::string& context) const;
  bool GetUInt32(const Value& obj,
                 const std::string& key,
                 std::uint32_t* out,
                 const std::string& context) const;
  bool GetDouble(const Value& obj,
                 const std::string& key,
                 double* out,
                 const std::string& context) const;
  bool GetString(const Value& obj,
                 const std::string& key,
                 std::string* out,
                 const std::string& context) const;

  void WarnUnknownKeys(const Value& obj,
                       const std::vector<std::string>& known_keys,
                       const std::string& context) const;

  // Minimal self-check sample (not executed by default).
  static void SelfCheckExample();

 private:
  void AddWarning(const std::string& message) const;

  Value root_;
  mutable std::vector<std::string> warnings_;
};
