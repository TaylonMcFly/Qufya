#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace aidu::config {

struct TomlValue;
using TomlTable = std::map<std::string, TomlValue, std::less<>>;
using TomlArray = std::vector<TomlValue>;

struct TomlValue {
    using Variant = std::variant<std::monostate, bool, int64_t, double, std::string, TomlArray, TomlTable>;
    Variant data;

    TomlValue() : data(std::monostate{}) {}
    explicit TomlValue(bool b) : data(b) {}
    explicit TomlValue(int64_t i) : data(i) {}
    explicit TomlValue(double d) : data(d) {}
    explicit TomlValue(std::string s) : data(std::move(s)) {}
    explicit TomlValue(TomlArray a) : data(std::move(a)) {}
    explicit TomlValue(TomlTable t) : data(std::move(t)) {}

    bool is_table() const { return std::holds_alternative<TomlTable>(data); }
    bool is_array() const { return std::holds_alternative<TomlArray>(data); }
    bool is_string() const { return std::holds_alternative<std::string>(data); }
    bool is_int() const { return std::holds_alternative<int64_t>(data); }
    bool is_double() const { return std::holds_alternative<double>(data); }
    bool is_bool() const { return std::holds_alternative<bool>(data); }

    const TomlTable* as_table() const { return std::get_if<TomlTable>(&data); }
    TomlTable* as_table() { return std::get_if<TomlTable>(&data); }
    const TomlArray* as_array() const { return std::get_if<TomlArray>(&data); }
    TomlArray* as_array() { return std::get_if<TomlArray>(&data); }

    std::string to_display_string() const;
};

struct TomlParseResult {
    bool ok = false;
    TomlTable root;
    std::string error;
    size_t error_line = 0;
};

TomlParseResult parse_toml(std::string_view text);
std::string serialize_toml(const TomlTable& root);
TomlParseResult parse_ini(std::string_view text);
std::string serialize_ini(const TomlTable& root);

const TomlValue* get_by_dotted_key(const TomlTable& root, std::string_view dotted_key);
bool set_by_dotted_key(TomlTable& root, std::string_view dotted_key, TomlValue value);
std::optional<TomlValue> parse_toml_literal(std::string_view raw);

} // namespace aidu::config
