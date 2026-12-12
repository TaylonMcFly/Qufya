#include "core/config_sync/toml_codec.hpp"

#include <cctype>
#include <charconv>
#include <sstream>
#include <set>
#include <iomanip>
#include <limits>

namespace aidu::config {

namespace {

std::string strip_comment(std::string_view line) {
    bool in_basic = false;
    bool in_lit = false;
    bool escaped = false;
    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (in_basic) {
            if (escaped) { escaped = false; continue; }
            if (c == '\\') { escaped = true; continue; }
            if (c == '"') in_basic = false;
        } else if (in_lit) {
            if (c == '\'') in_lit = false;
        } else {
            if (c == '"') in_basic = true;
            else if (c == '\'') in_lit = true;
            else if (c == '#') return std::string(line.substr(0, i));
        }
    }
    return std::string(line);
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

std::vector<std::string> split_dotted_key(std::string_view key) {
    std::vector<std::string> parts;
    size_t i = 0;
    while (i < key.size()) {
        while (i < key.size() && (std::isspace(static_cast<unsigned char>(key[i])) || key[i] == '.')) ++i;
        if (i >= key.size()) break;
        if (key[i] == '"' || key[i] == '\'') {
            char q = key[i++];
            std::string cur;
            while (i < key.size() && key[i] != q) {
                if (q == '"' && key[i] == '\\' && i + 1 < key.size()) {
                    ++i;
                    cur.push_back(key[i++]);
                } else {
                    cur.push_back(key[i++]);
                }
            }
            if (i < key.size()) ++i;
            parts.push_back(std::move(cur));
        } else {
            size_t start = i;
            while (i < key.size() && key[i] != '.' && !std::isspace(static_cast<unsigned char>(key[i]))) ++i;
            parts.emplace_back(key.substr(start, i - start));
        }
    }
    return parts;
}

bool parse_value_impl(std::string_view raw, size_t& pos, TomlValue& out, std::string& err);

void skip_ws(std::string_view s, size_t& pos) {
    while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos]))) ++pos;
}

bool parse_string(std::string_view s, size_t& pos, std::string& out, std::string& err) {
    char q = s[pos++];
    out.clear();
    if (q == '\'') {
        while (pos < s.size() && s[pos] != '\'') out.push_back(s[pos++]);
        if (pos >= s.size()) { err = "unterminated literal string"; return false; }
        ++pos;
        return true;
    }
    while (pos < s.size() && s[pos] != '"') {
        if (s[pos] == '\\') {
            ++pos;
            if (pos >= s.size()) { err = "dangling escape"; return false; }
            char e = s[pos++];
            switch (e) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case '\\': out.push_back('\\'); break;
                case '"': out.push_back('"'); break;
                default: out.push_back(e); break;
            }
        } else {
            out.push_back(s[pos++]);
        }
    }
    if (pos >= s.size()) { err = "unterminated basic string"; return false; }
    ++pos;
    return true;
}

bool parse_array(std::string_view s, size_t& pos, TomlArray& out, std::string& err) {
    ++pos; // '['
    out.clear();
    while (true) {
        skip_ws(s, pos);
        if (pos >= s.size()) { err = "unterminated array"; return false; }
        if (s[pos] == ']') { ++pos; return true; }
        TomlValue elem;
        if (!parse_value_impl(s, pos, elem, err)) return false;
        out.push_back(std::move(elem));
        skip_ws(s, pos);
        if (pos < s.size() && s[pos] == ',') {
            ++pos;
            continue;
        }
        if (pos < s.size() && s[pos] == ']') {
            ++pos;
            return true;
        }
        err = "expected ',' or ']' in array";
        return false;
    }
}

