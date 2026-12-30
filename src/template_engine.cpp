#include "wmake.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

extern "C" {
const TSLanguage* tree_sitter_html(void);
}

namespace wm {

namespace {

    enum TagKind : std::uint8_t {
        TAG_NONE,
        TAG_MD,
        TAG_TOC,
        TAG_META,
        TAG_ITER,
        TAG_COMP,
        TAG_COMP_BODY,
        TAG_SLOT,
        TAG_GETENV,
        TAG_FETCH,
        TAG_IF,
        TAG_ELSE,
    };

    enum IfType : std::uint8_t {
        IF_TYPE_NONE,
        IF_TYPE_AUTO,
        IF_TYPE_PAGE,
        IF_TYPE_COMP,
        IF_TYPE_ENV,
        IF_TYPE_SLOT,
    };

    enum IfCond : std::uint8_t {
        IF_COND_NONE,
        IF_COND_EXIST,
        IF_COND_EQ,
        IF_COND_NEQ,
        IF_COND_MATCH,
        IF_COND_GT,
        IF_COND_GTE,
        IF_COND_LT,
        IF_COND_LTE,
    };

    constexpr std::string_view WM_TAG_PREFIX = "<wm-";

    template <typename Enum, std::size_t N>
    constexpr Enum lookup_enum(
        const std::array<std::pair<std::string_view, Enum>, N>& table,
        std::string_view name, Enum fallback) noexcept
    {
        for (const auto& [k, v] : table) {
            if (k == name) {
                return v;
            }
        }
        return fallback;
    }

    constexpr std::array<std::pair<std::string_view, TagKind>, 11> TAG_TABLE
        = { {
            { "wm-md", TAG_MD },
            { "wm-toc", TAG_TOC },
            { "wm-meta", TAG_META },
            { "wm-comp", TAG_COMP },
            { "wm-comp-body", TAG_COMP_BODY },
            { "wm-slot", TAG_SLOT },
            { "wm-iter", TAG_ITER },
            { "wm-if", TAG_IF },
            { "wm-else", TAG_ELSE },
            { "wm-getenv", TAG_GETENV },
            { "wm-fetch", TAG_FETCH },
        } };

    constexpr std::array<std::string_view, 11> ALL_WM_TAGS = [] {
        std::array<std::string_view, 11> names { };
        for (std::size_t i = 0; i < TAG_TABLE.size(); ++i) {
            names[i] = TAG_TABLE[i].first;
        }
        return names;
    }();

    constexpr std::array<std::pair<std::string_view, IfType>, 4> IF_TYPE_TABLE
        = { {
            { "page", IF_TYPE_PAGE },
            { "comp", IF_TYPE_COMP },
            { "env", IF_TYPE_ENV },
            { "slot", IF_TYPE_SLOT },
        } };

    constexpr std::array<std::pair<std::string_view, IfCond>, 8> IF_COND_TABLE
        = { {
            { "exist", IF_COND_EXIST },
            { "eq", IF_COND_EQ },
            { "neq", IF_COND_NEQ },
            { "match", IF_COND_MATCH },
            { "gt", IF_COND_GT },
            { "gte", IF_COND_GTE },
            { "lt", IF_COND_LT },
            { "lte", IF_COND_LTE },
        } };

    constexpr std::array<std::string_view, 0> NO_ATTRS  = { };
    constexpr std::array<std::string_view, 2> TOC_ATTRS = { "min", "max" };
    constexpr std::array<std::string_view, 4> META_ATTRS
        = { "key", "type", "default", "raw" };
    constexpr std::array<std::string_view, 3> GETENV_ATTRS
        = { "key", "default", "raw" };
    constexpr std::array<std::string_view, 1> SLOT_ATTRS = { "name" };
    constexpr std::array<std::string_view, 4> IF_ATTRS
        = { "cond", "type", "key", "value" };
    constexpr std::array<std::string_view, 3> FETCH_ATTRS
        = { "src", "default", "escape" };
    constexpr std::array<std::string_view, 8> ITER_FILE_ATTRS = { "type", "src",
        "depth", "accept", "ignore", "sort", "limit", "paginate" };
    constexpr std::array<std::string_view, 5> ITER_TAG_ATTRS
        = { "type", "scope", "base", "sort", "limit" };
    constexpr std::array<std::string_view, 5> ITER_JSON_ATTRS
        = { "type", "src", "key", "sort", "limit" };
    constexpr std::array<std::string_view, 8> ITER_TAG_SORTS = { "tag", "-tag",
        "slug", "-slug", "tag_count", "-tag_count", "count", "-count" };

    constexpr TagKind classify_tag(std::string_view name) noexcept
    {
        return lookup_enum(TAG_TABLE, name, TAG_NONE);
    }

    constexpr IfType classify_if_type(std::string_view name) noexcept
    {
        return lookup_enum(IF_TYPE_TABLE, name, IF_TYPE_NONE);
    }

    constexpr IfCond classify_if_cond(std::string_view name) noexcept
    {
        return lookup_enum(IF_COND_TABLE, name, IF_COND_NONE);
    }

    int compare_if_values(std::string_view a, std::string_view b) noexcept
    {
        std::int64_t ia = 0;
        std::int64_t ib = 0;
        const auto [pa, eca]
            = std::from_chars(a.data(), a.data() + a.size(), ia);
        const auto [pb, ecb]
            = std::from_chars(b.data(), b.data() + b.size(), ib);
        if (!a.empty() && !b.empty() && eca == std::errc { }
            && ecb == std::errc { } && pa == a.data() + a.size()
            && pb == b.data() + b.size()) {
            return ia < ib ? -1 : (ia > ib ? 1 : 0);
        }
        return natural_compare(a, b);
    }

    bool eval_if_cond(IfCond cond, std::optional<std::string_view> actual,
        std::string_view expected) noexcept
    {
        switch (cond) {
        case IF_COND_EXIST: return actual.has_value() && !actual->empty();
        case IF_COND_EQ: return actual.value_or("") == expected;
        case IF_COND_NEQ: return actual.value_or("") != expected;
        case IF_COND_MATCH:
            return actual.has_value() && glob_match_any(expected, *actual);
        case IF_COND_GT:
            return actual.has_value() && !actual->empty()
                && compare_if_values(*actual, expected) > 0;
        case IF_COND_GTE:
            return actual.has_value() && !actual->empty()
                && compare_if_values(*actual, expected) >= 0;
        case IF_COND_LT:
            return actual.has_value() && !actual->empty()
                && compare_if_values(*actual, expected) < 0;
        case IF_COND_LTE:
            return actual.has_value() && !actual->empty()
                && compare_if_values(*actual, expected) <= 0;
        case IF_COND_NONE: return false;
        }
        return false;
    }

    struct ParserDeleter {
        void operator()(TSParser* parser) const noexcept
        {
            ts_parser_delete(parser);
        }
    };

    struct TreeDeleter {
        void operator()(TSTree* tree) const noexcept { ts_tree_delete(tree); }
    };

    TSParser* thread_html_parser()
    {
        thread_local std::unique_ptr<TSParser, ParserDeleter> parser = [] {
            std::unique_ptr<TSParser, ParserDeleter> p(ts_parser_new());
            ts_parser_set_language(p.get(), tree_sitter_html());
            return p;
        }();
        return parser.get();
    }

    std::unique_ptr<TSTree, TreeDeleter> parse_html_tree(std::string_view text)
    {
        return std::unique_ptr<TSTree, TreeDeleter>(
            ts_parser_parse_string(thread_html_parser(), nullptr, text.data(),
                static_cast<std::uint32_t>(text.size())));
    }

    std::string_view node_text(TSNode node, std::string_view src) noexcept
    {
        const std::uint32_t start = ts_node_start_byte(node);
        const std::uint32_t end   = ts_node_end_byte(node);
        if (start > end || end > src.size()) {
            return { };
        }
        return src.substr(start, end - start);
    }

    std::string_view unquote(std::string_view sv) noexcept
    {
        if (sv.size() >= 2
            && ((sv.front() == '"' && sv.back() == '"')
                || (sv.front() == '\'' && sv.back() == '\''))) {
            sv.remove_prefix(1);
            sv.remove_suffix(1);
        }
        return sv;
    }

    struct TagInfo {
        std::string_view name;
        TSNode open_tag { };
        std::optional<TSNode> close_tag = std::nullopt;
    };

    struct TagAttribute {
        std::string_view name;
        std::string_view value;
    };

    TagInfo inspect_element(TSNode element, std::string_view src) noexcept
    {
        TagInfo info;
        const std::uint32_t count = ts_node_child_count(element);
        if (count == 0) {
            return info;
        }

        const TSNode first                = ts_node_child(element, 0);
        const std::string_view first_type = ts_node_type(first);
        if (first_type != "start_tag" && first_type != "self_closing_tag") {
            return info;
        }
        info.open_tag = first;

        const std::uint32_t open_children = ts_node_child_count(first);
        for (std::uint32_t i = 0; i < open_children; ++i) {
            const TSNode child = ts_node_child(first, i);
            if (std::string_view(ts_node_type(child)) == "tag_name") {
                info.name = node_text(child, src);
                break;
            }
        }

        if (count >= 2) {
            const TSNode last = ts_node_child(element, count - 1);
            if (std::string_view(ts_node_type(last)) == "end_tag") {
                info.close_tag = last;
            }
        }

        return info;
    }

    template <typename Fn>
    void for_each_attribute(TSNode tag_node, std::string_view src, Fn&& fn)
    {
        const std::uint32_t count = ts_node_child_count(tag_node);
        for (std::uint32_t i = 0; i < count; ++i) {
            const TSNode child = ts_node_child(tag_node, i);
            if (std::string_view(ts_node_type(child)) != "attribute") {
                continue;
            }

            std::string_view found_name;
            std::string_view found_val;
            const std::uint32_t attr_children = ts_node_child_count(child);
            for (std::uint32_t j = 0; j < attr_children; ++j) {
                const TSNode part                = ts_node_child(child, j);
                const std::string_view part_type = ts_node_type(part);
                if (part_type == "attribute_name") {
                    found_name = node_text(part, src);
                } else if (part_type == "quoted_attribute_value"
                    || part_type == "attribute_value") {
                    found_val = unquote(node_text(part, src));
                }
            }

            if (!found_name.empty() && !fn(found_name, found_val)) {
                return;
            }
        }
    }

    std::vector<TagAttribute> collect_attributes(
        TSNode tag_node, std::string_view src)
    {
        std::vector<TagAttribute> attrs;
        for_each_attribute(
            tag_node, src, [&](std::string_view name, std::string_view val) {
                attrs.push_back(TagAttribute { name, val });
                return true;
            });
        return attrs;
    }

