#include "core/ts_util.h"
#include "core/util.h"
#include "engine/engine_internal.h"
#include "wmake.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

extern "C" {
const TSLanguage* tree_sitter_html(void);
}

namespace wm {

namespace {

    TSParser* thread_html_parser()
    {
        thread_local TsParserPtr parser = [] {
            TsParserPtr p(ts_parser_new());
            ts_parser_set_language(p.get(), tree_sitter_html());
            return p;
        }();
        return parser.get();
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
                    found_name = ts_node_text(part, src);
                } else if (part_type == "quoted_attribute_value"
                    || part_type == "attribute_value") {
                    found_val = strip_quotes(ts_node_text(part, src));
                }
            }

            if (!found_name.empty() && !fn(found_name, found_val)) {
                return;
            }
        }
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

        constexpr char MASK_LEAD   = '\x01';
        constexpr char MASK_DQUOTE = '\x02';
        constexpr char MASK_SQUOTE = '\x03';

        auto restore_display = [](std::string_view line) {
            if (!line.contains(MASK_LEAD)) {
                return std::string(line);
            }
            std::string fixed;
            fixed.reserve(line.size());
            for (std::size_t i = 0; i < line.size(); ++i) {
                if (line[i] == MASK_LEAD && i + 1 < line.size()
                    && (line[i + 1] == MASK_DQUOTE
                        || line[i + 1] == MASK_SQUOTE)) {
                    fixed.push_back('\\');
                    fixed.push_back(line[i + 1] == MASK_DQUOTE ? '"' : '\'');
                    ++i;
                } else {
                    fixed.push_back(line[i]);
                }
            }
            return fixed;
        };

        std::string out;
        for (std::size_t r = first_row; r <= last_row; ++r) {
            const std::size_t display_ln = loc.base_line + r + 1;
            const bool is_err            = (r == start.row);
            out.append(std::format("\n{} {:>{}} | {}", is_err ? ">" : " ",
                display_ln, width, restore_display(lines[r])));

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

} // namespace

TsTreePtr parse_html_tree(std::string_view text)
{
    return TsTreePtr(ts_parser_parse_string(thread_html_parser(), nullptr,
        text.data(), static_cast<std::uint32_t>(text.size())));
}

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
            info.name = ts_node_text(child, src);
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

std::optional<std::string_view> find_attribute(
    TSNode tag_node, std::string_view src, std::string_view attr_name) noexcept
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

bool has_attr_name(
    TSNode tag_node, std::string_view src, std::string_view target) noexcept
{
    bool found = false;
    for_each_attribute(
        tag_node, src, [&](std::string_view name, std::string_view) noexcept {
            if (ascii_iequals(name, target)) {
                found = true;
                return false;
            }
            return true;
        });
    return found;
}

std::optional<std::string_view> find_attr_ci(
    TSNode tag_node, std::string_view src, std::string_view target) noexcept
{
    std::optional<std::string_view> result;
    for_each_attribute(tag_node, src,
        [&](std::string_view name, std::string_view val) noexcept {
            if (ascii_iequals(name, target)) {
                result = val;
                return false;
            }
            return true;
        });
    return result;
}

bool is_non_visual_tag(std::string_view tag) noexcept
{
    if (tag.empty() || tag.starts_with("wm-") || tag.starts_with("WM-")) {
        return true;
    }
    return ascii_iequals(tag, "html") || ascii_iequals(tag, "head")
        || ascii_iequals(tag, "meta") || ascii_iequals(tag, "title")
        || ascii_iequals(tag, "link") || ascii_iequals(tag, "base")
        || ascii_iequals(tag, "style") || ascii_iequals(tag, "script")
        || ascii_iequals(tag, "noscript") || ascii_iequals(tag, "template");
}

bool has_ancestor_tag(
    TSNode node, std::string_view src, std::string_view target) noexcept
{
    TSNode cur = ts_node_parent(node);
    while (!ts_node_is_null(cur)) {
        if (std::string_view(ts_node_type(cur)) == "element") {
            const TagInfo info = inspect_element(cur, src);
            if (ascii_iequals(info.name, target)) {
                return true;
            }
        }
        cur = ts_node_parent(cur);
    }
    return false;
}