bool parse_inline_table(std::string_view s, size_t& pos, TomlTable& out, std::string& err) {
    ++pos; // '{'
    out.clear();
    while (true) {
        skip_ws(s, pos);
        if (pos >= s.size()) { err = "unterminated inline table"; return false; }
        if (s[pos] == '}') { ++pos; return true; }
        size_t kstart = pos;
        while (pos < s.size() && s[pos] != '=' && s[pos] != '}') ++pos;
        if (pos >= s.size() || s[pos] != '=') { err = "expected '=' in inline table"; return false; }
        std::string_view key_sv = trim(s.substr(kstart, pos - kstart));
        ++pos;
        TomlValue val;
        if (!parse_value_impl(s, pos, val, err)) return false;
        set_by_dotted_key(out, key_sv, std::move(val));
        skip_ws(s, pos);
        if (pos < s.size() && s[pos] == ',') { ++pos; continue; }
        if (pos < s.size() && s[pos] == '}') { ++pos; return true; }
        err = "expected ',' or '}' in inline table";
        return false;
    }
}

bool parse_value_impl(std::string_view s, size_t& pos, TomlValue& out, std::string& err) {
    skip_ws(s, pos);
    if (pos >= s.size()) { err = "missing value"; return false; }
    char c = s[pos];
    if (c == '"' || c == '\'') {
        std::string str;
        if (!parse_string(s, pos, str, err)) return false;
        out = TomlValue(std::move(str));
        return true;
    }
    if (c == '[') {
        TomlArray arr;
        if (!parse_array(s, pos, arr, err)) return false;
        out = TomlValue(std::move(arr));
        return true;
    }
    if (c == '{') {
        TomlTable tbl;
        if (!parse_inline_table(s, pos, tbl, err)) return false;
        out = TomlValue(std::move(tbl));
        return true;
    }
    size_t start = pos;
    while (pos < s.size() && s[pos] != ',' && s[pos] != ']' && s[pos] != '}' &&
           !std::isspace(static_cast<unsigned char>(s[pos]))) {
        ++pos;
    }
    std::string_view tok = s.substr(start, pos - start);
    if (tok == "true") { out = TomlValue(true); return true; }
    if (tok == "false") { out = TomlValue(false); return true; }

    std::string clean;
    clean.reserve(tok.size());
    bool is_float = false;
    for (char ch : tok) {
        if (ch == '_') continue;
        if (ch == '.' || ch == 'e' || ch == 'E') is_float = true;
        clean.push_back(ch);
    }
    if (is_float) {
        char* endp = nullptr;
        double d = std::strtod(clean.c_str(), &endp);
        if (endp == clean.c_str() + clean.size()) {
            out = TomlValue(d);
            return true;
        }
    } else {
        int64_t iv = 0;
        auto [ptr, ec] = std::from_chars(clean.data(), clean.data() + clean.size(), iv);
        if (ec == std::errc{} && ptr == clean.data() + clean.size()) {
            out = TomlValue(iv);
            return true;
        }
    }
    err = "invalid token: " + std::string(tok);
    return false;
}

std::string escape_string(std::string_view s) {
    std::string out = "\"";
    for (char c : s) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(c); break;
        }
    }
    out.push_back('"');
    return out;
}

bool is_bare_key(std::string_view k) {
    if (k.empty()) return false;
    for (char c : k) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') return false;
    }
    return true;
}

std::string format_key(std::string_view k) {
    return is_bare_key(k) ? std::string(k) : escape_string(k);
}

std::string format_scalar_or_array(const TomlValue& v) {
    if (const auto* b = std::get_if<bool>(&v.data)) return *b ? "true" : "false";
    if (const auto* i = std::get_if<int64_t>(&v.data)) return std::to_string(*i);
    if (const auto* d = std::get_if<double>(&v.data)) {
        std::ostringstream oss;
        oss << std::setprecision(std::numeric_limits<double>::max_digits10) << *d;
        std::string s = oss.str();
        if (s.find('.') == std::string::npos && s.find('e') == std::string::npos) s += ".0";
        return s;
    }
    if (const auto* s = std::get_if<std::string>(&v.data)) return escape_string(*s);
    if (const auto* arr = std::get_if<TomlArray>(&v.data)) {
        std::string out = "[";
        for (size_t idx = 0; idx < arr->size(); ++idx) {
            if (idx > 0) out += ", ";
            if (const auto* sub = (*arr)[idx].as_table()) {
                out += "{";
                bool first = true;
                for (const auto& [k, sv] : *sub) {
                    if (!first) out += ", ";
                    first = false;
                    out += format_key(k) + " = " + format_scalar_or_array(sv);
                }
                out += "}";
            } else {
                out += format_scalar_or_array((*arr)[idx]);
            }
        }
        out += "]";
        return out;
    }
    if (const auto* tbl = std::get_if<TomlTable>(&v.data)) {
        std::string out = "{";
        bool first = true;
        for (const auto& [k, sv] : *tbl) {
            if (!first) out += ", ";
            first = false;
            out += format_key(k) + " = " + format_scalar_or_array(sv);
        }
        out += "}";
        return out;
    }
    return "\"\"";
}