    std::optional<std::string_view> find_attribute(TSNode tag_node,
        std::string_view src, std::string_view attr_name) noexcept
    {
        std::optional<std::string_view> result;
        for_each_attribute(tag_node, src,
            [&](std::string_view name, std::string_view val) noexcept {
                if (name == attr_name) {
                    result = val;
                    return false;
                }
                return true;
            });
        return result;
    }

    std::filesystem::path normalize_rel_dir(const std::filesystem::path& p)
    {
        auto norm = p.lexically_normal();
        if (norm.empty() || norm == ".") {
            return ".";
        }
        if (norm.filename().empty()) {
            norm = norm.parent_path();
        }
        return norm.empty() ? std::filesystem::path(".") : norm;
    }

    std::optional<std::string> normalize_comp_key(std::string_view raw)
    {
        while (!raw.empty() && raw.front() == '/') {
            raw.remove_prefix(1);
        }
        if (raw.empty()) {
            return std::nullopt;
        }

        const auto norm = std::filesystem::path(raw).lexically_normal();
        for (const auto& part : norm) {
            if (part == "..") {
                return std::nullopt;
            }
        }

        std::string key = norm.generic_string();
        if (key.empty() || key == ".") {
            return std::nullopt;
        }
        return key;
    }

    std::optional<std::pair<std::string, const std::string*>> resolve_component(
        const ComponentMap& components, std::string_view raw_src)
    {
        const auto normalized = normalize_comp_key(raw_src);
        if (!normalized.has_value()) {
            return std::nullopt;
        }

        if (const auto it = components.find(*normalized);
            it != components.end()) {
            return std::make_pair(it->first, &it->second);
        }

        const std::filesystem::path p(*normalized);
        if (!p.has_extension()) {
            const std::string with_ext = *normalized + ".html";
            if (const auto it = components.find(with_ext);
                it != components.end()) {
                return std::make_pair(it->first, &it->second);
            }
        }

        return std::nullopt;
    }

    std::optional<std::size_t> relative_depth(
        const std::filesystem::path& base_dir,
        const std::filesystem::path& doc_dir)
    {
        const auto norm_base = normalize_rel_dir(base_dir);
        const auto norm_doc  = normalize_rel_dir(doc_dir);

        if (norm_base == norm_doc) {
            return 1;
        }

        if (norm_base == ".") {
            std::size_t depth = 1;
            for (const auto& part : norm_doc) {
                if (part == "..") {
                    return std::nullopt;
                }
                if (part != ".") {
                    ++depth;
                }
            }
            return depth;
        }

        const auto rel = norm_doc.lexically_relative(norm_base);
        if (rel.empty()) {
            return std::nullopt;
        }

        std::size_t depth = 1;
        for (const auto& part : rel) {
            if (part == "..") {
                return std::nullopt;
            }
            if (part != ".") {
                ++depth;
            }
        }
        return depth;
    }

    bool doc_has_tag(const MarkdownDoc& doc, std::string_view tag_slug)
    {
        const auto it = doc.meta.find("tags");
        if (it == doc.meta.end()) {
            return false;
        }
        for (const std::string& raw_tag : split_tags(it->second)) {
            if (slugify(raw_tag) == tag_slug) {
                return true;
            }
        }
        return false;
    }

    struct SourceLoc {
        std::string_view file;
        std::uint32_t base_line = 0;
    };

    std::string format_loc(const SourceLoc& loc, TSNode node)
    {
        const TSPoint pt        = ts_node_start_point(node);
        const std::uint32_t ln  = loc.base_line + pt.row + 1;
        const std::uint32_t col = pt.column + 1;
        if (loc.file.empty()) {
            return "line " + std::to_string(ln) + ":" + std::to_string(col);
        }
        return std::string(loc.file) + ":" + std::to_string(ln) + ":"
            + std::to_string(col);
    }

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

