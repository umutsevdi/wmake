#include "webmake.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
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

    constexpr TagKind classify_tag(std::string_view name) noexcept
    {
        if (name == "wm-md") {
            return TAG_MD;
        }
        if (name == "wm-toc") {
            return TAG_TOC;
        }
        if (name == "wm-meta") {
            return TAG_META;
        }
        if (name == "wm-iter") {
            return TAG_ITER;
        }
        if (name == "wm-comp") {
            return TAG_COMP;
        }
        if (name == "wm-comp-body") {
            return TAG_COMP_BODY;
        }
        if (name == "wm-slot") {
            return TAG_SLOT;
        }
        if (name == "wm-getenv") {
            return TAG_GETENV;
        }
        if (name == "wm-fetch") {
            return TAG_FETCH;
        }
        if (name == "wm-if") {
            return TAG_IF;
        }
        if (name == "wm-else") {
            return TAG_ELSE;
        }
        return TAG_NONE;
    }

    constexpr IfType classify_if_type(std::string_view name) noexcept
    {
        if (name == "page") {
            return IF_TYPE_PAGE;
        }
        if (name == "comp") {
            return IF_TYPE_COMP;
        }
        if (name == "env") {
            return IF_TYPE_ENV;
        }
        return IF_TYPE_NONE;
    }

    constexpr IfCond classify_if_cond(std::string_view name) noexcept
    {
        if (name == "exist") {
            return IF_COND_EXIST;
        }
        if (name == "eq") {
            return IF_COND_EQ;
        }
        if (name == "neq") {
            return IF_COND_NEQ;
        }
        if (name == "match") {
            return IF_COND_MATCH;
        }
        return IF_COND_NONE;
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

    std::vector<TagAttribute> collect_attributes(
        TSNode tag_node, std::string_view src)
    {
        std::vector<TagAttribute> attrs;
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

            if (!found_name.empty()) {
                attrs.push_back(TagAttribute { found_name, found_val });
            }
        }
        return attrs;
    }

    std::optional<std::string_view> find_attribute(TSNode tag_node,
        std::string_view src, std::string_view attr_name) noexcept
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

            if (found_name == attr_name) {
                return found_val;
            }
        }

        return std::nullopt;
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

    void emit_meta_lookup(std::string& out, const RenderScope& scope,
        TSNode open_tag, std::string_view src, const SourceLoc& loc,
        EscapeMode mode, std::vector<std::string>* warnings)
    {
        const auto key       = find_attribute(open_tag, src, "key");
        const auto type_attr = find_attribute(open_tag, src, "type");
        const auto fallback  = find_attribute(open_tag, src, "default");
        const auto raw_attr  = find_attribute(open_tag, src, "raw");
        const EscapeMode effective_mode
            = (raw_attr.has_value() && *raw_attr == "true") ? ESCAPE_NONE
                                                            : mode;
        bool emitted = false;

        if (key.has_value() && !key->empty()) {
            const std::string key_str(*key);
            const bool check_comp
                = !type_attr.has_value() || *type_attr == "comp";
            const bool check_page
                = !type_attr.has_value() || *type_attr == "page";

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
        }

        if (!emitted) {
            if (fallback.has_value()) {
                append_escaped(out, *fallback, effective_mode);
            } else if (warnings != nullptr) {
                warnings->push_back(format_loc(loc, open_tag)
                    + ": missing meta key '" + std::string(key.value_or(""))
                    + "'");
            }
        }
    }

    void emit_env_lookup(std::string& out, TSNode open_tag,
        std::string_view src, const SourceLoc& loc, EscapeMode mode,
        std::vector<std::string>* warnings)
    {
        const auto key      = find_attribute(open_tag, src, "key");
        const auto fallback = find_attribute(open_tag, src, "default");
        const auto raw_attr = find_attribute(open_tag, src, "raw");
        const EscapeMode effective_mode
            = (raw_attr.has_value() && *raw_attr == "true") ? ESCAPE_NONE
                                                            : mode;
        bool emitted = false;
        if (key.has_value() && !key->empty()) {
            const auto val = get_env(*key);
            if (val.has_value() && !val->empty()) {
                append_escaped(out, *val, effective_mode);
                emitted = true;
            }
        }
        if (!emitted) {
            if (fallback.has_value()) {
                append_escaped(out, *fallback, effective_mode);
            } else if (warnings != nullptr) {
                warnings->push_back(format_loc(loc, open_tag)
                    + ": missing env var '" + std::string(key.value_or(""))
                    + "'");
            }
        }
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

    std::string expand_inline_meta(std::string_view raw,
        const RenderScope& scope, const SourceLoc& loc,
        std::vector<std::string>* warnings)
    {
        if (raw.find(WM_TAG_PREFIX) == std::string_view::npos) {
            return std::string(raw);
        }

        TSParser* parser = thread_html_parser();
        std::unique_ptr<TSTree, TreeDeleter> tree(ts_parser_parse_string(parser,
            nullptr, raw.data(), static_cast<std::uint32_t>(raw.size())));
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
                    if (kind == TAG_GETENV) {
                        emit_env_lookup(out, info.open_tag, raw, loc,
                            ESCAPE_NONE, warnings);
                    } else {
                        emit_meta_lookup(out, scope, info.open_tag, raw, loc,
                            ESCAPE_NONE, warnings);
                    }
                    cursor = end;
                    continue;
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

        TSParser* parser = thread_html_parser();
        frame.tree.reset(
            ts_parser_parse_string(parser, nullptr, frame.source.data(),
                static_cast<std::uint32_t>(frame.source.size())));

        if (frame.tree) {
            frame.nodes.push_back(ts_tree_root_node(frame.tree.get()));
        }
        return frame;
    }

    void flush_verbatim(
        std::string& output, const RenderFrame& frame, std::uint32_t upto)
    {
        if (upto > frame.cursor) {
            output.append(
                frame.source.data() + frame.cursor, upto - frame.cursor);
        }
    }

    std::expected<void, std::string> handle_if_tag(TSNode node,
        const TagInfo& info, const std::string& source,
        const std::string& file_name, std::uint32_t base_line,
        std::size_t scope_id, const std::vector<RenderScope>& scopes,
        const RenderContext& ctx, std::vector<RenderFrame>& frames)
    {
        const SourceLoc loc { file_name, base_line };
        const auto cond_attr = find_attribute(info.open_tag, source, "cond");
        const auto type_attr = find_attribute(info.open_tag, source, "type");
        const auto key_attr  = find_attribute(info.open_tag, source, "key");

        const IfCond if_cond = classify_if_cond(cond_attr.value_or(""));
        const IfType if_type = classify_if_type(type_attr.value_or(""));

        if (if_cond == IF_COND_NONE) {
            return std::unexpected(format_loc(loc, info.open_tag)
                + ": <wm-if> invalid or missing 'cond' attribute");
        }
        if (if_type == IF_TYPE_NONE) {
            return std::unexpected(format_loc(loc, info.open_tag)
                + ": <wm-if> invalid or missing 'type' attribute");
        }
        if (!key_attr.has_value() || key_attr->empty()) {
            return std::unexpected(format_loc(loc, info.open_tag)
                + ": <wm-if> missing required 'key' attribute");
        }

        const SourceLoc tag_loc { file_name,
            base_line + ts_node_start_point(info.open_tag).row };
        const auto val_attr = find_attribute(info.open_tag, source, "value");
        const std::string expected = val_attr.has_value()
            ? expand_inline_meta(
                  *val_attr, scopes[scope_id], tag_loc, ctx.warnings)
            : std::string { };

        const auto actual
            = lookup_if_value(if_type, *key_attr, scopes[scope_id]);
        const std::optional<std::string_view> actual_sv = actual.has_value()
            ? std::optional<std::string_view>(*actual)
            : std::nullopt;
        const bool matched = eval_if_cond(if_cond, actual_sv, expected);

        if (!info.close_tag.has_value()) {
            return { };
        }

        const std::uint32_t body_start = ts_node_end_byte(info.open_tag);
        const std::uint32_t body_end   = ts_node_start_byte(*info.close_tag);
        const std::uint32_t body_line
            = base_line + ts_node_end_point(info.open_tag).row;

        std::optional<TSNode> else_node;
        const std::uint32_t if_children = ts_node_child_count(node);
        for (std::uint32_t i = 0; i < if_children; ++i) {
            const TSNode ch = ts_node_child(node, i);
            if (std::string_view(ts_node_type(ch)) == "element") {
                const TagInfo ch_info = inspect_element(ch, source);
                if (classify_tag(ch_info.name) == TAG_ELSE) {
                    else_node = ch;
                    break;
                }
            }
        }

        if (matched && body_end >= body_start) {
            std::string body;
            if (else_node.has_value()) {
                const std::uint32_t else_start = ts_node_start_byte(*else_node);
                const std::uint32_t else_end   = ts_node_end_byte(*else_node);
                if (else_start > body_start) {
                    body.append(
                        source.data() + body_start, else_start - body_start);
                }
                if (body_end > else_end) {
                    body.append(source.data() + else_end, body_end - else_end);
                }
            } else {
                body.assign(source.data() + body_start, body_end - body_start);
            }
            if (!body.empty()) {
                frames.push_back(make_frame(
                    std::move(body), scope_id, file_name, body_line));
            }
        } else if (!matched && else_node.has_value()) {
            const TagInfo else_info = inspect_element(*else_node, source);
            if (else_info.close_tag.has_value()) {
                const std::uint32_t es = ts_node_end_byte(else_info.open_tag);
                const std::uint32_t ee
                    = ts_node_start_byte(*else_info.close_tag);
                const std::uint32_t else_line
                    = base_line + ts_node_end_point(else_info.open_tag).row;
                if (ee > es) {
                    frames.push_back(
                        make_frame(std::string(source.data() + es, ee - es),
                            scope_id, file_name, else_line));
                }
            }
        }

        return { };
    }

    void emit_toc(std::string& out, const RenderScope& scope, TSNode open_tag,
        std::string_view src)
    {
        if (scope.active_doc == nullptr || scope.active_doc->headings.empty()) {
            return;
        }
        const int min_lvl
            = static_cast<int>(parse_size_attr(open_tag, src, "min", 2));
        const int max_lvl
            = static_cast<int>(parse_size_attr(open_tag, src, "max", 4));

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
    }

    std::expected<void, std::string> handle_comp_tag(TSNode node,
        const TagInfo& info, const std::string& source,
        const std::string& file_name, std::uint32_t base_line,
        std::size_t scope_id, std::vector<RenderScope>& scopes,
        const RenderContext& ctx, std::vector<RenderFrame>& frames)
    {
        const SourceLoc loc { file_name, base_line };
        const auto src_attr = find_attribute(info.open_tag, source, "src");
        if (!src_attr.has_value() || src_attr->empty()) {
            return std::unexpected(format_loc(loc, info.open_tag)
                + ": <wm-comp> is missing required 'src' attribute");
        }

        const auto resolved = resolve_component(ctx.components, *src_attr);
        if (!resolved.has_value()) {
            return std::unexpected(format_loc(loc, info.open_tag)
                + ": Component not found: " + std::string(*src_attr));
        }

        const auto& [comp_key, comp_html] = *resolved;
        const auto& parent_stack          = scopes[scope_id].comp_stack;
        if (std::ranges::find(parent_stack, comp_key) != parent_stack.end()) {
            return std::unexpected(format_loc(loc, info.open_tag)
                + ": Circular component inclusion detected: " + comp_key);
        }

        RenderScope child_scope;
        child_scope.current_dir = scopes[scope_id].current_dir;
        child_scope.active_doc  = scopes[scope_id].active_doc;
        child_scope.slot_scope  = scope_id;
        child_scope.slot_file   = file_name;
        child_scope.comp_stack  = parent_stack;
        child_scope.comp_stack.push_back(comp_key);

        const SourceLoc tag_loc { file_name,
            base_line + ts_node_start_point(info.open_tag).row };
        for (const TagAttribute& attr :
            collect_attributes(info.open_tag, source)) {
            if (attr.name == "src") {
                continue;
            }
            child_scope.comp_meta.emplace(std::string(attr.name),
                expand_inline_meta(
                    attr.value, scopes[scope_id], tag_loc, ctx.warnings));
        }

        if (info.close_tag.has_value()) {
            const std::uint32_t body_start = ts_node_end_byte(info.open_tag);
            const std::uint32_t body_end = ts_node_start_byte(*info.close_tag);
            child_scope.slot_base_line
                = base_line + ts_node_end_point(info.open_tag).row;

            std::vector<std::pair<std::uint32_t, std::uint32_t>> slot_ranges;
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
                const auto slot_name
                    = find_attribute(ch_info.open_tag, source, "name");
                if (slot_name.has_value() && !slot_name->empty()
                    && ch_info.close_tag.has_value()) {
                    const std::uint32_t ss = ts_node_end_byte(ch_info.open_tag);
                    const std::uint32_t se
                        = ts_node_start_byte(*ch_info.close_tag);
                    if (se >= ss) {
                        auto& entry
                            = child_scope.named_slots[std::string(*slot_name)];
                        if (entry.html.empty()) {
                            entry.base_line = base_line
                                + ts_node_end_point(ch_info.open_tag).row;
                        }
                        entry.html.append(source.data() + ss, se - ss);
                    }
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

    std::expected<void, std::string> handle_fetch_tag(std::string& output,
        const TagInfo& info, const std::string& source,
        const std::string& file_name, std::uint32_t base_line,
        const RenderScope& scope, const RenderContext& ctx)
    {
        const SourceLoc loc { file_name, base_line };
        const auto src_attr = find_attribute(info.open_tag, source, "src");
        if (!src_attr.has_value() || src_attr->empty()) {
            return std::unexpected(format_loc(loc, info.open_tag)
                + ": <wm-fetch> is missing required 'src' attribute");
        }

        const SourceLoc tag_loc { file_name,
            base_line + ts_node_start_point(info.open_tag).row };
        const std::string resolved_src
            = expand_inline_meta(*src_attr, scope, tag_loc, ctx.warnings);
        const auto fallback = find_attribute(info.open_tag, source, "default");
        const auto esc_attr = find_attribute(info.open_tag, source, "escape");
        const EscapeMode mode = (esc_attr.has_value() && *esc_attr == "true")
            ? ESCAPE_HTML
            : ESCAPE_NONE;

        std::expected<std::string, std::string> fetched;
        if (resolved_src.starts_with("http://")
            || resolved_src.starts_with("https://")) {
            fetched = fetch_url(resolved_src);
        } else {
            std::string_view rel(resolved_src);
            while (!rel.empty() && rel.front() == '/') {
                rel.remove_prefix(1);
            }
            const auto path = ctx.input_dir / std::filesystem::path(rel);
            fetched         = read_file(path);
        }

        if (!fetched) {
            if (fallback.has_value()) {
                append_escaped(output, *fallback, mode);
                return { };
            }
            return std::unexpected(format_loc(loc, info.open_tag)
                + ": <wm-fetch> " + std::move(fetched.error()));
        }

        append_escaped(output, *fetched, mode);
        return { };
    }

    void handle_iter_tag(const TagInfo& info, const std::string& source,
        const std::string& file_name, std::uint32_t base_line,
        std::size_t scope_id, std::vector<RenderScope>& scopes,
        const RenderContext& ctx, std::vector<RenderFrame>& frames)
    {
        if (!info.close_tag.has_value()) {
            return;
        }
        const std::uint32_t body_start = ts_node_end_byte(info.open_tag);
        const std::uint32_t body_end   = ts_node_start_byte(*info.close_tag);
        if (body_end < body_start) {
            return;
        }

        const std::uint32_t body_line
            = base_line + ts_node_end_point(info.open_tag).row;
        const std::string body(
            source.data() + body_start, body_end - body_start);
        const auto matched
            = select_iter_docs(ctx.docs, scopes[scope_id].current_dir,
                info.open_tag, source, ctx.tag_filter, ctx.pagination);

        for (auto it = matched.rbegin(); it != matched.rend(); ++it) {
            RenderScope iter_scope    = scopes[scope_id];
            iter_scope.active_doc     = *it;
            const std::size_t iter_id = scopes.size();
            scopes.push_back(std::move(iter_scope));
            frames.push_back(make_frame(body, iter_id, file_name, body_line));
        }
    }

} // namespace

PaginationSpec inspect_pagination(
    std::string_view html, const RenderContext& ctx)
{
    PaginationSpec spec;
    TSParser* parser = thread_html_parser();
    std::unique_ptr<TSTree, TreeDeleter> tree(ts_parser_parse_string(
        parser, nullptr, html.data(), static_cast<std::uint32_t>(html.size())));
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
    std::string output;
    output.reserve(html.size());

    std::vector<RenderScope> scopes;
    RenderScope root_scope;
    root_scope.current_dir = ctx.current_dir;
    root_scope.active_doc  = ctx.active_doc;
    scopes.push_back(std::move(root_scope));

    std::vector<RenderFrame> frames;
    frames.push_back(make_frame(std::string(html), 0, ctx.source_name, 0));

    while (!frames.empty()) {
        auto& frame = frames.back();

        if (frame.nodes.empty()) {
            flush_verbatim(
                output, frame, static_cast<std::uint32_t>(frame.source.size()));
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
        const std::size_t scope_id  = frame.scope_id;
        const SourceLoc loc { frame.file_name, frame.base_line };

        if (type == "element") {
            const TagInfo info = inspect_element(node, frame.source);
            const TagKind kind = classify_tag(info.name);

            if (kind == TAG_MD) {
                flush_verbatim(output, frame, start);
                if (scopes[scope_id].active_doc != nullptr) {
                    output.append(scopes[scope_id].active_doc->html);
                }
                frame.cursor = end;
                continue;
            }
            if (kind == TAG_TOC) {
                flush_verbatim(output, frame, start);
                emit_toc(output, scopes[scope_id], info.open_tag, frame.source);
                frame.cursor = end;
                continue;
            }
            if (kind == TAG_META) {
                flush_verbatim(output, frame, start);
                emit_meta_lookup(output, scopes[scope_id], info.open_tag,
                    frame.source, loc, ctx.escape_mode, ctx.warnings);
                frame.cursor = end;
                continue;
            }
            if (kind == TAG_GETENV) {
                flush_verbatim(output, frame, start);
                emit_env_lookup(output, info.open_tag, frame.source, loc,
                    ctx.escape_mode, ctx.warnings);
                frame.cursor = end;
                continue;
            }
            if (kind == TAG_FETCH) {
                flush_verbatim(output, frame, start);
                frame.cursor = end;
                if (auto res = handle_fetch_tag(output, info, frame.source,
                        frame.file_name, frame.base_line, scopes[scope_id],
                        ctx);
                    !res) {
                    return std::unexpected(std::move(res.error()));
                }
                continue;
            }
            if (kind == TAG_IF) {
                flush_verbatim(output, frame, start);
                frame.cursor               = end;
                const std::string fn       = frame.file_name;
                const std::uint32_t bl     = frame.base_line;
                const std::string src_copy = frame.source;
                if (auto res = handle_if_tag(node, info, src_copy, fn, bl,
                        scope_id, scopes, ctx, frames);
                    !res) {
                    return std::unexpected(std::move(res.error()));
                }
                continue;
            }
            if (kind == TAG_COMP_BODY) {
                flush_verbatim(output, frame, start);
                frame.cursor = end;
                const auto slot_name
                    = find_attribute(info.open_tag, frame.source, "name");
                const std::size_t slot_scope = scopes[scope_id].slot_scope;
                std::string slot_file        = scopes[scope_id].slot_file;
                if (slot_name.has_value() && !slot_name->empty()) {
                    const auto it = scopes[scope_id].named_slots.find(
                        std::string(*slot_name));
                    if (it != scopes[scope_id].named_slots.end()
                        && !it->second.html.empty()) {
                        std::string html_copy       = it->second.html;
                        const std::uint32_t line_no = it->second.base_line;
                        frames.push_back(make_frame(std::move(html_copy),
                            slot_scope, std::move(slot_file), line_no));
                    }
                } else if (!scopes[scope_id].slot_html.empty()) {
                    std::string slot_copy = scopes[scope_id].slot_html;
                    const std::uint32_t slot_line
                        = scopes[scope_id].slot_base_line;
                    frames.push_back(make_frame(std::move(slot_copy),
                        slot_scope, std::move(slot_file), slot_line));
                }
                continue;
            }
            if (kind == TAG_COMP) {
                flush_verbatim(output, frame, start);
                frame.cursor               = end;
                const std::string fn       = frame.file_name;
                const std::uint32_t bl     = frame.base_line;
                const std::string src_copy = frame.source;
                if (auto res = handle_comp_tag(node, info, src_copy, fn, bl,
                        scope_id, scopes, ctx, frames);
                    !res) {
                    return std::unexpected(std::move(res.error()));
                }
                continue;
            }
            if (kind == TAG_ITER) {
                flush_verbatim(output, frame, start);
                frame.cursor               = end;
                const std::string fn       = frame.file_name;
                const std::uint32_t bl     = frame.base_line;
                const std::string src_copy = frame.source;
                handle_iter_tag(
                    info, src_copy, fn, bl, scope_id, scopes, ctx, frames);
                continue;
            }
        }

        if (type == "quoted_attribute_value") {
            const std::string_view raw = node_text(node, frame.source);
            if (raw.size() >= 2
                && raw.find(WM_TAG_PREFIX) != std::string_view::npos) {
                flush_verbatim(output, frame, start);
                frame.cursor         = end;
                const char quote     = raw.front();
                const std::string fn = frame.file_name;
                const std::uint32_t bl
                    = frame.base_line + ts_node_start_point(node).row;
                std::string inner(raw.substr(1, raw.size() - 2));
                output.push_back(quote);
                frames.push_back(
                    make_frame(std::move(inner), scope_id, fn, bl, quote));
                continue;
            }
        }

        if (type == "raw_text") {
            const std::string_view raw = node_text(node, frame.source);
            if (raw.find(WM_TAG_PREFIX) != std::string_view::npos) {
                flush_verbatim(output, frame, start);
                frame.cursor         = end;
                const std::string fn = frame.file_name;
                const std::uint32_t bl
                    = frame.base_line + ts_node_start_point(node).row;
                frames.push_back(
                    make_frame(std::string(raw), scope_id, fn, bl));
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

} // namespace wm