bool is_array_of_tables(const TomlValue& v) {
    const auto* arr = v.as_array();
    if (!arr || arr->empty()) return false;
    for (const auto& el : *arr) {
        if (!el.is_table()) return false;
    }
    return true;
}

std::string format_setting(const TomlValue& value, bool ini) {
    // Literal strings keep Windows paths and cached JSON readable in an editor.
    if (ini && value.is_string()) {
        const auto& text = std::get<std::string>(value.data);
        if (text.find_first_of("'\r\n\t") == text.npos &&
            text.find_first_of("\\\"") != text.npos)
            return "'" + text + "'";
    }
    return format_scalar_or_array(value);
}

void emit_table(const TomlTable& tbl, const std::string& prefix, std::ostringstream& out, bool ini = false) {
    // 1. Scalars and ordinary arrays
    for (const auto& [k, v] : tbl) {
        if (!v.is_table() && !is_array_of_tables(v)) {
            out << format_key(k) << " = " << format_setting(v, ini) << "\n";
        }
    }
    // 2. Subtables
    for (const auto& [k, v] : tbl) {
        if (const auto* sub = v.as_table()) {
            std::string full = prefix.empty() ? format_key(k) : (prefix + "." + format_key(k));
            out << "\n[" << full << "]\n";
            emit_table(*sub, full, out, ini);
        } else if (is_array_of_tables(v)) {
            std::string full = prefix.empty() ? format_key(k) : (prefix + "." + format_key(k));
            size_t index = 0;
            for (const auto& item : *v.as_array()) {
                if (ini) {
                    out << "\n[" << full << "/" << ++index << "]\n";
                    for (const auto& [field, value] : *item.as_table())
                        out << format_key(field) << " = " << format_setting(value, true) << "\n";
                } else {
                    out << "\n[[" << full << "]]\n";
                    emit_table(*item.as_table(), full, out);
                }
            }
        }
    }
}

TomlTable* navigate_or_create(TomlTable& root, const std::vector<std::string>& path, bool last_is_array_elem) {
    TomlTable* cur = &root;
    for (size_t i = 0; i < path.size(); ++i) {
        const std::string& seg = path[i];
        bool is_last = (i + 1 == path.size());
        auto it = cur->find(seg);
        if (is_last && last_is_array_elem) {
            if (it == cur->end()) {
                TomlArray arr;
                arr.emplace_back(TomlTable{});
                auto [ins, _] = cur->emplace(seg, TomlValue(std::move(arr)));
                cur = ins->second.as_array()->back().as_table();
            } else if (auto* arr = it->second.as_array()) {
                arr->emplace_back(TomlTable{});
                cur = arr->back().as_table();
            } else {
                return nullptr;
            }
        } else {
            if (it == cur->end()) {
                auto [ins, _] = cur->emplace(seg, TomlValue(TomlTable{}));
                cur = ins->second.as_table();
            } else if (auto* sub = it->second.as_table()) {
                cur = sub;
            } else if (auto* arr = it->second.as_array(); arr && !arr->empty()) {
                cur = arr->back().as_table();
                if (!cur) return nullptr;
            } else {
                return nullptr;
            }
        }
    }
    return cur;
}

} // namespace

std::string TomlValue::to_display_string() const {
    if (const auto* s = std::get_if<std::string>(&data)) return *s;
    return format_scalar_or_array(*this);
}