bool has_visual_html_ancestor(TSNode node, std::string_view src) noexcept
{
    TSNode cur = ts_node_parent(node);
    while (!ts_node_is_null(cur)) {
        if (std::string_view(ts_node_type(cur)) == "element") {
            const TagInfo info = inspect_element(cur, src);
            if (!is_non_visual_tag(info.name)) {
                return true;
            }
        }
        cur = ts_node_parent(cur);
    }
    return false;
}

bool is_executable_script_type(TSNode open_tag, std::string_view src) noexcept
{
    const auto type_val = find_attr_ci(open_tag, src, "type");
    if (!type_val.has_value() || type_val->empty()) {
        return true;
    }
    return ascii_iequals(*type_val, "text/javascript")
        || ascii_iequals(*type_val, "application/javascript")
        || ascii_iequals(*type_val, "module");
}

std::string_view extract_raw_text_child(
    TSNode elem, std::string_view src) noexcept
{
    const std::uint32_t count = ts_node_child_count(elem);
    for (std::uint32_t i = 0; i < count; ++i) {
        const TSNode ch = ts_node_child(elem, i);
        if (std::string_view(ts_node_type(ch)) == "raw_text") {
            return ts_node_text(ch, src);
        }
    }
    return { };
}

std::string rebuild_open_tag(TSNode open_tag, std::string_view src,
    std::string_view tag_name, std::span<const std::string_view> strip_attrs,
    std::string_view extra_attr)
{
    std::string out;
    out.push_back('<');
    out.append(tag_name);

    const std::uint32_t count = ts_node_child_count(open_tag);
    for (std::uint32_t i = 0; i < count; ++i) {
        const TSNode ch = ts_node_child(open_tag, i);
        if (std::string_view(ts_node_type(ch)) != "attribute") {
            continue;
        }
        std::string_view attr_name;
        const std::uint32_t ac = ts_node_child_count(ch);
        for (std::uint32_t j = 0; j < ac; ++j) {
            const TSNode part = ts_node_child(ch, j);
            if (std::string_view(ts_node_type(part)) == "attribute_name") {
                attr_name = ts_node_text(part, src);
                break;
            }
        }
        bool skip = false;
        for (const std::string_view s : strip_attrs) {
            if (ascii_iequals(attr_name, s)) {
                skip = true;
                break;
            }
        }
        if (!skip) {
            out.push_back(' ');
            out.append(ts_node_text(ch, src));
        }
    }

    if (!extra_attr.empty()) {
        out.push_back(' ');
        out.append(extra_attr);
    }
    out.push_back('>');
    return out;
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
        if (std::string_view(ts_node_type(cur)) == "quoted_attribute_value") {
            const std::string_view raw   = ts_node_text(cur, source);
            const std::string_view inner = strip_quotes(raw);
            if (const auto tag = extract_unclosed_wm_tag(inner);
                tag.has_value()) {
                return format_error(loc, cur, source,
                    std::format("Unclosed <{}> tag inside attribute value "
                                "(likely a quote collision).",
                        *tag),
                    std::format("Use single quotes inside double-quoted "
                                "attributes (or escape inner quotes as \\\" "
                                "/ \\'), e.g. attr=\"...<{} ...>...\".",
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

std::string format_error(const SourceLoc& loc, TSNode node,
    std::string_view source, std::string_view message, std::string_view hint)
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
    std::string_view source, const SourceLoc& loc, std::string_view tag_name,
    std::span<const std::string_view> allowed, std::string_view extra_hint)
{
    for (const TagAttribute& attr : collect_attributes(open_tag, source)) {
        if (std::ranges::contains(allowed, attr.name)) {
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
            hint
                = std::format("<{}> does not accept any attributes.", tag_name);
        } else {
            hint = std::format("Allowed attributes for <{}>: {}.", tag_name,
                join_names(allowed));
        }
        return std::unexpected(format_error(loc, open_tag, source, msg, hint));
    }
    return { };
}

std::expected<void, std::string> validate_bool_attr(TSNode open_tag,
    std::string_view source, const SourceLoc& loc, std::string_view tag_name,
    std::string_view attr_name)
{
    const auto val = find_attribute(open_tag, source, attr_name);
    if (!val.has_value()) {
        return { };
    }
    if (*val == "true" || *val == "false") {
        return { };
    }
    return std::unexpected(format_error(loc, open_tag, source,
        std::format(
            "Invalid value '{}' for '{}' on <{}>.", *val, attr_name, tag_name),
        std::format("Expected 'true' or 'false' for {}=\"...\".", attr_name)));
}

std::expected<std::size_t, std::string> validate_uint_attr(TSNode open_tag,
    std::string_view source, const SourceLoc& loc, std::string_view tag_name,
    std::string_view attr_name, std::size_t min_val, std::size_t max_val,
    std::size_t default_val)
{
    const auto val = find_attribute(open_tag, source, attr_name);
    if (!val.has_value()) {
        return default_val;
    }
    std::size_t parsed = 0;
    const auto [ptr, ec]
        = std::from_chars(val->data(), val->data() + val->size(), parsed);
    if (val->empty() || ec != std::errc { } || ptr != val->data() + val->size()
        || parsed < min_val || parsed > max_val) {
        const std::string range = (max_val < 1000)
            ? std::format("an integer between {} and {}", min_val, max_val)
            : (min_val > 0 ? std::format("an integer >= {}", min_val)
                           : std::string("a non-negative integer"));
        return std::unexpected(format_error(loc, open_tag, source,
            std::format("Invalid value '{}' for '{}' on <{}>.", *val, attr_name,
                tag_name),
            std::format("Expected {} for {}=\"...\".", range, attr_name)));
    }
    return parsed;
}

std::string mask_escaped_wm_attr_quotes(std::string src)
{
    constexpr char MASK_LEAD   = '\x01';
    constexpr char MASK_DQUOTE = '\x02';
    constexpr char MASK_SQUOTE = '\x03';

    if (!src.contains(WM_TAG_PREFIX)
        || (!src.contains("\\\"") && !src.contains("\\'"))) {
        return src;
    }

    std::string out = std::move(src);
    std::size_t i   = 0;

    while (i < out.size()) {
        if (out.compare(i, 4, "<!--") == 0) {
            const std::size_t end = out.find("-->", i + 4);
            if (end == std::string::npos) {
                break;
            }
            i = end + 3;
            continue;
        }
        if (out[i] != '<' || i + 1 >= out.size()) {
            ++i;
            continue;
        }
        const unsigned char next = static_cast<unsigned char>(out[i + 1]);
        if ((next < 'A' || next > 'Z') && (next < 'a' || next > 'z')) {
            ++i;
            continue;
        }

        const std::size_t name_start = i + 1;
        std::size_t name_end         = name_start;
        while (name_end < out.size()
            && (is_ascii_alnum(static_cast<unsigned char>(out[name_end]))
                || out[name_end] == '-' || out[name_end] == ':')) {
            ++name_end;
        }
        const std::string_view tag_name(
            out.data() + name_start, name_end - name_start);
        i = name_end;

        while (i < out.size() && out[i] != '>') {
            if (out[i] == '"' || out[i] == '\'') {
                const char q           = out[i];
                const char mask_second = (q == '"') ? MASK_DQUOTE : MASK_SQUOTE;
                std::size_t j          = i + 1;
                bool seen_wm           = false;
                std::vector<std::size_t> escapes;

                while (j < out.size()) {
                    if (out.compare(j, WM_TAG_PREFIX.size(), WM_TAG_PREFIX)
                        == 0) {
                        seen_wm = true;
                        j += WM_TAG_PREFIX.size();
                        continue;
                    }
                    if (seen_wm && out[j] == '\\' && j + 1 < out.size()
                        && out[j + 1] == q) {
                        escapes.push_back(j);
                        j += 2;
                        continue;
                    }
                    if (out[j] == q) {
                        break;
                    }
                    ++j;
                }

                if (j < out.size() && out[j] == q && !escapes.empty()) {
                    for (const std::size_t pos : escapes) {
                        out[pos]     = MASK_LEAD;
                        out[pos + 1] = mask_second;
                    }
                    i = j + 1;
                    continue;
                }
                i = (j < out.size()) ? (j + 1) : out.size();
                continue;
            }
            ++i;
        }

        if (i < out.size() && out[i] == '>') {
            ++i;
            if (ascii_iequals(tag_name, "script")
                || ascii_iequals(tag_name, "style")) {
                const std::string close_pat
                    = "</" + ascii_lower(tag_name) + ">";
                while (i < out.size()) {
                    if (out[i] == '<' && i + close_pat.size() <= out.size()
                        && ascii_iequals(
                            std::string_view(out.data() + i, close_pat.size()),
                            close_pat)) {
                        i += close_pat.size();
                        break;
                    }
                    ++i;
                }
            }
        }
    }

    return out;
}

std::string unmask_escaped_wm_attr_quotes(std::string_view src)
{
    constexpr char MASK_LEAD   = '\x01';
    constexpr char MASK_DQUOTE = '\x02';
    constexpr char MASK_SQUOTE = '\x03';

    if (!src.contains(MASK_LEAD)) {
        return std::string(src);
    }

    std::string out;
    out.reserve(src.size());
    for (std::size_t i = 0; i < src.size(); ++i) {
        if (src[i] == MASK_LEAD && i + 1 < src.size()
            && (src[i + 1] == MASK_DQUOTE || src[i + 1] == MASK_SQUOTE)) {
            out.push_back(src[i + 1] == MASK_DQUOTE ? '"' : '\'');
            ++i;
        } else {
            out.push_back(src[i]);
        }
    }
    return out;
}

std::expected<std::string, std::string> load_resource_text(
    std::string_view resolved_src, const std::filesystem::path& input_dir,
    const SourceLoc& loc, TSNode open_tag, std::string_view source,
    std::string_view tag_name, std::size_t cached_seconds, bool offline,
    const HttpHeaders& headers,
    std::span<const std::filesystem::path> extra_roots)
{
    if (resolved_src.starts_with("http://")
        || resolved_src.starts_with("https://")) {
        return fetch_url_cached(resolved_src, input_dir / ".wmake-cache",
            cached_seconds, offline, headers);
    }

    std::error_code ec;
    const auto base_dir  = std::filesystem::weakly_canonical(input_dir, ec);
    const auto candidate = ec
        ? std::nullopt
        : resolve_allowed_path(base_dir, resolved_src, extra_roots);
    if (!candidate.has_value()) {
        return std::unexpected(format_error(loc, open_tag, source,
            std::format("<{}> path '{}' escapes the site root directory '{}'.",
                tag_name, resolved_src, base_dir.string()),
            "Use a relative path inside the project root, or pass "
            "--allow-root <dir> to allow reading a parent/monorepo "
            "directory."));
    }
    auto content = read_file(*candidate);
    if (!content) {
        return std::unexpected(
            std::format("{} (resolved to '{}', relative to project root '{}')",
                content.error(), candidate->string(), base_dir.string()));
    }
    return content;
}

std::optional<std::string> extract_html_title(std::string_view html)
{
    auto tree = parse_html_tree(html);
    if (!tree) {
        return std::nullopt;
    }

    std::vector<TSNode> stack;
    stack.push_back(ts_tree_root_node(tree.get()));
    while (!stack.empty()) {
        const TSNode cur = stack.back();
        stack.pop_back();
        if (std::string_view(ts_node_type(cur)) == "element") {
            const TagInfo info = inspect_element(cur, html);
            if (ascii_iequals(info.name, "title")
                && info.close_tag.has_value()) {
                const std::uint32_t s = ts_node_end_byte(info.open_tag);
                const std::uint32_t e = ts_node_start_byte(*info.close_tag);
                if (e > s) {
                    const std::string_view raw
                        = trim_ws(std::string_view(html.data() + s, e - s));
                    if (!raw.empty()) {
                        std::string out;
                        out.reserve(raw.size());
                        for (std::size_t i = 0; i < raw.size(); ++i) {
                            if (raw[i] == '&') {
                                const std::string_view tail = raw.substr(i);
                                if (tail.starts_with("&amp;")) {
                                    out.push_back('&');
                                    i += 4;
                                    continue;
                                }
                                if (tail.starts_with("&lt;")) {
                                    out.push_back('<');
                                    i += 3;
                                    continue;
                                }
                                if (tail.starts_with("&gt;")) {
                                    out.push_back('>');
                                    i += 3;
                                    continue;
                                }
                                if (tail.starts_with("&quot;")) {
                                    out.push_back('"');
                                    i += 5;
                                    continue;
                                }
                                if (tail.starts_with("&#39;")) {
                                    out.push_back('\'');
                                    i += 4;
                                    continue;
                                }
                            }
                            out.push_back(raw[i]);
                        }
                        return out;
                    }
                }
            }
        }
        const std::uint32_t count = ts_node_child_count(cur);
        for (std::uint32_t i = count; i > 0; --i) {
            stack.push_back(ts_node_child(cur, i - 1));
        }
    }
    return std::nullopt;
}

} // namespace wm
