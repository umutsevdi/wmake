#include "core/json.h"
#include "wmake.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wm {

namespace {

    void append_utf8_codepoint(std::string& out, std::uint32_t cp)
    {
        if (cp <= 0x7FU) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFU) {
            out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else if (cp <= 0xFFFFU) {
            out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else if (cp <= 0x10FFFFU) {
            out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        }
    }

    std::optional<std::uint32_t> parse_hex4(std::string_view sv) noexcept
    {
        if (sv.size() < 4) {
            return std::nullopt;
        }
        std::uint32_t val = 0;
        for (std::size_t k = 0; k < 4; ++k) {
            const char c = sv[k];
            val <<= 4U;
            if (c >= '0' && c <= '9') {
                val |= static_cast<std::uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                val |= static_cast<std::uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                val |= static_cast<std::uint32_t>(c - 'A' + 10);
            } else {
                return std::nullopt;
            }
        }
        return val;
    }

    void skip_json_ws(std::string_view text, std::size_t& i) noexcept
    {
        while (i < text.size()
            && (text[i] == ' ' || text[i] == '\t' || text[i] == '\n'
                || text[i] == '\r')) {
            ++i;
        }
    }

    std::expected<std::string, std::string> parse_json_str(
        std::string_view text, std::size_t& i)
    {
        if (i >= text.size() || text[i] != '"') {
            return std::unexpected("Expected '\"' in JSON string.");
        }
        ++i;
        std::string out;
        while (i < text.size()) {
            const char ch = text[i++];
            if (ch == '"') {
                return out;
            }
            if (static_cast<unsigned char>(ch) < 0x20U) {
                return std::unexpected("Unescaped control character in JSON.");
            }
            if (ch != '\\') {
                out.push_back(ch);
                continue;
            }
            if (i >= text.size()) {
                return std::unexpected("Unterminated escape sequence in JSON.");
            }
            const char esc = text[i++];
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
                if (i + 4 > text.size()) {
                    return std::unexpected("Truncated \\u escape in JSON.");
                }
                const auto cp1 = parse_hex4(text.substr(i, 4));
                if (!cp1.has_value()) {
                    return std::unexpected("Invalid \\u hex escape in JSON.");
                }
                i += 4;
                std::uint32_t cp = *cp1;
                if (cp >= 0xD800U && cp <= 0xDBFFU && i + 6 <= text.size()
                    && text[i] == '\\' && text[i + 1] == 'u') {
                    const auto cp2 = parse_hex4(text.substr(i + 2, 4));
                    if (cp2.has_value() && *cp2 >= 0xDC00U && *cp2 <= 0xDFFFU) {
                        i += 6;
                        cp = 0x10000U
                            + (((cp - 0xD800U) << 10U) | (*cp2 - 0xDC00U));
                    }
                }
                append_utf8_codepoint(out, cp);
                break;
            }
            default:
                return std::unexpected(
                    std::format("Invalid escape '\\{}' in JSON.", esc));
            }
        }
        return std::unexpected("Unterminated JSON string.");
    }

} // namespace