TomlParseResult parse_toml(std::string_view text) {
    TomlParseResult res;
    TomlTable* current = &res.root;

    std::vector<std::string> lines;
    {
        size_t start = 0;
        while (start <= text.size()) {
            size_t nl = text.find('\n', start);
            if (nl == std::string_view::npos) {
                lines.emplace_back(text.substr(start));
                break;
            }
            lines.emplace_back(text.substr(start, nl - start));
            start = nl + 1;
        }
    }

    std::string pending;
    int bracket_depth = 0;
    size_t logical_start_line = 1;

    for (size_t idx = 0; idx < lines.size(); ++idx) {
        std::string cleaned = strip_comment(lines[idx]);
        std::string_view sv = trim(cleaned);
        if (pending.empty()) {
            if (sv.empty()) continue;
            logical_start_line = idx + 1;
        } else {
            pending.push_back(' ');
        }
        pending.append(sv);

        // Count brackets outside strings to handle multiline arrays
        bool in_b = false, in_l = false, esc = false;
        bracket_depth = 0;
        for (char c : pending) {
            if (in_b) {
                if (esc) { esc = false; continue; }
                if (c == '\\') { esc = true; continue; }
                if (c == '"') in_b = false;
            } else if (in_l) {
                if (c == '\'') in_l = false;
            } else {
                if (c == '"') in_b = true;
                else if (c == '\'') in_l = true;
                else if (c == '[' || c == '{') ++bracket_depth;
                else if (c == ']' || c == '}') --bracket_depth;
            }
        }
        if (bracket_depth > 0) continue;

        std::string_view stmt = trim(pending);
        if (stmt.size() >= 4 && stmt.substr(0, 2) == "[[" && stmt.substr(stmt.size() - 2) == "]]") {
            auto parts = split_dotted_key(stmt.substr(2, stmt.size() - 4));
            current = navigate_or_create(res.root, parts, true);
            if (!current) {
                res.error = "invalid array of tables header";
                res.error_line = logical_start_line;
                return res;
            }
        } else if (stmt.size() >= 2 && stmt.front() == '[' && stmt.back() == ']') {
            auto parts = split_dotted_key(stmt.substr(1, stmt.size() - 2));
            current = navigate_or_create(res.root, parts, false);
            if (!current) {
                res.error = "table conflict";
                res.error_line = logical_start_line;
                return res;
            }
        } else {
            size_t eq = std::string_view::npos;
            bool qb = false, ql = false, qe = false;
            for (size_t i = 0; i < stmt.size(); ++i) {
                char c = stmt[i];
                if (qb) {
                    if (qe) qe = false;
                    else if (c == '\\') qe = true;
                    else if (c == '"') qb = false;
                } else if (ql) {
                    if (c == '\'') ql = false;
                } else {
                    if (c == '"') qb = true;
                    else if (c == '\'') ql = true;
                    else if (c == '=') { eq = i; break; }
                }
            }
            if (eq == std::string_view::npos) {
                res.error = "expected '=' in key-value assignment";
                res.error_line = logical_start_line;
                return res;
            }
            std::string_view key_part = trim(stmt.substr(0, eq));
            std::string_view val_part = trim(stmt.substr(eq + 1));
            size_t pos = 0;
            TomlValue val;
            std::string err;
            if (!parse_value_impl(val_part, pos, val, err)) {
                res.error = err;
                res.error_line = logical_start_line;
                return res;
            }
            skip_ws(val_part, pos);
            if (pos != val_part.size() || get_by_dotted_key(*current, key_part)) {
                res.error = "duplicate key or trailing characters";
                res.error_line = logical_start_line;
                return res;
            }
            if (!set_by_dotted_key(*current, key_part, std::move(val))) {
                res.error = "failed setting key";
                res.error_line = logical_start_line;
                return res;
            }
        }
        pending.clear();
    }

    if (!pending.empty()) {
        res.error = "unterminated multiline statement";
        res.error_line = logical_start_line;
        return res;
    }

    res.ok = true;
    return res;
}

