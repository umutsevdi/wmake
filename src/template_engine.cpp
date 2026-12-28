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
        IF_TYPE_PAGE,
        IF_TYPE_COMP,
        IF_TYPE_ENV,
    };

    enum IfCond : std::uint8_t {
        IF_COND_NONE,
        IF_COND_EXIST,
        IF_COND_EQ,
        IF_COND_NEQ,
        IF_COND_MATCH,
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

    constexpr std::array<std::pair<std::string_view, IfType>, 3> IF_TYPE_TABLE
        = { {
            { "page", IF_TYPE_PAGE },
            { "comp", IF_TYPE_COMP },
            { "env", IF_TYPE_ENV },
        } };

    constexpr std::array<std::pair<std::string_view, IfCond>, 4> IF_COND_TABLE
        = { {
            { "exist", IF_COND_EXIST },
            { "eq", IF_COND_EQ },
            { "neq", IF_COND_NEQ },
            { "match", IF_COND_MATCH },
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

    constexpr bool eval_if_cond(IfCond cond,
        std::optional<std::string_view> actual,
        std::string_view expected) noexcept
    {
        switch (cond) {
        case IF_COND_EXIST: return actual.has_value() && !actual->empty();
        case IF_COND_EQ: return actual.value_or("") == expected;
        case IF_COND_NEQ: return actual.value_or("") != expected;
        case IF_COND_MATCH:
            return actual.has_value() && glob_match_any(expected, *actual);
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
        PaginationState pagination)
    {
        std::filesystem::path base_dir = current_dir;
        if (const auto src_attr = find_attribute(open_tag, src, "src")) {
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

            std::ranges::stable_sort(matched,
                [&key, descending](const MarkdownDoc* a, const MarkdownDoc* b) {
                    const auto ita            = a->meta.find(key);
                    const auto itb            = b->meta.find(key);
                    const std::string_view va = ita != a->meta.end()
                        ? std::string_view(ita->second)
                        : std::string_view { };
                    const std::string_view vb = itb != b->meta.end()
                        ? std::string_view(itb->second)
                        : std::string_view { };
                    return descending ? (va > vb) : (va < vb);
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
        std::string slot_html;
        std::string slot_file;
        std::uint32_t slot_base_line = 0;
        std::size_t slot_scope       = 0;
        std::unordered_map<std::string, NamedSlotContent> named_slots;
        std::vector<std::string> comp_stack;
    };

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

    std::expected<void, std::string> emit_env_lookup(std::string& out,
        TSNode open_tag, std::string_view src, const SourceLoc& loc,
        EscapeMode mode, std::vector<std::string>* warnings)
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
        const auto val = get_env(*key);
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

    std::optional<std::string> lookup_if_value(
        IfType source, std::string_view key, const RenderScope& scope)
    {
        if (source == IF_TYPE_PAGE) {
            if (scope.active_doc == nullptr) {
                return std::nullopt;
            }
            if (const auto it = scope.active_doc->meta.find(std::string(key));
                it != scope.active_doc->meta.end()) {
                return it->second;
            }
            return std::nullopt;
        }
        if (source == IF_TYPE_COMP) {
            if (const auto it = scope.comp_meta.find(std::string(key));
                it != scope.comp_meta.end()) {
                return it->second;
            }
            return std::nullopt;
        }
        if (source == IF_TYPE_ENV) {
            return get_env(key);
        }
        return std::nullopt;
    }

    std::expected<std::string, std::string> expand_inline_meta(
        std::string_view raw, const RenderScope& scope, const SourceLoc& loc,
        std::vector<std::string>* warnings)
    {
        if (raw.find(WM_TAG_PREFIX) == std::string_view::npos) {
            return std::string(raw);
        }

        auto tree = parse_html_tree(raw);
        if (!tree) {
            return std::string(raw);
        }

        std::string out;
        out.reserve(raw.size());

        std::vector<TSNode> nodes;
        nodes.push_back(ts_tree_root_node(tree.get()));
        std::uint32_t cursor = 0;

        while (!nodes.empty()) {
            const TSNode node = nodes.back();
            nodes.pop_back();

            const std::uint32_t start   = ts_node_start_byte(node);
            const std::uint32_t end     = ts_node_end_byte(node);
            const std::string_view type = ts_node_type(node);

            if (type == "element") {
                const TagInfo info = inspect_element(node, raw);
                const TagKind kind = classify_tag(info.name);
                if (kind == TAG_META || kind == TAG_GETENV) {
                    if (start > cursor) {
                        out.append(raw.data() + cursor, start - cursor);
                    }
                    auto res = (kind == TAG_GETENV)
                        ? emit_env_lookup(out, info.open_tag, raw, loc,
                              ESCAPE_NONE, warnings)
                        : emit_meta_lookup(out, scope, info.open_tag, raw, loc,
                              ESCAPE_NONE, warnings);
                    if (!res) {
                        return std::unexpected(std::move(res.error()));
                    }
                    cursor = end;
                    continue;
                }
                if (info.name.starts_with("wm-")) {
                    return std::unexpected(format_error(loc, info.open_tag, raw,
                        std::format(
                            "Tag <{}> cannot be used inside an attribute.",
                            info.name),
                        "Only <wm-meta> and <wm-getenv> are supported inside "
                        "attribute values."));
                }
            }

            const std::uint32_t child_count = ts_node_child_count(node);
            for (std::uint32_t i = child_count; i > 0; --i) {
                nodes.push_back(ts_node_child(node, i - 1));
            }
        }

        if (cursor < raw.size()) {
            out.append(raw.data() + cursor, raw.size() - cursor);
        }
        return out;
    }

    struct RenderFrame {
        std::string source;
        std::string file_name;
        std::uint32_t base_line = 0;
        std::unique_ptr<TSTree, TreeDeleter> tree;
        std::vector<TSNode> nodes;
        std::uint32_t cursor = 0;
        std::size_t scope_id = 0;
        char wrap_quote      = '\0';
    };

    RenderFrame make_frame(std::string source, std::size_t scope_id,
        std::string file_name, std::uint32_t base_line = 0,
        char wrap_quote = '\0')
    {
        RenderFrame frame;
        frame.source     = std::move(source);
        frame.file_name  = std::move(file_name);
        frame.base_line  = base_line;
        frame.scope_id   = scope_id;
        frame.wrap_quote = wrap_quote;

        frame.tree = parse_html_tree(frame.source);
        if (frame.tree) {
            frame.nodes.push_back(ts_tree_root_node(frame.tree.get()));
        }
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

    struct TemplateVm {
        const RenderContext& ctx;
        std::vector<RenderScope> scopes;
        std::deque<RenderFrame> frames;
        std::string output;

        void flush_verbatim(const RenderFrame& frame, std::uint32_t upto)
        {
            if (upto > frame.cursor) {
                output.append(
                    frame.source.data() + frame.cursor, upto - frame.cursor);
            }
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
            const auto cond_attr
                = find_attribute(info.open_tag, source, "cond");
            const auto type_attr
                = find_attribute(info.open_tag, source, "type");
            const auto key_attr = find_attribute(info.open_tag, source, "key");

            const IfCond if_cond = classify_if_cond(cond_attr.value_or(""));
            const IfType if_type = classify_if_type(type_attr.value_or(""));

            if (if_cond == IF_COND_NONE) {
                const std::string msg
                    = (!cond_attr.has_value() || cond_attr->empty())
                    ? "<wm-if> is missing the required 'cond' attribute."
                    : std::format("<wm-if> has unknown cond '{}'.", *cond_attr);
                return std::unexpected(format_error(loc, info.open_tag, source,
                    msg, "Use cond=\"exist\", \"eq\", \"neq\", or \"match\"."));
            }
            if (if_type == IF_TYPE_NONE) {
                const std::string msg
                    = (!type_attr.has_value() || type_attr->empty())
                    ? "<wm-if> is missing the required 'type' attribute."
                    : std::format("<wm-if> has unknown type '{}'.", *type_attr);
                return std::unexpected(
                    format_error(loc, info.open_tag, source, msg,
                        "Use type=\"page\" (frontmatter), \"comp\" (component "
                        "args), or \"env\" (environment)."));
            }
            if (!key_attr.has_value() || key_attr->empty()) {
                return std::unexpected(format_error(loc, info.open_tag, source,
                    "<wm-if> is missing the required 'key' attribute.",
                    "Specify the key to test, e.g. <wm-if cond=\"exist\" "
                    "type=\"page\" key=\"author\">."));
            }

            const auto val_attr
                = find_attribute(info.open_tag, source, "value");
            if (if_cond != IF_COND_EXIST && !val_attr.has_value()) {
                return std::unexpected(format_error(loc, info.open_tag, source,
                    std::format(
                        "<wm-if cond=\"{}\"> requires a 'value' attribute.",
                        cond_attr.value_or("")),
                    "Provide value=\"...\" to compare against, or use "
                    "cond=\"exist\"."));
            }
            if (if_cond == IF_COND_EXIST && val_attr.has_value()
                && ctx.warnings != nullptr) {
                ctx.warnings->push_back(format_loc(loc, info.open_tag)
                    + ": 'value' attribute on <wm-if cond=\"exist\"> is "
                      "ignored");
            }

            const SourceLoc tag_loc { frame.file_name,
                frame.base_line + ts_node_start_point(info.open_tag).row };
            std::string expected;
            if (val_attr.has_value()) {
                auto exp_res = expand_inline_meta(
                    *val_attr, scopes[frame.scope_id], tag_loc, ctx.warnings);
                if (!exp_res) {
                    return std::unexpected(std::move(exp_res.error()));
                }
                expected = std::move(*exp_res);
            }

            const auto actual
                = lookup_if_value(if_type, *key_attr, scopes[frame.scope_id]);
            const std::optional<std::string_view> actual_sv = actual.has_value()
                ? std::optional<std::string_view>(*actual)
                : std::nullopt;
            const bool matched = eval_if_cond(if_cond, actual_sv, expected);

            if (!info.close_tag.has_value()) {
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
                        frame.file_name, body_line));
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
                                frame.scope_id, frame.file_name, else_line));
                    }
                }
            }

            return { };
        }

        std::expected<void, std::string> handle_comp(
            TSNode node, const TagInfo& info, const RenderFrame& frame)
        {
            const std::string_view source = frame.source;
            const SourceLoc loc { frame.file_name, frame.base_line };
            const auto src_attr = find_attribute(info.open_tag, source, "src");
            if (!src_attr.has_value() || src_attr->empty()) {
                return std::unexpected(format_error(loc, info.open_tag, source,
                    "<wm-comp> is missing the required 'src' attribute.",
                    "Pass a component path under src/comp/, e.g. <wm-comp "
                    "src=\"/base.html\">."));
            }

            const auto resolved = resolve_component(ctx.components, *src_attr);
            if (!resolved.has_value()) {
                const auto norm = normalize_comp_key(*src_attr);
                std::string expected_path;
                if (norm.has_value()) {
                    expected_path = "src/comp/" + *norm;
                    if (!std::filesystem::path(*norm).has_extension()) {
                        expected_path.append(".html");
                    }
                }
                const std::string msg  = expected_path.empty()
                    ? std::format("Component not found: '{}'.", *src_attr)
                    : std::format("Component not found: '{}' (expected {}).",
                          *src_attr, expected_path);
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
            child_scope.slot_scope  = frame.scope_id;
            child_scope.slot_file   = frame.file_name;
            child_scope.comp_stack  = parent_stack;
            child_scope.comp_stack.push_back(comp_key);

            const SourceLoc tag_loc { frame.file_name,
                frame.base_line + ts_node_start_point(info.open_tag).row };
            for (const TagAttribute& attr :
                collect_attributes(info.open_tag, source)) {
                if (attr.name == "src") {
                    continue;
                }
                auto expanded = expand_inline_meta(
                    attr.value, scopes[frame.scope_id], tag_loc, ctx.warnings);
                if (!expanded) {
                    return std::unexpected(std::move(expanded.error()));
                }
                child_scope.comp_meta.emplace(
                    std::string(attr.name), std::move(*expanded));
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
            frames.push_back(
                make_frame(*comp_html, child_id, "src/comp/" + comp_key, 0));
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
            const auto src_attr = find_attribute(info.open_tag, source, "src");
            if (!src_attr.has_value() || src_attr->empty()) {
                return std::unexpected(format_error(loc, info.open_tag, source,
                    "<wm-fetch> is missing the required 'src' attribute.",
                    "Provide a file path relative to the site root or an "
                    "http(s):// URL."));
            }

            const SourceLoc tag_loc { frame.file_name,
                frame.base_line + ts_node_start_point(info.open_tag).row };
            auto resolved_res = expand_inline_meta(
                *src_attr, scopes[frame.scope_id], tag_loc, ctx.warnings);
            if (!resolved_res) {
                return std::unexpected(std::move(resolved_res.error()));
            }
            const std::string resolved_src = std::move(*resolved_res);
            const auto fallback
                = find_attribute(info.open_tag, source, "default");
            const auto esc_attr
                = find_attribute(info.open_tag, source, "escape");
            const EscapeMode mode
                = (esc_attr.has_value() && *esc_attr == "true") ? ESCAPE_HTML
                                                                : ESCAPE_NONE;

            std::expected<std::string, std::string> fetched;
            if (resolved_src.starts_with("http://")
                || resolved_src.starts_with("https://")) {
                fetched = fetch_url(resolved_src);
            } else {
                std::string_view rel(resolved_src);
                while (!rel.empty()
                    && (rel.front() == '/' || rel.front() == '\\')) {
                    rel.remove_prefix(1);
                }
                const auto rel_path
                    = std::filesystem::path(rel).lexically_normal();
                bool escapes = rel_path.empty() || rel_path.is_absolute();
                if (!escapes) {
                    for (const auto& part : rel_path) {
                        if (part == "..") {
                            escapes = true;
                            break;
                        }
                    }
                }
                std::error_code ec;
                const auto base_dir
                    = std::filesystem::weakly_canonical(ctx.input_dir, ec);
                const auto candidate = std::filesystem::weakly_canonical(
                    base_dir / rel_path, ec);
                if (!escapes && (ec || !is_path_within(candidate, base_dir))) {
                    escapes = true;
                }
                if (escapes) {
                    return std::unexpected(format_error(loc, info.open_tag,
                        source,
                        std::format("<wm-fetch> path '{}' escapes the site "
                                    "root directory.",
                            resolved_src),
                        "Use a relative path inside the site directory, e.g. "
                        "src=\"static/logo.svg\"."));
                }
                fetched = read_file(candidate);
            }

            if (!fetched) {
                if (fallback.has_value()) {
                    append_escaped(output, *fallback, mode);
                    return { };
                }
                return std::unexpected(format_error(loc, info.open_tag, source,
                    std::format("<wm-fetch> failed to load '{}': {}",
                        resolved_src, fetched.error()),
                    "Check the file path or URL, or add default=\"...\" as a "
                    "fallback."));
            }

            append_escaped(output, *fetched, mode);
            return { };
        }

        std::expected<void, std::string> handle_iter_tags(
            const TagInfo& info, const RenderFrame& frame)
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

            for (auto it = items.rbegin(); it != items.rend(); ++it) {
                RenderScope iter_scope            = scopes[frame.scope_id];
                iter_scope.comp_meta["tag"]       = it->display;
                iter_scope.comp_meta["tag_slug"]  = it->slug;
                iter_scope.comp_meta["tag_url"]   = base + "/" + it->slug + "/";
                iter_scope.comp_meta["tag_count"] = std::to_string(it->count);
                const std::size_t iter_id         = scopes.size();
                scopes.push_back(std::move(iter_scope));
                frames.push_back(
                    make_frame(body, iter_id, frame.file_name, body_line));
            }
            return { };
        }

        std::expected<void, std::string> handle_iter(
            const TagInfo& info, const RenderFrame& frame)
        {
            const std::string_view source = frame.source;
            const SourceLoc loc { frame.file_name, frame.base_line };
            const auto type_attr
                = find_attribute(info.open_tag, source, "type");
            if (type_attr.has_value()) {
                if (*type_attr == "tags") {
                    return handle_iter_tags(info, frame);
                }
                if (*type_attr != "files") {
                    return std::unexpected(format_error(loc, info.open_tag,
                        source,
                        std::format(
                            "Invalid type '{}' on <wm-iter>.", *type_attr),
                        "Expected type=\"files\" (default) or type=\"tags\"."));
                }
            }

            if (auto res = validate_allowed_attrs(info.open_tag, source, loc,
                    "wm-iter", ITER_FILE_ATTRS,
                    "Allowed attributes for <wm-iter>: type, src, depth, "
                    "accept, ignore, sort, limit, paginate (use type=\"tags\" "
                    "for scope/base).");
                !res) {
                return res;
            }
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

            const std::uint32_t body_line
                = frame.base_line + ts_node_end_point(info.open_tag).row;
            const std::string body(
                source.data() + body_start, body_end - body_start);
            const auto matched
                = select_iter_docs(ctx.docs, scopes[frame.scope_id].current_dir,
                    info.open_tag, source, ctx.tag_filter, ctx.pagination);

            for (auto it = matched.rbegin(); it != matched.rend(); ++it) {
                RenderScope iter_scope    = scopes[frame.scope_id];
                iter_scope.active_doc     = *it;
                const std::size_t iter_id = scopes.size();
                scopes.push_back(std::move(iter_scope));
                frames.push_back(
                    make_frame(body, iter_id, frame.file_name, body_line));
            }
            return { };
        }

        std::expected<std::string, std::string> run()
        {
            while (!frames.empty()) {
                RenderFrame& frame = frames.back();

                if (frame.nodes.empty()) {
                    flush_verbatim(
                        frame, static_cast<std::uint32_t>(frame.source.size()));
                    if (frame.wrap_quote != '\0') {
                        output.push_back(frame.wrap_quote);
                    }
                    frames.pop_back();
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
                                output.append(
                                    scopes[frame.scope_id].active_doc->html);
                            }
                            break;
                        case TAG_TOC:
                            if (auto res
                                = emit_toc(output, scopes[frame.scope_id],
                                    info.open_tag, frame.source, loc);
                                !res) {
                                return std::unexpected(std::move(res.error()));
                            }
                            break;
                        case TAG_META:
                            if (auto res = emit_meta_lookup(output,
                                    scopes[frame.scope_id], info.open_tag,
                                    frame.source, loc, ctx.escape_mode,
                                    ctx.warnings);
                                !res) {
                                return std::unexpected(std::move(res.error()));
                            }
                            break;
                        case TAG_GETENV:
                            if (auto res = emit_env_lookup(output,
                                    info.open_tag, frame.source, loc,
                                    ctx.escape_mode, ctx.warnings);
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
                                        it->second.base_line));
                                }
                            } else if (!cur_scope.slot_html.empty()) {
                                frames.push_back(make_frame(cur_scope.slot_html,
                                    cur_scope.slot_scope, cur_scope.slot_file,
                                    cur_scope.slot_base_line));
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
                            if (auto res = handle_iter(info, frame); !res) {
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
                        flush_verbatim(frame, start);
                        frame.cursor     = end;
                        const char quote = raw.front();
                        const std::uint32_t bl
                            = frame.base_line + ts_node_start_point(node).row;
                        output.push_back(quote);
                        frames.push_back(make_frame(
                            std::string(raw.substr(1, raw.size() - 2)),
                            frame.scope_id, frame.file_name, bl, quote));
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
                        frames.push_back(make_frame(std::string(raw),
                            frame.scope_id, frame.file_name, bl));
                        continue;
                    }
                }

                const std::uint32_t child_count = ts_node_child_count(node);
                for (std::uint32_t i = child_count; i > 0; --i) {
                    frame.nodes.push_back(ts_node_child(node, i - 1));
                }
            }

            return output;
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
    TemplateVm vm { ctx, { }, { }, { } };
    vm.output.reserve(html.size());

    RenderScope root_scope;
    root_scope.current_dir = ctx.current_dir;
    root_scope.active_doc  = ctx.active_doc;
    vm.scopes.push_back(std::move(root_scope));
    vm.frames.push_back(make_frame(std::string(html), 0, ctx.source_name, 0));

    return vm.run();
}

} // namespace wm