std::expected<JsonValue, std::string> parse_json(std::string_view text)
{
    if (text.starts_with("\xEF\xBB\xBF")) {
        text.remove_prefix(3);
    }

    enum ParseExpect : std::uint8_t {
        EXPECT_VALUE,
        EXPECT_OBJ_KEY,
        EXPECT_AFTER_VALUE,
    };

    struct OpenContainer {
        JsonValue val;
        std::string key;
    };

    std::vector<OpenContainer> stack;
    JsonValue root;
    bool has_root      = false;
    ParseExpect expect = EXPECT_VALUE;
    std::size_t i      = 0;

    auto attach = [&](JsonValue&& v) {
        if (stack.empty()) {
            root     = std::move(v);
            has_root = true;
        } else if (stack.back().val.kind == JsonValue::JSON_ARRAY) {
            stack.back().val.array_val.push_back(std::move(v));
        } else {
            stack.back().val.object_keys.push_back(std::move(stack.back().key));
            stack.back().val.object_vals.push_back(std::move(v));
            stack.back().key.clear();
        }
    };

    for (;;) {
        skip_json_ws(text, i);

        if (expect == EXPECT_VALUE) {
            if (i >= text.size()) {
                return std::unexpected("Unexpected end of JSON input.");
            }
            const char ch = text[i];
            if (ch == '[') {
                ++i;
                JsonValue arr;
                arr.kind = JsonValue::JSON_ARRAY;
                skip_json_ws(text, i);
                if (i < text.size() && text[i] == ']') {
                    ++i;
                    attach(std::move(arr));
                    expect = EXPECT_AFTER_VALUE;
                } else {
                    stack.push_back(OpenContainer { std::move(arr), { } });
                }
            } else if (ch == '{') {
                ++i;
                JsonValue obj;
                obj.kind = JsonValue::JSON_OBJECT;
                skip_json_ws(text, i);
                if (i < text.size() && text[i] == '}') {
                    ++i;
                    attach(std::move(obj));
                    expect = EXPECT_AFTER_VALUE;
                } else {
                    stack.push_back(OpenContainer { std::move(obj), { } });
                    expect = EXPECT_OBJ_KEY;
                }
            } else if (ch == '"') {
                auto str = parse_json_str(text, i);
                if (!str) {
                    return std::unexpected(std::move(str.error()));
                }
                JsonValue v;
                v.kind    = JsonValue::JSON_STRING;
                v.str_val = std::move(*str);
                attach(std::move(v));
                expect = EXPECT_AFTER_VALUE;
            } else if (text.substr(i).starts_with("true")) {
                i += 4;
                JsonValue v;
                v.kind     = JsonValue::JSON_BOOL;
                v.bool_val = true;
                attach(std::move(v));
                expect = EXPECT_AFTER_VALUE;
            } else if (text.substr(i).starts_with("false")) {
                i += 5;
                JsonValue v;
                v.kind     = JsonValue::JSON_BOOL;
                v.bool_val = false;
                attach(std::move(v));
                expect = EXPECT_AFTER_VALUE;
            } else if (text.substr(i).starts_with("null")) {
                i += 4;
                attach(JsonValue { });
                expect = EXPECT_AFTER_VALUE;
            } else if (ch == '-' || (ch >= '0' && ch <= '9')) {
                const std::size_t start = i;
                if (text[i] == '-') {
                    ++i;
                }
                if (i >= text.size() || text[i] < '0' || text[i] > '9') {
                    return std::unexpected("Invalid number in JSON.");
                }
                if (text[i] == '0') {
                    ++i;
                } else {
                    while (
                        i < text.size() && text[i] >= '0' && text[i] <= '9') {
                        ++i;
                    }
                }
                if (i < text.size() && text[i] == '.') {
                    ++i;
                    if (i >= text.size() || text[i] < '0' || text[i] > '9') {
                        return std::unexpected("Invalid fraction in JSON.");
                    }
                    while (
                        i < text.size() && text[i] >= '0' && text[i] <= '9') {
                        ++i;
                    }
                }
                if (i < text.size() && (text[i] == 'e' || text[i] == 'E')) {
                    ++i;
                    if (i < text.size() && (text[i] == '+' || text[i] == '-')) {
                        ++i;
                    }
                    if (i >= text.size() || text[i] < '0' || text[i] > '9') {
                        return std::unexpected("Invalid exponent in JSON.");
                    }
                    while (
                        i < text.size() && text[i] >= '0' && text[i] <= '9') {
                        ++i;
                    }
                }
                JsonValue v;
                v.kind    = JsonValue::JSON_NUMBER;
                v.str_val = std::string(text.substr(start, i - start));
                attach(std::move(v));
                expect = EXPECT_AFTER_VALUE;
            } else {
                return std::unexpected(
                    std::format("Unexpected character '{}' in JSON.", ch));
            }
        } else if (expect == EXPECT_OBJ_KEY) {
            auto key = parse_json_str(text, i);
            if (!key) {
                return std::unexpected(std::move(key.error()));
            }
            stack.back().key = std::move(*key);
            skip_json_ws(text, i);
            if (i >= text.size() || text[i] != ':') {
                return std::unexpected("Expected ':' after JSON key.");
            }
            ++i;
            expect = EXPECT_VALUE;
        } else {
            if (stack.empty()) {
                if (i != text.size() || !has_root) {
                    return std::unexpected(
                        "Unexpected trailing characters in JSON.");
                }
                return root;
            }
            if (i >= text.size()) {
                return std::unexpected("Unterminated JSON container.");
            }
            const char ch = text[i];
            if (stack.back().val.kind == JsonValue::JSON_ARRAY) {
                if (ch == ',') {
                    ++i;
                    expect = EXPECT_VALUE;
                } else if (ch == ']') {
                    ++i;
                    JsonValue done = std::move(stack.back().val);
                    stack.pop_back();
                    attach(std::move(done));
                } else {
                    return std::unexpected(
                        "Expected ',' or ']' in JSON array.");
                }
            } else {
                if (ch == ',') {
                    ++i;
                    expect = EXPECT_OBJ_KEY;
                } else if (ch == '}') {
                    ++i;
                    JsonValue done = std::move(stack.back().val);
                    stack.pop_back();
                    attach(std::move(done));
                } else {
                    return std::unexpected(
                        "Expected ',' or '}' in JSON object.");
                }
            }
        }
    }
}