// Portable UTF-8 INI shared with the headless CLI. Values use the same
// typed literals as ConfigSync. Numbered sections retain array order;
// the stable identity of a model is its id, independent of its position.
std::string serialize_ini(const TomlTable& root) {
    std::ostringstream out;
    out << "; AiDualOS settings v1. Edit with the app closed. Use single quotes for Windows paths.\n[General]\n";
    emit_table(root, "", out, true);
    return out.str();
}

TomlParseResult parse_ini(std::string_view text) {
    if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
    std::istringstream in{std::string(text)};
    std::set<std::string> sections;
    std::ostringstream typed;
    size_t number = 0;
    std::string line;
    while (std::getline(in, line)) {
        ++number;
        auto clean = strip_comment(line);
        auto part = trim(clean);
        if (part.empty() || part.front() == ';') {
            typed << '\n';
            continue;
        }
        if (part.front() == '[') {
            if (part.size() < 3 || part.back() != ']' || part[1] == '[')
                return {false, {}, "invalid section", number};
            auto name = trim(part.substr(1, part.size() - 2));
            if (name.empty() || !sections.emplace(name).second)
                return {false, {}, "empty or duplicate section", number};
            if (name == "General") {
                if (sections.size() != 1) return {false, {}, "General must come first", number};
                typed << '\n';
                continue;
            }
            auto slash = name.rfind('/');
            if (slash != name.npos && slash && slash + 1 < name.size() &&
                name.find_first_not_of("0123456789", slash + 1) == name.npos)
                typed << "[[" << name.substr(0, slash) << "]]\n";
            else typed << '[' << name << "]\n";
            continue;
        }
        if (sections.empty()) return {false, {}, "expected INI section", number};
        const auto eq = part.find('=');
        if (eq == part.npos || !eq) return {false, {}, "expected key = value", number};
        auto literal = trim(part.substr(eq + 1));
        typed << part.substr(0, eq + 1);
        if (literal.empty()) typed << "\"\"";
        else if (literal.front() == '"' || literal.front() == '\'' || literal.front() == '[' || literal.front() == '{')
            typed << literal;
        else {
            auto value = parse_toml_literal(literal);
            if (value && !value->is_string()) typed << format_scalar_or_array(*value);
            else typed << escape_string(literal);
        }
        typed << '\n';
    }
    return parse_toml(typed.str());
}

std::string serialize_toml(const TomlTable& root) {
    std::ostringstream out;
    emit_table(root, "", out);
    return out.str();
}

const TomlValue* get_by_dotted_key(const TomlTable& root, std::string_view dotted_key) {
    auto parts = split_dotted_key(dotted_key);
    if (parts.empty()) return nullptr;
    const TomlTable* cur = &root;
    for (size_t i = 0; i + 1 < parts.size(); ++i) {
        auto it = cur->find(parts[i]);
        if (it == cur->end()) return nullptr;
        cur = it->second.as_table();
        if (!cur) return nullptr;
    }
    auto it = cur->find(parts.back());
    return it == cur->end() ? nullptr : &it->second;
}

bool set_by_dotted_key(TomlTable& root, std::string_view dotted_key, TomlValue value) {
    auto parts = split_dotted_key(dotted_key);
    if (parts.empty()) return false;
    TomlTable* cur = &root;
    for (size_t i = 0; i + 1 < parts.size(); ++i) {
        auto it = cur->find(parts[i]);
        if (it == cur->end()) {
            auto [ins, _] = cur->emplace(parts[i], TomlValue(TomlTable{}));
            cur = ins->second.as_table();
        } else {
            cur = it->second.as_table();
            if (!cur) return false;
        }
    }
    (*cur)[parts.back()] = std::move(value);
    return true;
}

std::optional<TomlValue> parse_toml_literal(std::string_view raw) {
    std::string_view sv = trim(raw);
    if (sv.empty()) return std::nullopt;
    size_t pos = 0;
    TomlValue val;
    std::string err;
    if (parse_value_impl(sv, pos, val, err)) {
        skip_ws(sv, pos);
        if (pos == sv.size()) return val;
    }
    // Fallback to string literal if user passed unquoted string on CLI
    return TomlValue(std::string(sv));
}

} // namespace aidu::config