        const JsonValue* find_key(std::string_view key) const noexcept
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
                stack.back().val.object_keys.push_back(
                    std::move(stack.back().key));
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
                        while (i < text.size() && text[i] >= '0'
                            && text[i] <= '9') {
                            ++i;
                        }
                    }
                    if (i < text.size() && text[i] == '.') {
                        ++i;
                        if (i >= text.size() || text[i] < '0'
                            || text[i] > '9') {
                            return std::unexpected("Invalid fraction in JSON.");
                        }
                        while (i < text.size() && text[i] >= '0'
                            && text[i] <= '9') {
                            ++i;
                        }
                    }
                    if (i < text.size() && (text[i] == 'e' || text[i] == 'E')) {
                        ++i;
                        if (i < text.size()
                            && (text[i] == '+' || text[i] == '-')) {
                            ++i;
                        }
                        if (i >= text.size() || text[i] < '0'
                            || text[i] > '9') {
                            return std::unexpected("Invalid exponent in JSON.");
                        }
                        while (i < text.size() && text[i] >= '0'
                            && text[i] <= '9') {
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

    void flatten_json_item(const JsonValue& item,
        std::unordered_map<std::string, std::string>& meta)
    {
        if (const auto scalar = json_scalar_to_string(item);
            scalar.has_value()) {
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

    void bind_loop_meta(std::unordered_map<std::string, std::string>& meta,
        std::size_t idx, std::size_t total)
    {
        meta["index"]  = std::to_string(idx);
        meta["index1"] = std::to_string(idx + 1);
        meta["first"]  = (idx == 0) ? "true" : "false";
        meta["last"]   = (idx + 1 == total) ? "true" : "false";
        meta["count"]  = std::to_string(total);
    }

    std::size_t parse_size_attr(TSNode open_tag, std::string_view src,
        std::string_view attr_name, std::size_t fallback) noexcept
    {
        const auto attr = find_attribute(open_tag, src, attr_name);
        if (!attr.has_value()) {
            return fallback;
        }
        std::size_t parsed   = fallback;
        const auto [ptr, ec] = std::from_chars(
            attr->data(), attr->data() + attr->size(), parsed);
        if (ec == std::errc { } && ptr == attr->data() + attr->size()) {
            return parsed;
        }
        return fallback;
    }

    std::vector<const MarkdownDoc*> select_iter_docs(
        const std::vector<MarkdownDoc>& docs,
        const std::filesystem::path& current_dir, TSNode open_tag,
        std::string_view src, std::string_view tag_filter,
        PaginationState pagination,
        std::optional<std::string_view> src_override = std::nullopt,
        const SourceLoc* loc                         = nullptr,
        std::vector<std::string>* warnings           = nullptr)
    {
        std::filesystem::path base_dir = current_dir;
        const auto src_attr            = src_override.has_value()
            ? src_override
            : find_attribute(open_tag, src, "src");
        if (src_attr.has_value()) {
            if (*src_attr == "/") {
                base_dir = ".";
            } else if (src_attr->starts_with('/')) {
                base_dir = std::filesystem::path(src_attr->substr(1));
            } else {
                base_dir = current_dir / std::filesystem::path(*src_attr);
            }
        }
        base_dir = normalize_rel_dir(base_dir);

        const std::size_t max_depth
            = parse_size_attr(open_tag, src, "depth", 1);

        const std::string_view accept
            = find_attribute(open_tag, src, "accept").value_or("*.md");
        const std::string_view ignore
            = find_attribute(open_tag, src, "ignore").value_or("");
        const std::string_view sort_attr
            = find_attribute(open_tag, src, "sort").value_or("");

        std::vector<const MarkdownDoc*> matched;
        for (const MarkdownDoc& doc : docs) {
            const auto d = relative_depth(base_dir, doc.rel_dir);
            if (!d.has_value()) {
                continue;
            }
            if (max_depth > 0 && *d > max_depth) {
                continue;
            }

            if (!tag_filter.empty() && !doc_has_tag(doc, tag_filter)) {
                continue;
            }

            const std::string rel_generic = doc.rel_path.generic_string();
            const bool accepted           = glob_match_any(accept, doc.filename)
                || glob_match_any(accept, rel_generic);
            if (!accepted) {
                continue;
            }

            if (!ignore.empty()
                && (glob_match_any(ignore, doc.filename)
                    || glob_match_any(ignore, rel_generic))) {
                continue;
            }

            matched.push_back(&doc);
        }

        if (!sort_attr.empty()) {
            const bool descending = sort_attr.front() == '-';
            const std::string key(descending ? sort_attr.substr(1) : sort_attr);

            std::size_t missing = 0;
            for (const MarkdownDoc* d : matched) {
                const auto it = d->meta.find(key);
                if (it == d->meta.end() || it->second.empty()) {
                    ++missing;
                }
            }
            if (missing > 0 && !matched.empty() && warnings != nullptr
                && loc != nullptr) {
                warnings->push_back(std::format(
                    "{}: sort key '{}' is missing on {}/{} matched items",
                    format_loc(*loc, open_tag), key, missing, matched.size()));
            }

            std::ranges::stable_sort(matched,
                [&key, descending](const MarkdownDoc* a, const MarkdownDoc* b) {
                    const auto ita = a->meta.find(key);
                    const auto itb = b->meta.find(key);
                    const bool has_a
                        = ita != a->meta.end() && !ita->second.empty();
                    const bool has_b
                        = itb != b->meta.end() && !itb->second.empty();
                    if (has_a != has_b) {
                        return has_a;
                    }
                    if (!has_a) {
                        return false;
                    }
                    const int cmp = natural_compare(ita->second, itb->second);
                    return descending ? (cmp > 0) : (cmp < 0);
                });
        }

        const std::size_t limit = parse_size_attr(open_tag, src, "limit", 0);
        if (limit > 0 && matched.size() > limit) {
            matched.resize(limit);
        }

        const std::size_t per_page
            = parse_size_attr(open_tag, src, "paginate", 0);
        if (per_page > 0 && pagination.per_page > 0) {
            const std::size_t start_idx
                = pagination.page_index * pagination.per_page;
            if (start_idx >= matched.size()) {
                matched.clear();
            } else {
                const std::size_t end_idx
                    = std::min(matched.size(), start_idx + pagination.per_page);
                matched.assign(
                    matched.begin() + static_cast<std::ptrdiff_t>(start_idx),
                    matched.begin() + static_cast<std::ptrdiff_t>(end_idx));
            }
        }

        return matched;
    }

    struct NamedSlotContent {
        std::string html;
        std::uint32_t base_line = 0;
    };

    struct RenderScope {
        std::filesystem::path current_dir;
        const MarkdownDoc* active_doc = nullptr;
        std::unordered_map<std::string, std::string> comp_meta;
        std::shared_ptr<const JsonValue> json_root;
        const JsonValue* active_json = nullptr;
        std::string slot_html;
        std::string slot_file;
        std::uint32_t slot_base_line = 0;
        std::size_t slot_scope       = 0;
        std::unordered_map<std::string, NamedSlotContent> named_slots;
        std::vector<std::string> comp_stack;
    };

    std::string format_code_frame(
        const SourceLoc& loc, TSNode node, std::string_view source)
    {
        if (source.empty()) {
            return { };
        }

        std::vector<std::string_view> lines;
        std::size_t pos = 0;
        while (pos <= source.size()) {
            const std::size_t nl  = source.find('\n', pos);
            std::string_view line = (nl == std::string_view::npos)
                ? source.substr(pos)
                : source.substr(pos, nl - pos);
            if (!line.empty() && line.back() == '\r') {
                line.remove_suffix(1);
            }
            lines.push_back(line);
            if (nl == std::string_view::npos) {
                break;
            }
            pos = nl + 1;
        }

        const TSPoint start = ts_node_start_point(node);
        const TSPoint end   = ts_node_end_point(node);
        if (start.row >= lines.size()) {
            return { };
        }

        const std::size_t first_row = start.row > 0 ? start.row - 1 : 0;
        const std::size_t last_row
            = std::min<std::size_t>(lines.size() - 1, start.row + 1);
        const std::size_t max_num = loc.base_line + last_row + 1;
        const std::size_t width   = std::to_string(max_num).size();

        std::string out;
        for (std::size_t r = first_row; r <= last_row; ++r) {
            const std::size_t display_ln = loc.base_line + r + 1;
            const bool is_err            = (r == start.row);
            out.append(std::format("\n{} {:>{}} | {}", is_err ? ">" : " ",
                display_ln, width, lines[r]));

            if (is_err) {
                const std::string_view err_line = lines[r];
                const std::size_t col
                    = std::min<std::size_t>(start.column, err_line.size());
                std::size_t span = 1;
                if (end.row == start.row && end.column > start.column) {
                    span = std::min<std::size_t>(
                        end.column - start.column, err_line.size() - col);
                } else if (err_line.size() > col) {
                    span = err_line.size() - col;
                }
                span = std::max<std::size_t>(span, 1);

                std::string indent;
                indent.reserve(col);
                for (std::size_t i = 0; i < col; ++i) {
                    indent.push_back(err_line[i] == '\t' ? '\t' : ' ');
                }
                out.append(std::format("\n  {:>{}} | {}{}", "", width, indent,
                    std::string(span, '^')));
            }
        }
        return out;
    }

    std::string format_error(const SourceLoc& loc, TSNode node,
        std::string_view source, std::string_view message,
        std::string_view hint = { })
    {
        std::string out = format_loc(loc, node);
        out.append(": ");
        out.append(message);
        out.append(format_code_frame(loc, node, source));
        if (!hint.empty()) {
            out.append("\n  hint: ");
            out.append(hint);
        }
        return out;
    }

    std::size_t edit_distance(std::string_view a, std::string_view b)
    {
        const std::size_t m = a.size();
        const std::size_t n = b.size();
        std::vector<std::size_t> prev(n + 1);
        std::vector<std::size_t> curr(n + 1);
        for (std::size_t j = 0; j <= n; ++j) {
            prev[j] = j;
        }
        for (std::size_t i = 1; i <= m; ++i) {
            curr[0] = i;
            for (std::size_t j = 1; j <= n; ++j) {
                const std::size_t cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
                curr[j]                = std::min(
                    { prev[j] + 1, curr[j - 1] + 1, prev[j - 1] + cost });
            }
            std::swap(prev, curr);
        }
        return prev[n];
    }

    std::optional<std::string_view> closest_match(
        std::string_view input, std::span<const std::string_view> candidates)
    {
        if (input.empty() || candidates.empty()) {
            return std::nullopt;
        }
        std::size_t best_dist = std::string_view::npos;
        std::string_view best;
        for (const std::string_view cand : candidates) {
            const std::size_t dist = edit_distance(input, cand);
            if (dist < best_dist) {
                best_dist = dist;
                best      = cand;
            }
        }
        const std::size_t max_len = std::max(input.size(), best.size());
        const std::size_t limit   = max_len <= 4 ? 1 : 2;
        if (best_dist <= limit) {
            return best;
        }
        return std::nullopt;
    }

    std::string join_names(std::span<const std::string_view> items)
    {
        std::string out;
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (i > 0) {
                out.append(", ");
            }
            out.append(items[i]);
        }
        return out;
    }

    std::expected<void, std::string> validate_allowed_attrs(TSNode open_tag,
        std::string_view source, const SourceLoc& loc,
        std::string_view tag_name, std::span<const std::string_view> allowed,
        std::string_view extra_hint = { })
    {
        for (const TagAttribute& attr : collect_attributes(open_tag, source)) {
            if (std::ranges::find(allowed, attr.name) != allowed.end()) {
                continue;
            }
            const auto suggestion = closest_match(attr.name, allowed);
            std::string msg       = std::format(
                "Unknown attribute '{}' on <{}>.", attr.name, tag_name);
            if (suggestion.has_value()) {
                msg.append(std::format(" Did you mean '{}'?", *suggestion));
            }
            std::string hint;
            if (!extra_hint.empty()) {
                hint = std::string(extra_hint);
            } else if (allowed.empty()) {
                hint = std::format(
                    "<{}> does not accept any attributes.", tag_name);
            } else {
                hint = std::format("Allowed attributes for <{}>: {}.", tag_name,
                    join_names(allowed));
            }
            return std::unexpected(
                format_error(loc, open_tag, source, msg, hint));
        }
        return { };
    }

    std::expected<void, std::string> validate_bool_attr(TSNode open_tag,
        std::string_view source, const SourceLoc& loc,
        std::string_view tag_name, std::string_view attr_name)
    {
        const auto val = find_attribute(open_tag, source, attr_name);
        if (!val.has_value()) {
            return { };
        }
        if (*val == "true" || *val == "false") {
            return { };
        }
        return std::unexpected(format_error(loc, open_tag, source,
            std::format("Invalid value '{}' for '{}' on <{}>.", *val, attr_name,
                tag_name),
            std::format(
                "Expected 'true' or 'false' for {}=\"...\".", attr_name)));
    }

    std::expected<std::size_t, std::string> validate_uint_attr(TSNode open_tag,
        std::string_view source, const SourceLoc& loc,
        std::string_view tag_name, std::string_view attr_name,
        std::size_t min_val, std::size_t max_val, std::size_t default_val)
    {
        const auto val = find_attribute(open_tag, source, attr_name);
        if (!val.has_value()) {
            return default_val;
        }
        std::size_t parsed = 0;
        const auto [ptr, ec]
            = std::from_chars(val->data(), val->data() + val->size(), parsed);
        if (val->empty() || ec != std::errc { }
            || ptr != val->data() + val->size() || parsed < min_val
            || parsed > max_val) {
            const std::string range = (max_val < 1000)
                ? std::format("an integer between {} and {}", min_val, max_val)
                : (min_val > 0 ? std::format("an integer >= {}", min_val)
                               : std::string("a non-negative integer"));
            return std::unexpected(format_error(loc, open_tag, source,
                std::format("Invalid value '{}' for '{}' on <{}>.", *val,
                    attr_name, tag_name),
                std::format("Expected {} for {}=\"...\".", range, attr_name)));
        }
        return parsed;
    }

    void append_escaped(
        std::string& out, std::string_view text, EscapeMode mode)
    {
        if (mode == ESCAPE_NONE) {
            out.append(text);
            return;
        }
        out.reserve(out.size() + text.size());
        for (const char ch : text) {
            switch (ch) {
            case '&': out.append("&amp;"); break;
            case '<': out.append("&lt;"); break;
            case '>': out.append("&gt;"); break;
            case '"': out.append("&quot;"); break;
            case '\'': out.append("&#39;"); break;
            default: out.push_back(ch); break;
            }
        }
    }

    std::expected<void, std::string> emit_meta_lookup(std::string& out,
        const RenderScope& scope, TSNode open_tag, std::string_view src,
        const SourceLoc& loc, EscapeMode mode,
        std::vector<std::string>* warnings)
    {
        if (auto res
            = validate_allowed_attrs(open_tag, src, loc, "wm-meta", META_ATTRS);
            !res) {
            return res;
        }
        if (auto res = validate_bool_attr(open_tag, src, loc, "wm-meta", "raw");
            !res) {
            return res;
        }

        const auto key       = find_attribute(open_tag, src, "key");
        const auto type_attr = find_attribute(open_tag, src, "type");
        const auto fallback  = find_attribute(open_tag, src, "default");
        const auto raw_attr  = find_attribute(open_tag, src, "raw");

        if (!key.has_value() || key->empty()) {
            return std::unexpected(format_error(loc, open_tag, src,
                "<wm-meta> is missing the required 'key' attribute.",
                "Pass a metadata key, e.g. <wm-meta key=\"title\" />."));
        }

        if (type_attr.has_value() && *type_attr != "comp"
            && *type_attr != "page") {
            return std::unexpected(format_error(loc, open_tag, src,
                std::format("Invalid type '{}' on <wm-meta>.", *type_attr),
                "Expected type=\"comp\" or type=\"page\" (or omit type to "
                "check both)."));
        }

        const EscapeMode effective_mode
            = (raw_attr.has_value() && *raw_attr == "true") ? ESCAPE_NONE
                                                            : mode;
        bool emitted = false;

        const std::string key_str(*key);
        const bool check_comp = !type_attr.has_value() || *type_attr == "comp";
        const bool check_page = !type_attr.has_value() || *type_attr == "page";

        if (check_comp) {
            if (const auto it = scope.comp_meta.find(key_str);
                it != scope.comp_meta.end()) {
                append_escaped(out, it->second, effective_mode);
                emitted = true;
            }
        }
        if (!emitted && check_page && scope.active_doc != nullptr) {
            if (const auto it = scope.active_doc->meta.find(key_str);
                it != scope.active_doc->meta.end()) {
                append_escaped(out, it->second, effective_mode);
                emitted = true;
            }
        }

        if (!emitted) {
            if (fallback.has_value()) {
                append_escaped(out, *fallback, effective_mode);
            } else if (warnings != nullptr) {
                warnings->push_back(format_loc(loc, open_tag) + ": meta key '"
                    + std::string(*key)
                    + "' is not set (add default=\"...\" or guard with "
                      "<wm-if>)");
            }
        }
        return { };
    }

    std::optional<std::string> lookup_env_value(
        std::string_view key, const EnvMap* dotenv)
    {
        if (auto val = get_env(key); val.has_value()) {
            return val;
        }
        if (dotenv != nullptr) {
            if (const auto it = dotenv->find(std::string(key));
                it != dotenv->end()) {
                return it->second;
            }
        }
        return std::nullopt;
    }

    std::expected<void, std::string> emit_env_lookup(std::string& out,
        TSNode open_tag, std::string_view src, const SourceLoc& loc,
        EscapeMode mode, const EnvMap* dotenv,
        std::vector<std::string>* warnings)
    {
        if (auto res = validate_allowed_attrs(
                open_tag, src, loc, "wm-getenv", GETENV_ATTRS);
            !res) {
            return res;
        }
        if (auto res
            = validate_bool_attr(open_tag, src, loc, "wm-getenv", "raw");
            !res) {
            return res;
        }

        const auto key      = find_attribute(open_tag, src, "key");
        const auto fallback = find_attribute(open_tag, src, "default");
        const auto raw_attr = find_attribute(open_tag, src, "raw");

        if (!key.has_value() || key->empty()) {
            return std::unexpected(format_error(loc, open_tag, src,
                "<wm-getenv> is missing the required 'key' attribute.",
                "Pass an environment variable name, e.g. <wm-getenv "
                "key=\"SITE_URL\" />."));
        }

        const EscapeMode effective_mode
            = (raw_attr.has_value() && *raw_attr == "true") ? ESCAPE_NONE
                                                            : mode;
        bool emitted   = false;
        const auto val = lookup_env_value(*key, dotenv);
        if (val.has_value() && !val->empty()) {
            append_escaped(out, *val, effective_mode);
            emitted = true;
        }
        if (!emitted) {
            if (fallback.has_value()) {
                append_escaped(out, *fallback, effective_mode);
            } else if (warnings != nullptr) {
                warnings->push_back(format_loc(loc, open_tag) + ": env var '"
                    + std::string(*key)
                    + "' is not set (add default=\"...\" or export "
                    + std::string(*key) + ")");
            }
        }
        return { };
    }

    std::string_view trim_ascii_ws(std::string_view sv) noexcept
    {
        while (!sv.empty()
            && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\n'
                || sv.front() == '\r')) {
            sv.remove_prefix(1);
        }
        while (!sv.empty()
            && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\n'
                || sv.back() == '\r')) {
            sv.remove_suffix(1);
        }
        return sv;
    }

    std::optional<std::string> lookup_if_value(IfType source, IfCond cond,
        std::string_view key, const RenderScope& scope, const EnvMap* dotenv)
    {
        const std::string key_str(key);

        if (source == IF_TYPE_SLOT) {
            std::string_view raw;
            if (key.empty()) {
                raw = scope.slot_html;
            } else if (const auto it = scope.named_slots.find(key_str);
                it != scope.named_slots.end()) {
                raw = it->second.html;
            }
            const std::string_view trimmed = trim_ascii_ws(raw);
            if (trimmed.empty()) {
                return std::nullopt;
            }
            return std::string(trimmed);
        }

        if (source == IF_TYPE_AUTO || source == IF_TYPE_COMP) {
            if (const auto it = scope.comp_meta.find(key_str);
                it != scope.comp_meta.end()) {
                return it->second;
            }
            if (cond == IF_COND_EXIST && scope.active_json != nullptr) {
                const JsonValue* jv = resolve_json_path(scope.active_json, key);
                if (jv != nullptr && jv->kind == JsonValue::JSON_ARRAY
                    && !jv->array_val.empty()) {
                    return std::to_string(jv->array_val.size());
                }
            }
            if (source == IF_TYPE_COMP) {
                return std::nullopt;
            }
        }

        if (source == IF_TYPE_AUTO || source == IF_TYPE_PAGE) {
            if (scope.active_doc == nullptr) {
                return std::nullopt;
            }
            if (const auto it = scope.active_doc->meta.find(key_str);
                it != scope.active_doc->meta.end()) {
                return it->second;
            }
            return std::nullopt;
        }

        if (source == IF_TYPE_ENV) {
            return lookup_env_value(key, dotenv);
        }

        return std::nullopt;
    }

    std::optional<std::string_view> extract_unclosed_wm_tag(
        std::string_view attr_inner) noexcept
    {
        const std::size_t pos = attr_inner.rfind(WM_TAG_PREFIX);
        if (pos == std::string_view::npos) {
            return std::nullopt;
        }
        if (attr_inner.find('>', pos) != std::string_view::npos) {
            return std::nullopt;
        }
        std::size_t end = pos + 1;
        while (end < attr_inner.size() && attr_inner[end] != ' '
            && attr_inner[end] != '\t' && attr_inner[end] != '\n'
            && attr_inner[end] != '\r' && attr_inner[end] != '/'
            && attr_inner[end] != '>') {
            ++end;
        }
        return attr_inner.substr(pos + 1, end - (pos + 1));
    }

    std::optional<std::string> check_subtree_attr_wm_error(
        TSNode root, std::string_view source, const SourceLoc& loc)
    {
        std::vector<TSNode> stack;
        stack.push_back(root);
        while (!stack.empty()) {
            const TSNode cur = stack.back();
            stack.pop_back();
            if (std::string_view(ts_node_type(cur))
                == "quoted_attribute_value") {
                const std::string_view raw   = node_text(cur, source);
                const std::string_view inner = unquote(raw);
                if (const auto tag = extract_unclosed_wm_tag(inner);
                    tag.has_value()) {
                    return format_error(loc, cur, source,
                        std::format(
                            "Unclosed <{}> tag inside attribute value (likely "
                            "a quote collision).",
                            *tag),
                        std::format(
                            "Use single quotes inside double-quoted attributes "
                            "(or vice versa), e.g. attr=\"...<{} ...>...\".",
                            *tag));
                }
            }
            const std::uint32_t count = ts_node_child_count(cur);
            for (std::uint32_t i = count; i > 0; --i) {
                stack.push_back(ts_node_child(cur, i - 1));
            }
        }
        return std::nullopt;
    }

    std::expected<std::string, std::string> load_resource_text(
        std::string_view resolved_src, const std::filesystem::path& input_dir,
        const SourceLoc& loc, TSNode open_tag, std::string_view source,
        std::string_view tag_name)
    {
        if (resolved_src.starts_with("http://")
            || resolved_src.starts_with("https://")) {
            return fetch_url(resolved_src);
        }

        std::string_view rel(resolved_src);
        while (!rel.empty() && (rel.front() == '/' || rel.front() == '\\')) {
            rel.remove_prefix(1);
        }
        const auto rel_path = std::filesystem::path(rel).lexically_normal();
        bool escapes        = rel_path.empty() || rel_path.is_absolute();
        if (!escapes) {
            for (const auto& part : rel_path) {
                if (part == "..") {
                    escapes = true;
                    break;
                }
            }
        }
        std::error_code ec;
        const auto base_dir = std::filesystem::weakly_canonical(input_dir, ec);
        const auto candidate
            = std::filesystem::weakly_canonical(base_dir / rel_path, ec);
        if (!escapes && (ec || !is_path_within(candidate, base_dir))) {
            escapes = true;
        }
        if (escapes) {
            return std::unexpected(format_error(loc, open_tag, source,
                std::format("<{}> path '{}' escapes the site root directory.",
                    tag_name, resolved_src),
                "Use a relative path inside the site directory, e.g. "
                "src=\"data/items.json\"."));
        }
        return read_file(candidate);
    }

    struct RenderFrame {
        std::string source;
        std::string file_name;
        std::uint32_t base_line = 0;
        std::unique_ptr<TSTree, TreeDeleter> tree;
        std::vector<TSNode> nodes;
        std::uint32_t cursor   = 0;
        std::size_t scope_id   = 0;
        char wrap_quote        = '\0';
        EscapeMode escape_mode = ESCAPE_HTML;
        bool capture_output    = false;
        bool capture_started   = false;
        std::function<std::expected<void, std::string>(std::string&&)>
            on_complete;
    };

    RenderFrame make_frame(std::string source, std::size_t scope_id,
        std::string file_name, std::uint32_t base_line = 0,
        char wrap_quote = '\0', EscapeMode escape_mode = ESCAPE_HTML)
    {
        RenderFrame frame;
        frame.source      = std::move(source);
        frame.file_name   = std::move(file_name);
        frame.base_line   = base_line;
        frame.scope_id    = scope_id;
        frame.wrap_quote  = wrap_quote;
        frame.escape_mode = escape_mode;

        frame.tree = parse_html_tree(frame.source);
        if (frame.tree) {
            frame.nodes.push_back(ts_tree_root_node(frame.tree.get()));
        }
        return frame;
    }

    RenderFrame make_callback_frame(
        std::function<std::expected<void, std::string>(std::string&&)> cb)
    {
        RenderFrame frame;
        frame.on_complete = std::move(cb);
        return frame;
    }

    std::expected<void, std::string> emit_toc(std::string& out,
        const RenderScope& scope, TSNode open_tag, std::string_view src,
        const SourceLoc& loc)
    {
        if (auto res
            = validate_allowed_attrs(open_tag, src, loc, "wm-toc", TOC_ATTRS);
            !res) {
            return res;
        }
        const auto min_res
            = validate_uint_attr(open_tag, src, loc, "wm-toc", "min", 1, 6, 2);
        if (!min_res) {
            return std::unexpected(min_res.error());
        }
        const auto max_res
            = validate_uint_attr(open_tag, src, loc, "wm-toc", "max", 1, 6, 4);
        if (!max_res) {
            return std::unexpected(max_res.error());
        }

        const int min_lvl = static_cast<int>(*min_res);
        const int max_lvl = static_cast<int>(*max_res);
        if (min_lvl > max_lvl) {
            return std::unexpected(format_error(loc, open_tag, src,
                std::format("<wm-toc> has min ({}) greater than max ({}).",
                    min_lvl, max_lvl),
                "Ensure min <= max (both between 1 and 6)."));
        }

        if (scope.active_doc == nullptr || scope.active_doc->headings.empty()) {
            return { };
        }

        std::string items;
        for (const HeadingEntry& h : scope.active_doc->headings) {
            if (h.level < min_lvl || h.level > max_lvl) {
                continue;
            }
            items.append("<li class=\"wm-toc-h");
            items.append(std::to_string(h.level));
            items.append("\"><a href=\"#");
            append_escaped(items, h.id, ESCAPE_HTML);
            items.append("\">");
            append_escaped(items, h.text, ESCAPE_HTML);
            items.append("</a></li>");
        }
        if (!items.empty()) {
            out.append("<nav class=\"wm-toc\"><ul>");
            out.append(items);
            out.append("</ul></nav>");
        }
        return { };
    }

    using EvalAttrMap = std::unordered_map<std::string, std::string>;

    struct TemplateVm {
        const RenderContext& ctx;
        std::vector<RenderScope> scopes;
        std::deque<RenderFrame> frames;
        std::vector<std::string> output_stack;

        std::string& out() { return output_stack.back(); }

        void flush_verbatim(const RenderFrame& frame, std::uint32_t upto)
        {
            if (upto > frame.cursor) {
                out().append(
                    frame.source.data() + frame.cursor, upto - frame.cursor);
            }
        }

        std::expected<void, std::string> eval_attrs_then(
            const RenderFrame& frame, TSNode open_tag,
            std::function<std::expected<void, std::string>(const EvalAttrMap&)>
                finish)
        {
            const std::string_view source = frame.source;
            const SourceLoc loc { frame.file_name, frame.base_line };
            if (const auto err
                = check_subtree_attr_wm_error(open_tag, source, loc);
                err.has_value()) {
                return std::unexpected(*err);
            }

            const auto attrs = collect_attributes(open_tag, source);
            auto resolved    = std::make_shared<EvalAttrMap>();
            std::vector<std::pair<std::string, std::string>> dynamic_attrs;
            for (const TagAttribute& attr : attrs) {
                if (attr.value.find(WM_TAG_PREFIX) != std::string_view::npos) {
                    dynamic_attrs.emplace_back(
                        std::string(attr.name), std::string(attr.value));
                } else {
                    resolved->emplace(
                        std::string(attr.name), std::string(attr.value));
                }
            }

            if (dynamic_attrs.empty()) {
                return finish(*resolved);
            }

            const std::uint32_t tag_line
                = frame.base_line + ts_node_start_point(open_tag).row;
            const std::size_t caller_scope = frame.scope_id;
            const std::string caller_file  = frame.file_name;

            frames.push_back(make_callback_frame(
                [resolved, finish = std::move(finish)](
                    std::string&&) mutable { return finish(*resolved); }));

            for (auto it = dynamic_attrs.rbegin(); it != dynamic_attrs.rend();
                ++it) {
                RenderFrame attr_frame    = make_frame(it->second, caller_scope,
                    caller_file, tag_line, '\0', ESCAPE_NONE);
                attr_frame.capture_output = true;
                std::string key           = it->first;
                attr_frame.on_complete    = [resolved, key = std::move(key)](
                                                std::string&& val) mutable
                    -> std::expected<void, std::string> {
                    resolved->insert_or_assign(key, std::move(val));
                    return { };
                };
                frames.push_back(std::move(attr_frame));
            }
            return { };
        }

        std::expected<void, std::string> finish_if(TSNode node,
            const TagInfo& info, const RenderFrame& frame,
            const EvalAttrMap& resolved)
        {
            const std::string_view source = frame.source;
            const SourceLoc loc { frame.file_name, frame.base_line };

            const auto cond_attr
                = find_attribute(info.open_tag, source, "cond");
            const auto type_attr
                = find_attribute(info.open_tag, source, "type");
            const auto key_attr = find_attribute(info.open_tag, source, "key");

            const IfCond if_cond = classify_if_cond(cond_attr.value_or(""));
            const IfType if_type
                = (!type_attr.has_value() || type_attr->empty())
                ? IF_TYPE_AUTO
                : classify_if_type(*type_attr);

            if (if_cond == IF_COND_NONE) {
                const std::string msg
                    = (!cond_attr.has_value() || cond_attr->empty())
                    ? "<wm-if> is missing the required 'cond' attribute."
                    : std::format("<wm-if> has unknown cond '{}'.", *cond_attr);
                return std::unexpected(format_error(loc, info.open_tag, source,
                    msg,
                    "Use cond=\"exist\", \"eq\", \"neq\", \"match\", \"gt\", "
                    "\"gte\", \"lt\", or \"lte\"."));
            }
            if (if_type == IF_TYPE_NONE) {
                return std::unexpected(format_error(loc, info.open_tag, source,
                    std::format("<wm-if> has unknown type '{}'.",
                        type_attr.value_or("")),
                    "Use type=\"page\", \"comp\", \"env\", or \"slot\" (or "
                    "omit type to check comp then page)."));
            }
            if (if_type != IF_TYPE_SLOT
                && (!key_attr.has_value() || key_attr->empty())) {
                return std::unexpected(format_error(loc, info.open_tag, source,
                    "<wm-if> is missing the required 'key' attribute.",
                    "Specify the key to test, e.g. <wm-if cond=\"exist\" "
                    "key=\"author\">."));
            }

            const auto val_it = resolved.find("value");
            if (if_cond != IF_COND_EXIST && val_it == resolved.end()) {
                return std::unexpected(format_error(loc, info.open_tag, source,
                    std::format(
                        "<wm-if cond=\"{}\"> requires a 'value' attribute.",
                        cond_attr.value_or("")),
                    "Provide value=\"...\" to compare against, or use "
                    "cond=\"exist\"."));
            }
            if (if_cond == IF_COND_EXIST && val_it != resolved.end()
                && ctx.warnings != nullptr) {
                ctx.warnings->push_back(format_loc(loc, info.open_tag)
                    + ": 'value' attribute on <wm-if cond=\"exist\"> is "
                      "ignored");
            }

            const std::string_view expected = val_it != resolved.end()
                ? std::string_view(val_it->second)
                : std::string_view { };
            const std::string_view key_sv   = key_attr.value_or("");
            const auto actual               = lookup_if_value(
                if_type, if_cond, key_sv, scopes[frame.scope_id], ctx.dotenv);
            const std::optional<std::string_view> actual_sv = actual.has_value()
                ? std::optional<std::string_view>(*actual)
                : std::nullopt;
            const bool matched = eval_if_cond(if_cond, actual_sv, expected);

            if (!info.close_tag.has_value()) {
                if (const auto err
                    = check_subtree_attr_wm_error(node, source, loc);
                    err.has_value()) {
                    return std::unexpected(*err);
                }
                return std::unexpected(format_error(loc, info.open_tag, source,
                    "<wm-if> has no closing </wm-if> tag.",
                    "Wrap conditional content between <wm-if ...> and "
                    "</wm-if>."));
            }

            const std::uint32_t body_start = ts_node_end_byte(info.open_tag);
            const std::uint32_t body_end = ts_node_start_byte(*info.close_tag);
            const std::uint32_t body_line
                = frame.base_line + ts_node_end_point(info.open_tag).row;

            std::optional<TSNode> else_node;
            const std::uint32_t if_children = ts_node_child_count(node);
            for (std::uint32_t i = 0; i < if_children; ++i) {
                const TSNode ch = ts_node_child(node, i);
                if (std::string_view(ts_node_type(ch)) == "element") {
                    const TagInfo ch_info = inspect_element(ch, source);
                    if (classify_tag(ch_info.name) == TAG_ELSE) {
                        if (auto res = validate_allowed_attrs(ch_info.open_tag,
                                source, loc, "wm-else", NO_ATTRS);
                            !res) {
                            return res;
                        }
                        else_node = ch;
                        break;
                    }
                }
            }

            if (matched && body_end >= body_start) {
                std::string body;
                if (else_node.has_value()) {
                    const std::uint32_t else_start
                        = ts_node_start_byte(*else_node);
                    const std::uint32_t else_end = ts_node_end_byte(*else_node);
                    if (else_start > body_start) {
                        body.append(source.data() + body_start,
                            else_start - body_start);
                    }
                    if (body_end > else_end) {
                        body.append(
                            source.data() + else_end, body_end - else_end);
                    }
                } else {
                    body.assign(
                        source.data() + body_start, body_end - body_start);
                }
                if (!body.empty()) {
                    frames.push_back(make_frame(std::move(body), frame.scope_id,
                        frame.file_name, body_line, '\0', frame.escape_mode));
                }
            } else if (!matched && else_node.has_value()) {
                const TagInfo else_info = inspect_element(*else_node, source);
                if (else_info.close_tag.has_value()) {
                    const std::uint32_t es
                        = ts_node_end_byte(else_info.open_tag);
                    const std::uint32_t ee
                        = ts_node_start_byte(*else_info.close_tag);
                    const std::uint32_t else_line = frame.base_line
                        + ts_node_end_point(else_info.open_tag).row;
                    if (ee > es) {
                        frames.push_back(
                            make_frame(std::string(source.data() + es, ee - es),
                                frame.scope_id, frame.file_name, else_line,
                                '\0', frame.escape_mode));
                    }
                }
            }

            return { };
        }

        std::expected<void, std::string> handle_if(
            TSNode node, const TagInfo& info, const RenderFrame& frame)
        {
            const std::string_view source = frame.source;
            const SourceLoc loc { frame.file_name, frame.base_line };
            if (auto res = validate_allowed_attrs(
                    info.open_tag, source, loc, "wm-if", IF_ATTRS);
                !res) {
                return res;
            }
            const RenderFrame* frame_ptr = &frame;
            return eval_attrs_then(frame, info.open_tag,
                [this, node, info, frame_ptr](const EvalAttrMap& resolved) {
                    return finish_if(node, info, *frame_ptr, resolved);
                });
        }

        std::expected<void, std::string> finish_comp(TSNode node,
            const TagInfo& info, const RenderFrame& frame,
            const EvalAttrMap& resolved_attrs)
        {
            const std::string_view source = frame.source;
            const SourceLoc loc { frame.file_name, frame.base_line };
            const auto src_it = resolved_attrs.find("src");
            if (src_it == resolved_attrs.end() || src_it->second.empty()) {
                return std::unexpected(format_error(loc, info.open_tag, source,
                    "<wm-comp> is missing the required 'src' attribute.",
                    "Pass a component path under src/comp/, e.g. <wm-comp "
                    "src=\"/base.html\">."));
            }

            const std::string& src_val = src_it->second;
            const auto resolved = resolve_component(ctx.components, src_val);
            if (!resolved.has_value()) {
                const auto norm = normalize_comp_key(src_val);
                std::string expected_path;
                if (norm.has_value()) {
                    expected_path = "src/comp/" + *norm;
                    if (!std::filesystem::path(*norm).has_extension()) {
                        expected_path.append(".html");
                    }
                }
                const std::string msg  = expected_path.empty()
                    ? std::format("Component not found: '{}'.", src_val)
                    : std::format("Component not found: '{}' (expected {}).",
                          src_val, expected_path);
                const std::string hint = expected_path.empty()
                    ? "Check the src=\"...\" path; components live under "
                      "src/comp/."
                    : std::format(
                          "Create {} or check the path passed to src=\"...\".",
                          expected_path);
                return std::unexpected(
                    format_error(loc, info.open_tag, source, msg, hint));
            }

            const auto& [comp_key, comp_html] = *resolved;
            const auto& parent_stack = scopes[frame.scope_id].comp_stack;
            if (std::ranges::find(parent_stack, comp_key)
                != parent_stack.end()) {
                std::string chain;
                for (const std::string& item : parent_stack) {
                    chain.append(item);
                    chain.append(" -> ");
                }
                chain.append(comp_key);
                return std::unexpected(format_error(loc, info.open_tag, source,
                    std::format("Circular component include: {}.", chain),
                    "Remove one of the nested <wm-comp> calls to break the "
                    "cycle."));
            }

            RenderScope child_scope;
            child_scope.current_dir = scopes[frame.scope_id].current_dir;
            child_scope.active_doc  = scopes[frame.scope_id].active_doc;
            child_scope.json_root   = scopes[frame.scope_id].json_root;
            child_scope.active_json = scopes[frame.scope_id].active_json;
            child_scope.slot_scope  = frame.scope_id;
            child_scope.slot_file   = frame.file_name;
            child_scope.comp_stack  = parent_stack;
            child_scope.comp_stack.push_back(comp_key);

            for (const auto& [k, v] : resolved_attrs) {
                if (k == "src") {
                    continue;
                }
                child_scope.comp_meta.emplace(k, v);
            }

            if (info.close_tag.has_value()) {
                const std::uint32_t body_start
                    = ts_node_end_byte(info.open_tag);
                const std::uint32_t body_end
                    = ts_node_start_byte(*info.close_tag);
                child_scope.slot_base_line
                    = frame.base_line + ts_node_end_point(info.open_tag).row;

                std::vector<std::pair<std::uint32_t, std::uint32_t>>
                    slot_ranges;
                const std::uint32_t child_count = ts_node_child_count(node);
                for (std::uint32_t i = 0; i < child_count; ++i) {
                    const TSNode ch = ts_node_child(node, i);
                    if (std::string_view(ts_node_type(ch)) != "element") {
                        continue;
                    }
                    const TagInfo ch_info = inspect_element(ch, source);
                    if (classify_tag(ch_info.name) != TAG_SLOT) {
                        continue;
                    }
                    if (auto res = validate_allowed_attrs(ch_info.open_tag,
                            source, loc, "wm-slot", SLOT_ATTRS);
                        !res) {
                        return res;
                    }
                    const auto slot_name
                        = find_attribute(ch_info.open_tag, source, "name");
                    if (!slot_name.has_value() || slot_name->empty()) {
                        return std::unexpected(
                            format_error(loc, ch_info.open_tag, source,
                                "<wm-slot> is missing the required 'name' "
                                "attribute.",
                                "Provide a slot name, e.g. <wm-slot "
                                "name=\"head\">...</wm-slot>."));
                    }
                    if (!ch_info.close_tag.has_value()) {
                        if (const auto err
                            = check_subtree_attr_wm_error(ch, source, loc);
                            err.has_value()) {
                            return std::unexpected(*err);
                        }
                        return std::unexpected(format_error(loc,
                            ch_info.open_tag, source,
                            "<wm-slot> has no closing </wm-slot> tag.",
                            "Wrap slot content between <wm-slot name=\"...\"> "
                            "and </wm-slot>."));
                    }
                    const std::uint32_t ss = ts_node_end_byte(ch_info.open_tag);
                    const std::uint32_t se
                        = ts_node_start_byte(*ch_info.close_tag);
                    if (se >= ss) {
                        auto& entry
                            = child_scope.named_slots[std::string(*slot_name)];
                        if (entry.html.empty()) {
                            entry.base_line = frame.base_line
                                + ts_node_end_point(ch_info.open_tag).row;
                        }
                        entry.html.append(source.data() + ss, se - ss);
                    }
                    slot_ranges.emplace_back(
                        ts_node_start_byte(ch), ts_node_end_byte(ch));
                }

                if (body_end >= body_start) {
                    std::uint32_t cursor = body_start;
                    for (const auto& [rs, re] : slot_ranges) {
                        if (rs > cursor) {
                            child_scope.slot_html.append(
                                source.data() + cursor, rs - cursor);
                        }
                        cursor = re;
                    }
                    if (body_end > cursor) {
                        child_scope.slot_html.append(
                            source.data() + cursor, body_end - cursor);
                    }
                }
            }

            const std::size_t child_id = scopes.size();
            scopes.push_back(std::move(child_scope));
            frames.push_back(make_frame(*comp_html, child_id,
                "src/comp/" + comp_key, 0, '\0', frame.escape_mode));
            return { };
        }

        std::expected<void, std::string> handle_comp(
            TSNode node, const TagInfo& info, const RenderFrame& frame)
        {
            const RenderFrame* frame_ptr = &frame;
            return eval_attrs_then(frame, info.open_tag,
                [this, node, info, frame_ptr](const EvalAttrMap& resolved) {
                    return finish_comp(node, info, *frame_ptr, resolved);
                });
        }

        std::expected<void, std::string> finish_fetch(const TagInfo& info,
            const RenderFrame& frame, const EvalAttrMap& resolved)
        {
            const std::string_view source = frame.source;
            const SourceLoc loc { frame.file_name, frame.base_line };
            const auto src_it = resolved.find("src");
            if (src_it == resolved.end() || src_it->second.empty()) {
                return std::unexpected(format_error(loc, info.open_tag, source,
                    "<wm-fetch> is missing the required 'src' attribute.",
                    "Provide a file path relative to the site root or an "
                    "http(s):// URL."));
            }

            const std::string& resolved_src = src_it->second;
            const auto fallback
                = find_attribute(info.open_tag, source, "default");
            const auto esc_attr
                = find_attribute(info.open_tag, source, "escape");
            const EscapeMode mode
                = (esc_attr.has_value() && *esc_attr == "true") ? ESCAPE_HTML
                                                                : ESCAPE_NONE;

            auto fetched = load_resource_text(resolved_src, ctx.input_dir, loc,
                info.open_tag, source, "wm-fetch");

            if (!fetched) {
                if (fetched.error().find("escapes the site root directory")
                    != std::string::npos) {
                    return std::unexpected(std::move(fetched.error()));
                }
                if (fallback.has_value()) {
                    append_escaped(out(), *fallback, mode);
                    return { };
                }
                return std::unexpected(format_error(loc, info.open_tag, source,
                    std::format("<wm-fetch> failed to load '{}': {}",
                        resolved_src, fetched.error()),
                    "Check the file path or URL, or add default=\"...\" as a "
                    "fallback."));
            }

            append_escaped(out(), *fetched, mode);
            return { };
        }

        std::expected<void, std::string> handle_fetch(
            const TagInfo& info, const RenderFrame& frame)
        {
            const std::string_view source = frame.source;
            const SourceLoc loc { frame.file_name, frame.base_line };
            if (auto res = validate_allowed_attrs(
                    info.open_tag, source, loc, "wm-fetch", FETCH_ATTRS);
                !res) {
                return res;
            }
            if (auto res = validate_bool_attr(
                    info.open_tag, source, loc, "wm-fetch", "escape");
                !res) {
                return res;
            }
            const RenderFrame* frame_ptr = &frame;
            return eval_attrs_then(frame, info.open_tag,
                [this, info, frame_ptr](const EvalAttrMap& resolved) {
                    return finish_fetch(info, *frame_ptr, resolved);
                });
        }

        std::expected<void, std::string> handle_iter_tags(
            TSNode node, const TagInfo& info, const RenderFrame& frame)
        {
            const std::string_view source = frame.source;
            const SourceLoc loc { frame.file_name, frame.base_line };
            if (auto res = validate_allowed_attrs(
                    info.open_tag, source, loc, "wm-iter", ITER_TAG_ATTRS);
                !res) {
                return res;
            }
            const auto limit_res = validate_uint_attr(info.open_tag, source,
                loc, "wm-iter", "limit", 0, std::size_t { 1000000 }, 0);
            if (!limit_res) {
                return std::unexpected(limit_res.error());
            }
            const auto scope_opt
                = find_attribute(info.open_tag, source, "scope");
            if (scope_opt.has_value() && *scope_opt != "page"
                && *scope_opt != "site") {
                return std::unexpected(format_error(loc, info.open_tag, source,
                    std::format(
                        "Invalid scope '{}' on <wm-iter type=\"tags\">.",
                        *scope_opt),
                    "Expected scope=\"page\" or scope=\"site\"."));
            }
            const auto sort_opt = find_attribute(info.open_tag, source, "sort");
            if (sort_opt.has_value() && !sort_opt->empty()
                && std::ranges::find(ITER_TAG_SORTS, *sort_opt)
                    == ITER_TAG_SORTS.end()) {
                const auto suggestion
                    = closest_match(*sort_opt, ITER_TAG_SORTS);
                std::string msg = std::format(
                    "Invalid sort '{}' on <wm-iter type=\"tags\">.", *sort_opt);
                if (suggestion.has_value()) {
                    msg.append(std::format(" Did you mean '{}'?", *suggestion));
                }
                return std::unexpected(
                    format_error(loc, info.open_tag, source, msg,
                        std::format("Expected one of: {}.",
                            join_names(ITER_TAG_SORTS))));
            }

            if (!info.close_tag.has_value()) {
                if (const auto err
                    = check_subtree_attr_wm_error(node, source, loc);
                    err.has_value()) {
                    return std::unexpected(*err);
                }
                return std::unexpected(format_error(loc, info.open_tag, source,
                    "<wm-iter> has no closing </wm-iter> tag.",
                    "Place repeated content between <wm-iter ...> and "
                    "</wm-iter>."));
            }
            const std::uint32_t body_start = ts_node_end_byte(info.open_tag);
            const std::uint32_t body_end = ts_node_start_byte(*info.close_tag);
            if (body_end < body_start) {
                return { };
            }

            std::string base(find_attribute(info.open_tag, source, "base")
                    .value_or("/tags"));
            while (base.size() > 1 && base.back() == '/') {
                base.pop_back();
            }
            const std::string_view scope_attr = scope_opt.value_or("");
            const std::string_view sort_attr  = sort_opt.value_or("");

            std::vector<TagSummary> items;
            const bool use_site = scope_attr == "site"
                || (scope_attr.empty()
                    && scopes[frame.scope_id].active_doc == nullptr);

            if (!use_site) {
                if (scopes[frame.scope_id].active_doc != nullptr) {
                    const auto it
                        = scopes[frame.scope_id].active_doc->meta.find("tags");
                    if (it != scopes[frame.scope_id].active_doc->meta.end()) {
                        std::unordered_map<std::string, bool> seen;
                        for (const std::string& t : split_tags(it->second)) {
                            const std::string s = slugify(t);
                            if (!s.empty() && seen.emplace(s, true).second) {
                                items.push_back(TagSummary { t, s, 1 });
                            }
                        }
                    }
                }
            } else {
                items = collect_site_tags(ctx.docs);
                if (sort_attr == "-tag_count" || sort_attr == "-count") {
                    std::ranges::stable_sort(
                        items, [](const TagSummary& a, const TagSummary& b) {
                            return a.count != b.count ? a.count > b.count
                                                      : a.slug < b.slug;
                        });
                } else if (sort_attr == "tag_count" || sort_attr == "count") {
                    std::ranges::stable_sort(
                        items, [](const TagSummary& a, const TagSummary& b) {
                            return a.count != b.count ? a.count < b.count
                                                      : a.slug < b.slug;
                        });
                } else if (sort_attr == "-tag" || sort_attr == "-slug") {
                    std::ranges::sort(
                        items, [](const TagSummary& a, const TagSummary& b) {
                            return a.slug > b.slug;
                        });
                }
            }

            if (*limit_res > 0 && items.size() > *limit_res) {
                items.resize(*limit_res);
            }

            const std::uint32_t body_line
                = frame.base_line + ts_node_end_point(info.open_tag).row;
            const std::string body(
                source.data() + body_start, body_end - body_start);

            const std::size_t total = items.size();
            for (std::size_t rev = total; rev > 0; --rev) {
                const std::size_t idx            = rev - 1;
                const TagSummary& item           = items[idx];
                RenderScope iter_scope           = scopes[frame.scope_id];
                iter_scope.comp_meta["tag"]      = item.display;
                iter_scope.comp_meta["tag_slug"] = item.slug;
                iter_scope.comp_meta["tag_url"]  = base + "/" + item.slug + "/";
                iter_scope.comp_meta["tag_count"] = std::to_string(item.count);
                bind_loop_meta(iter_scope.comp_meta, idx, total);
                const std::size_t iter_id = scopes.size();
                scopes.push_back(std::move(iter_scope));
                frames.push_back(make_frame(body, iter_id, frame.file_name,
                    body_line, '\0', frame.escape_mode));
            }
            return { };
        }

        std::expected<void, std::string> finish_iter_json(TSNode node,
            const TagInfo& info, const RenderFrame& frame,
            const EvalAttrMap& resolved)
        {
            const std::string_view source = frame.source;
            const SourceLoc loc { frame.file_name, frame.base_line };

            const auto limit_res = validate_uint_attr(info.open_tag, source,
                loc, "wm-iter", "limit", 0, std::size_t { 1000000 }, 0);
            if (!limit_res) {
                return std::unexpected(limit_res.error());
            }

            if (!info.close_tag.has_value()) {
                if (const auto err
                    = check_subtree_attr_wm_error(node, source, loc);
                    err.has_value()) {
                    return std::unexpected(*err);
                }
                return std::unexpected(format_error(loc, info.open_tag, source,
                    "<wm-iter> has no closing </wm-iter> tag.",
                    "Place repeated content between <wm-iter ...> and "
                    "</wm-iter>."));
            }

            const std::uint32_t body_start = ts_node_end_byte(info.open_tag);
            const std::uint32_t body_end = ts_node_start_byte(*info.close_tag);
            if (body_end < body_start) {
                return { };
            }

            std::shared_ptr<const JsonValue> root_owner;
            const JsonValue* base_val = nullptr;

            const auto src_it = resolved.find("src");
            if (src_it != resolved.end() && !src_it->second.empty()) {
                auto fetched = load_resource_text(src_it->second, ctx.input_dir,
                    loc, info.open_tag, source, "wm-iter");
                if (!fetched) {
                    if (fetched.error().find("escapes the site root directory")
                        != std::string::npos) {
                        return std::unexpected(std::move(fetched.error()));
                    }
                    return std::unexpected(format_error(loc, info.open_tag,
                        source,
                        std::format(
                            "<wm-iter type=\"json\"> failed to load '{}': {}",
                            src_it->second, fetched.error()),
                        "Check the JSON file path or URL."));
                }
                auto parsed = parse_json(*fetched);
                if (!parsed) {
                    return std::unexpected(format_error(loc, info.open_tag,
                        source,
                        std::format(
                            "<wm-iter type=\"json\"> failed to parse '{}': {}",
                            src_it->second, parsed.error()),
                        "Ensure the source contains valid JSON."));
                }
                root_owner
                    = std::make_shared<const JsonValue>(std::move(*parsed));
                base_val = root_owner.get();
            } else {
                const auto& cur_scope = scopes[frame.scope_id];
                if (cur_scope.active_json == nullptr) {
                    return std::unexpected(format_error(loc, info.open_tag,
                        source,
                        "<wm-iter type=\"json\"> is missing the required 'src' "
                        "attribute.",
                        "Pass src=\"data/items.json\" (or nest inside an outer "
                        "<wm-iter type=\"json\"> with key=\"...\")."));
                }
                root_owner = cur_scope.json_root;
                base_val   = cur_scope.active_json;
            }

            const JsonValue* target_val = base_val;
            const auto key_it           = resolved.find("key");
            if (key_it != resolved.end() && !key_it->second.empty()) {
                target_val = resolve_json_path(base_val, key_it->second);
                if (target_val == nullptr
                    || target_val->kind == JsonValue::JSON_NULL) {
                    return { };
                }
                if (target_val->kind != JsonValue::JSON_ARRAY) {
                    return std::unexpected(format_error(loc, info.open_tag,
                        source,
                        std::format("JSON value at key '{}' is not an array.",
                            key_it->second),
                        "Point key=\"...\" at a JSON array field."));
                }
            } else if (target_val->kind != JsonValue::JSON_ARRAY) {
                return std::unexpected(format_error(loc, info.open_tag, source,
                    "JSON root is not an array.",
                    "Pass key=\"...\" to select a nested array field."));
            }

            std::vector<const JsonValue*> items;
            items.reserve(target_val->array_val.size());
            for (const JsonValue& elem : target_val->array_val) {
                items.push_back(&elem);
            }

            const auto sort_it = resolved.find("sort");
            if (sort_it != resolved.end() && !sort_it->second.empty()) {
                const std::string_view sort_attr = sort_it->second;
                const bool descending            = sort_attr.front() == '-';
                const std::string_view sort_key
                    = descending ? sort_attr.substr(1) : sort_attr;

                auto extract_key
                    = [&](const JsonValue* elem) -> std::optional<std::string> {
                    if (sort_key == "value") {
                        return json_scalar_to_string(*elem);
                    }
                    const JsonValue* fv = resolve_json_path(elem, sort_key);
                    return fv != nullptr ? json_scalar_to_string(*fv)
                                         : std::nullopt;
                };

                std::size_t missing = 0;
                for (const JsonValue* elem : items) {
                    const auto v = extract_key(elem);
                    if (!v.has_value() || v->empty()) {
                        ++missing;
                    }
                }
                if (missing > 0 && !items.empty() && ctx.warnings != nullptr) {
                    ctx.warnings->push_back(std::format(
                        "{}: sort key '{}' is missing on {}/{} matched items",
                        format_loc(loc, info.open_tag), sort_key, missing,
                        items.size()));
                }

                std::ranges::stable_sort(
                    items, [&](const JsonValue* a, const JsonValue* b) {
                        const auto va    = extract_key(a);
                        const auto vb    = extract_key(b);
                        const bool has_a = va.has_value() && !va->empty();
                        const bool has_b = vb.has_value() && !vb->empty();
                        if (has_a != has_b) {
                            return has_a;
                        }
                        if (!has_a) {
                            return false;
                        }
                        const int cmp = natural_compare(*va, *vb);
                        return descending ? (cmp > 0) : (cmp < 0);
                    });
            }

            if (*limit_res > 0 && items.size() > *limit_res) {
                items.resize(*limit_res);
            }

            const std::uint32_t body_line
                = frame.base_line + ts_node_end_point(info.open_tag).row;
            const std::string body(
                source.data() + body_start, body_end - body_start);

            const std::size_t total = items.size();
            for (std::size_t rev = total; rev > 0; --rev) {
                const std::size_t idx  = rev - 1;
                const JsonValue* item  = items[idx];
                RenderScope iter_scope = scopes[frame.scope_id];
                iter_scope.json_root   = root_owner;
                iter_scope.active_json = item;
                flatten_json_item(*item, iter_scope.comp_meta);
                bind_loop_meta(iter_scope.comp_meta, idx, total);
                const std::size_t iter_id = scopes.size();
                scopes.push_back(std::move(iter_scope));
                frames.push_back(make_frame(body, iter_id, frame.file_name,
                    body_line, '\0', frame.escape_mode));
            }
            return { };
        }

        std::expected<void, std::string> finish_iter_files(TSNode node,
            const TagInfo& info, const RenderFrame& frame,
            const EvalAttrMap& resolved)
        {
            const std::string_view source = frame.source;
            const SourceLoc loc { frame.file_name, frame.base_line };

            if (auto res = validate_uint_attr(
                    info.open_tag, source, loc, "wm-iter", "depth", 0, 64, 1);
                !res) {
                return std::unexpected(res.error());
            }
            if (auto res = validate_uint_attr(info.open_tag, source, loc,
                    "wm-iter", "limit", 0, std::size_t { 1000000 }, 0);
                !res) {
                return std::unexpected(res.error());
            }
            if (auto res = validate_uint_attr(info.open_tag, source, loc,
                    "wm-iter", "paginate", 1, std::size_t { 1000000 }, 0);
                !res) {
                return std::unexpected(res.error());
            }

            if (!info.close_tag.has_value()) {
                if (const auto err
                    = check_subtree_attr_wm_error(node, source, loc);
                    err.has_value()) {
                    return std::unexpected(*err);
                }
                return std::unexpected(format_error(loc, info.open_tag, source,
                    "<wm-iter> has no closing </wm-iter> tag.",
                    "Place repeated content between <wm-iter ...> and "
                    "</wm-iter>."));
            }
            const std::uint32_t body_start = ts_node_end_byte(info.open_tag);
            const std::uint32_t body_end = ts_node_start_byte(*info.close_tag);
            if (body_end < body_start) {
                return { };
            }

            std::optional<std::string_view> src_override;
            if (const auto it = resolved.find("src"); it != resolved.end()) {
                src_override = it->second;
            }

            const std::uint32_t body_line
                = frame.base_line + ts_node_end_point(info.open_tag).row;
            const std::string body(
                source.data() + body_start, body_end - body_start);
            const auto matched
                = select_iter_docs(ctx.docs, scopes[frame.scope_id].current_dir,
                    info.open_tag, source, ctx.tag_filter, ctx.pagination,
                    src_override, &loc, ctx.warnings);

            const std::size_t total = matched.size();
            for (std::size_t rev = total; rev > 0; --rev) {
                const std::size_t idx  = rev - 1;
                RenderScope iter_scope = scopes[frame.scope_id];
                iter_scope.active_doc  = matched[idx];
                bind_loop_meta(iter_scope.comp_meta, idx, total);
                const std::size_t iter_id = scopes.size();
                scopes.push_back(std::move(iter_scope));
                frames.push_back(make_frame(body, iter_id, frame.file_name,
                    body_line, '\0', frame.escape_mode));
            }
            return { };
        }

        std::expected<void, std::string> handle_iter(
            TSNode node, const TagInfo& info, const RenderFrame& frame)
        {
            const std::string_view source = frame.source;
            const SourceLoc loc { frame.file_name, frame.base_line };
            const auto type_attr
                = find_attribute(info.open_tag, source, "type");
            if (type_attr.has_value()) {
                if (*type_attr == "tags") {
                    return handle_iter_tags(node, info, frame);
                }
                if (*type_attr == "json") {
                    if (auto res = validate_allowed_attrs(info.open_tag, source,
                            loc, "wm-iter", ITER_JSON_ATTRS);
                        !res) {
                        return res;
                    }
                    const RenderFrame* frame_ptr = &frame;
                    return eval_attrs_then(frame, info.open_tag,
                        [this, node, info, frame_ptr](
                            const EvalAttrMap& resolved) {
                            return finish_iter_json(
                                node, info, *frame_ptr, resolved);
                        });
                }
                if (*type_attr != "files") {
                    return std::unexpected(format_error(loc, info.open_tag,
                        source,
                        std::format(
                            "Invalid type '{}' on <wm-iter>.", *type_attr),
                        "Expected type=\"files\" (default), type=\"tags\", or "
                        "type=\"json\"."));
                }
            }

            if (auto res = validate_allowed_attrs(info.open_tag, source, loc,
                    "wm-iter", ITER_FILE_ATTRS,
                    "Allowed attributes for <wm-iter>: type, src, depth, "
                    "accept, ignore, sort, limit, paginate (use type=\"tags\" "
                    "for scope/base or type=\"json\" for key).");
                !res) {
                return res;
            }
            const RenderFrame* frame_ptr = &frame;
            return eval_attrs_then(frame, info.open_tag,
                [this, node, info, frame_ptr](const EvalAttrMap& resolved) {
                    return finish_iter_files(node, info, *frame_ptr, resolved);
                });
        }

        std::expected<std::string, std::string> run()
        {
            while (!frames.empty()) {
                RenderFrame& frame = frames.back();

                if (frame.capture_output && !frame.capture_started) {
                    frame.capture_started = true;
                    output_stack.emplace_back();
                }

                if (frame.nodes.empty()) {
                    flush_verbatim(
                        frame, static_cast<std::uint32_t>(frame.source.size()));
                    if (frame.wrap_quote != '\0') {
                        out().push_back(frame.wrap_quote);
                    }

                    std::string captured;
                    if (frame.capture_output) {
                        captured = std::move(output_stack.back());
                        output_stack.pop_back();
                    }
                    auto cb = std::move(frame.on_complete);
                    frames.pop_back();
                    if (cb) {
                        if (auto res = cb(std::move(captured)); !res) {
                            return std::unexpected(std::move(res.error()));
                        }
                    }
                    continue;
                }

                const TSNode node = frame.nodes.back();
                frame.nodes.pop_back();

                const std::uint32_t start   = ts_node_start_byte(node);
                const std::uint32_t end     = ts_node_end_byte(node);
                const std::string_view type = ts_node_type(node);
                const SourceLoc loc { frame.file_name, frame.base_line };

                if (type == "element") {
                    const TagInfo info = inspect_element(node, frame.source);
                    const TagKind kind = classify_tag(info.name);

                    if (kind == TAG_NONE && info.name.starts_with("wm-")) {
                        const auto suggestion
                            = closest_match(info.name, ALL_WM_TAGS);
                        std::string msg
                            = std::format("Unknown tag <{}>.", info.name);
                        if (suggestion.has_value()) {
                            msg.append(std::format(
                                " Did you mean <{}>?", *suggestion));
                        }
                        return std::unexpected(
                            format_error(loc, info.open_tag, frame.source, msg,
                                std::format("Valid tags: {}.",
                                    join_names(ALL_WM_TAGS))));
                    }
                    if (kind == TAG_ELSE) {
                        return std::unexpected(format_error(loc, info.open_tag,
                            frame.source,
                            "<wm-else> can only be used inside <wm-if>.",
                            "Place <wm-else>...</wm-else> directly inside a "
                            "<wm-if> block."));
                    }
                    if (kind == TAG_SLOT) {
                        return std::unexpected(format_error(loc, info.open_tag,
                            frame.source,
                            "<wm-slot> can only be used directly inside "
                            "<wm-comp>.",
                            "Place <wm-slot name=\"...\">...</wm-slot> as a "
                            "direct child of <wm-comp>."));
                    }

                    if (kind != TAG_NONE) {
                        flush_verbatim(frame, start);
                        frame.cursor = end;

                        switch (kind) {
                        case TAG_MD:
                            if (auto res = validate_allowed_attrs(info.open_tag,
                                    frame.source, loc, "wm-md", NO_ATTRS);
                                !res) {
                                return std::unexpected(std::move(res.error()));
                            }
                            if (scopes[frame.scope_id].active_doc != nullptr) {
                                out().append(
                                    scopes[frame.scope_id].active_doc->html);
                            }
                            break;
                        case TAG_TOC:
                            if (auto res
                                = emit_toc(out(), scopes[frame.scope_id],
                                    info.open_tag, frame.source, loc);
                                !res) {
                                return std::unexpected(std::move(res.error()));
                            }
                            break;
                        case TAG_META:
                            if (auto res = emit_meta_lookup(out(),
                                    scopes[frame.scope_id], info.open_tag,
                                    frame.source, loc, frame.escape_mode,
                                    ctx.warnings);
                                !res) {
                                return std::unexpected(std::move(res.error()));
                            }
                            break;
                        case TAG_GETENV:
                            if (auto res = emit_env_lookup(out(), info.open_tag,
                                    frame.source, loc, frame.escape_mode,
                                    ctx.dotenv, ctx.warnings);
                                !res) {
                                return std::unexpected(std::move(res.error()));
                            }
                            break;
                        case TAG_FETCH:
                            if (auto res = handle_fetch(info, frame); !res) {
                                return std::unexpected(std::move(res.error()));
                            }
                            break;
                        case TAG_COMP_BODY: {
                            if (auto res = validate_allowed_attrs(info.open_tag,
                                    frame.source, loc, "wm-comp-body",
                                    SLOT_ATTRS);
                                !res) {
                                return std::unexpected(std::move(res.error()));
                            }
                            const auto slot_name = find_attribute(
                                info.open_tag, frame.source, "name");
                            const auto& cur_scope = scopes[frame.scope_id];
                            if (slot_name.has_value() && !slot_name->empty()) {
                                const auto it = cur_scope.named_slots.find(
                                    std::string(*slot_name));
                                if (it != cur_scope.named_slots.end()
                                    && !it->second.html.empty()) {
                                    frames.push_back(make_frame(it->second.html,
                                        cur_scope.slot_scope,
                                        cur_scope.slot_file,
                                        it->second.base_line, '\0',
                                        frame.escape_mode));
                                }
                            } else if (!cur_scope.slot_html.empty()) {
                                frames.push_back(make_frame(cur_scope.slot_html,
                                    cur_scope.slot_scope, cur_scope.slot_file,
                                    cur_scope.slot_base_line, '\0',
                                    frame.escape_mode));
                            }
                            break;
                        }
                        case TAG_IF:
                            if (auto res = handle_if(node, info, frame); !res) {
                                return std::unexpected(std::move(res.error()));
                            }
                            break;
                        case TAG_COMP:
                            if (auto res = handle_comp(node, info, frame);
                                !res) {
                                return std::unexpected(std::move(res.error()));
                            }
                            break;
                        case TAG_ITER:
                            if (auto res = handle_iter(node, info, frame);
                                !res) {
                                return std::unexpected(std::move(res.error()));
                            }
                            break;
                        default: break;
                        }
                        continue;
                    }
                }

                if (type == "quoted_attribute_value") {
                    const std::string_view raw = node_text(node, frame.source);
                    if (raw.size() >= 2
                        && raw.find(WM_TAG_PREFIX) != std::string_view::npos) {
                        const std::string_view inner
                            = raw.substr(1, raw.size() - 2);
                        if (const auto bad_tag = extract_unclosed_wm_tag(inner);
                            bad_tag.has_value()) {
                            return std::unexpected(format_error(loc, node,
                                frame.source,
                                std::format(
                                    "Unclosed <{}> tag inside attribute value "
                                    "(likely a quote collision).",
                                    *bad_tag),
                                std::format(
                                    "Use single quotes inside double-quoted "
                                    "attributes (or vice versa), e.g. "
                                    "attr=\"...<{} ...>...\".",
                                    *bad_tag)));
                        }
                        flush_verbatim(frame, start);
                        frame.cursor     = end;
                        const char quote = raw.front();
                        const std::uint32_t bl
                            = frame.base_line + ts_node_start_point(node).row;
                        out().push_back(quote);
                        frames.push_back(
                            make_frame(std::string(inner), frame.scope_id,
                                frame.file_name, bl, quote, frame.escape_mode));
                        continue;
                    }
                }

                if (type == "raw_text") {
                    const std::string_view raw = node_text(node, frame.source);
                    if (raw.find(WM_TAG_PREFIX) != std::string_view::npos) {
                        flush_verbatim(frame, start);
                        frame.cursor = end;
                        const std::uint32_t bl
                            = frame.base_line + ts_node_start_point(node).row;
                        frames.push_back(
                            make_frame(std::string(raw), frame.scope_id,
                                frame.file_name, bl, '\0', frame.escape_mode));
                        continue;
                    }
                }

                const std::uint32_t child_count = ts_node_child_count(node);
                for (std::uint32_t i = child_count; i > 0; --i) {
                    frame.nodes.push_back(ts_node_child(node, i - 1));
                }
            }

            return std::move(output_stack.front());
        }
    };

} // namespace

PaginationSpec inspect_pagination(
    std::string_view html, const RenderContext& ctx)
{
    PaginationSpec spec;
    auto tree = parse_html_tree(html);
    if (!tree) {
        return spec;
    }

    std::vector<TSNode> nodes;
    nodes.push_back(ts_tree_root_node(tree.get()));

    while (!nodes.empty()) {
        const TSNode node = nodes.back();
        nodes.pop_back();

        if (std::string_view(ts_node_type(node)) == "element") {
            const TagInfo info = inspect_element(node, html);
            if (classify_tag(info.name) == TAG_ITER) {
                const std::size_t per_page
                    = parse_size_attr(info.open_tag, html, "paginate", 0);
                if (per_page > 0) {
                    const auto all = select_iter_docs(ctx.docs, ctx.current_dir,
                        info.open_tag, html, ctx.tag_filter, { });
                    spec.per_page  = per_page;
                    spec.total_items = all.size();
                    return spec;
                }
            }
        }

        const std::uint32_t child_count = ts_node_child_count(node);
        for (std::uint32_t i = child_count; i > 0; --i) {
            nodes.push_back(ts_node_child(node, i - 1));
        }
    }

    return spec;
}

std::expected<std::string, std::string> render_html_template(
    std::string_view html, const RenderContext& ctx)
{
    TemplateVm vm { ctx, { }, { }, { std::string { } } };
    vm.output_stack.front().reserve(html.size());

    RenderScope root_scope;
    root_scope.current_dir = ctx.current_dir;
    root_scope.active_doc  = ctx.active_doc;
    vm.scopes.push_back(std::move(root_scope));
    vm.frames.push_back(make_frame(std::string(html), 0, ctx.source_name,
        ctx.base_line, '\0', ctx.escape_mode));

    return vm.run();
}

} // namespace wm