const JsonValue* resolve_json_path(
    const JsonValue* root, std::string_view dotted_key) noexcept
{
    const JsonValue* cur = root;
    while (cur != nullptr && !dotted_key.empty()) {
        const std::size_t dot      = dotted_key.find('.');
        const std::string_view seg = dot == std::string_view::npos
            ? dotted_key
            : dotted_key.substr(0, dot);
        cur                        = cur->find_key(seg);
        if (dot == std::string_view::npos) {
            break;
        }
        dotted_key.remove_prefix(dot + 1);
    }
    return cur;
}

std::optional<std::string> json_scalar_to_string(const JsonValue& v)
{
    switch (v.kind) {
    case JsonValue::JSON_STRING:
    case JsonValue::JSON_NUMBER: return v.str_val;
    case JsonValue::JSON_BOOL: return v.bool_val ? "true" : "false";
    default: return std::nullopt;
    }
}

void flatten_json_item(const JsonValue& item, StringMap<std::string>& meta)
{
    if (const auto scalar = json_scalar_to_string(item); scalar.has_value()) {
        meta["value"] = *scalar;
        return;
    }
    if (item.kind != JsonValue::JSON_OBJECT) {
        return;
    }

    std::vector<std::pair<std::string, const JsonValue*>> pending;
    pending.emplace_back(std::string { }, &item);

    while (!pending.empty()) {
        auto [prefix, cur] = std::move(pending.back());
        pending.pop_back();
        for (std::size_t oi = 0; oi < cur->object_keys.size(); ++oi) {
            const std::string& k = cur->object_keys[oi];
            const JsonValue& v   = cur->object_vals[oi];
            const std::string full_key
                = prefix.empty() ? k : (prefix + "." + k);
            if (const auto scalar = json_scalar_to_string(v);
                scalar.has_value()) {
                meta[full_key] = *scalar;
            } else if (v.kind == JsonValue::JSON_OBJECT) {
                pending.emplace_back(full_key, &v);
            } else if (v.kind == JsonValue::JSON_ARRAY) {
                std::string joined;
                bool all_scalar = !v.array_val.empty();
                for (std::size_t idx = 0; idx < v.array_val.size(); ++idx) {
                    const auto s = json_scalar_to_string(v.array_val[idx]);
                    if (!s.has_value()) {
                        all_scalar = false;
                        break;
                    }
                    if (idx > 0) {
                        joined.append(", ");
                    }
                    joined.append(*s);
                }
                if (all_scalar) {
                    meta[full_key] = std::move(joined);
                }
            }
        }
    }
}

std::string json_escape_string(std::string_view text)
{
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (const unsigned char ch : text) {
        switch (ch) {
        case '"': out.append("\\\""); break;
        case '\\': out.append("\\\\"); break;
        case '\b': out.append("\\b"); break;
        case '\f': out.append("\\f"); break;
        case '\n': out.append("\\n"); break;
        case '\r': out.append("\\r"); break;
        case '\t': out.append("\\t"); break;
        case '/': out.append("\\/"); break;
        default:
            if (ch < 0x20) {
                out.append(std::format("\\u{:04x}", ch));
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    out.push_back('"');
    return out;
}

} // namespace wm
