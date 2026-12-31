#pragma once

#include "wmake.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wm {

struct JsonValue {
    enum Kind : std::uint8_t {
        JSON_NULL,
        JSON_BOOL,
        JSON_NUMBER,
        JSON_STRING,
        JSON_ARRAY,
        JSON_OBJECT,
    };

    Kind kind     = JSON_NULL;
    bool bool_val = false;
    std::string str_val;
    std::vector<JsonValue> array_val;
    std::vector<std::string> object_keys;
    std::vector<JsonValue> object_vals;

    [[nodiscard]] const JsonValue* find_key(std::string_view key) const noexcept
    {
        if (kind != JSON_OBJECT) {
            return nullptr;
        }
        for (std::size_t idx = 0; idx < object_keys.size(); ++idx) {
            if (object_keys[idx] == key) {
                return &object_vals[idx];
            }
        }
        return nullptr;
    }
};

[[nodiscard]] std::expected<JsonValue, std::string> parse_json(
    std::string_view text);

[[nodiscard]] const JsonValue* resolve_json_path(
    const JsonValue* root, std::string_view dotted_key) noexcept;

[[nodiscard]] std::optional<std::string> json_scalar_to_string(
    const JsonValue& v);

void flatten_json_item(const JsonValue& item, StringMap<std::string>& meta);

[[nodiscard]] std::string json_escape_string(std::string_view text);

} // namespace wm
