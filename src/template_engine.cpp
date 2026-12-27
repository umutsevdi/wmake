#include "webmake.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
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
        TAG_META,
        TAG_ITER,
        TAG_COMP,
        TAG_COMP_BODY,
        TAG_GETENV,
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
        if (name == "wm-getenv") {
            return TAG_GETENV;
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

    std::vector<const MarkdownDoc*> select_iter_docs(
        const std::vector<MarkdownDoc>& docs,
        const std::filesystem::path& current_dir, TSNode open_tag,
        std::string_view src)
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

        std::size_t max_depth = 1;
        if (const auto depth_attr = find_attribute(open_tag, src, "depth")) {
            std::size_t parsed   = 1;
            const auto [ptr, ec] = std::from_chars(depth_attr->data(),
                depth_attr->data() + depth_attr->size(), parsed);
            if (ec == std::errc { }
                && ptr == depth_attr->data() + depth_attr->size()) {
                max_depth = parsed;
            }
        }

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

        return matched;
    }

    struct RenderScope {
        std::filesystem::path current_dir;
        const MarkdownDoc* active_doc = nullptr;
        std::unordered_map<std::string, std::string> comp_meta;
        std::string slot_html;
        std::size_t slot_scope = 0;
        std::vector<std::string> comp_stack;
    };

    void emit_meta_lookup(std::string& out, const RenderScope& scope,
        TSNode open_tag, std::string_view src,
        std::vector<std::string>* warnings)
    {
        const auto key       = find_attribute(open_tag, src, "key");
        const auto type_attr = find_attribute(open_tag, src, "type");
        const auto fallback  = find_attribute(open_tag, src, "default");
        bool emitted         = false;

        if (key.has_value() && !key->empty()) {
            const std::string key_str(*key);
            const bool check_comp
                = !type_attr.has_value() || *type_attr == "comp";
            const bool check_page
                = !type_attr.has_value() || *type_attr == "page";

            if (check_comp) {
                if (const auto it = scope.comp_meta.find(key_str);
                    it != scope.comp_meta.end()) {
                    out.append(it->second);
                    emitted = true;
                }
            }
            if (!emitted && check_page && scope.active_doc != nullptr) {
                if (const auto it = scope.active_doc->meta.find(key_str);
                    it != scope.active_doc->meta.end()) {
                    out.append(it->second);
                    emitted = true;
                }
            }
        }

        if (!emitted) {
            if (fallback.has_value()) {
                out.append(*fallback);
            } else if (warnings != nullptr) {
                warnings->push_back(
                    "missing meta key '" + std::string(key.value_or("")) + "'");
            }
        }
    }

    void emit_env_lookup(std::string& out, TSNode open_tag,
        std::string_view src, std::vector<std::string>* warnings)
    {
        const auto key      = find_attribute(open_tag, src, "key");
        const auto fallback = find_attribute(open_tag, src, "default");
        bool emitted        = false;
        if (key.has_value() && !key->empty()) {
            const std::string name(*key);
            const char* val = std::getenv(name.c_str());
            if (val != nullptr && *val != '\0') {
                out.append(val);
                emitted = true;
            }
        }
        if (!emitted) {
            if (fallback.has_value()) {
                out.append(*fallback);
            } else if (warnings != nullptr) {
                warnings->push_back(
                    "missing env var '" + std::string(key.value_or("")) + "'");
            }
        }
    }

    std::optional<std::string_view> lookup_if_value(
        IfType source, std::string_view key, const RenderScope& scope)
    {
        if (source == IF_TYPE_PAGE) {
            if (scope.active_doc == nullptr) {
                return std::nullopt;
            }
            const auto it = scope.active_doc->meta.find(std::string(key));
            if (it != scope.active_doc->meta.end()) {
                return std::string_view(it->second);
            }
            return std::nullopt;
        }
        if (source == IF_TYPE_COMP) {
            const auto it = scope.comp_meta.find(std::string(key));
            if (it != scope.comp_meta.end()) {
                return std::string_view(it->second);
            }
            return std::nullopt;
        }
        if (source == IF_TYPE_ENV) {
            const std::string name(key);
            const char* val = std::getenv(name.c_str());
            if (val != nullptr) {
                return std::string_view(val);
            }
            return std::nullopt;
        }
        return std::nullopt;
    }

    std::string expand_inline_meta(std::string_view raw,
        const RenderScope& scope, std::vector<std::string>* warnings)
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
                        emit_env_lookup(out, info.open_tag, raw, warnings);
                    } else {
                        emit_meta_lookup(
                            out, scope, info.open_tag, raw, warnings);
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
        std::unique_ptr<TSTree, TreeDeleter> tree;
        std::vector<TSNode> nodes;
        std::uint32_t cursor = 0;
        std::size_t scope_id = 0;
        char wrap_quote      = '\0';
    };

    RenderFrame make_frame(
        std::string source, std::size_t scope_id, char wrap_quote = '\0')
    {
        RenderFrame frame;
        frame.source     = std::move(source);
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

} // namespace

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
    frames.push_back(make_frame(std::string(html), 0));

    while (!frames.empty()) {
        auto& frame = frames.back();

        if (frame.nodes.empty()) {
            if (frame.cursor < frame.source.size()) {
                output.append(frame.source.data() + frame.cursor,
                    frame.source.size() - frame.cursor);
            }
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

        if (type == "element") {
            const TagInfo info = inspect_element(node, frame.source);
            const TagKind kind = classify_tag(info.name);

            if (kind == TAG_MD) {
                if (start > frame.cursor) {
                    output.append(frame.source.data() + frame.cursor,
                        start - frame.cursor);
                }
                if (scopes[scope_id].active_doc != nullptr) {
                    output.append(scopes[scope_id].active_doc->html);
                }
                frame.cursor = end;
                continue;
            }

            if (kind == TAG_META) {
                if (start > frame.cursor) {
                    output.append(frame.source.data() + frame.cursor,
                        start - frame.cursor);
                }
                emit_meta_lookup(output, scopes[scope_id], info.open_tag,
                    frame.source, ctx.warnings);
                frame.cursor = end;
                continue;
            }

            if (kind == TAG_GETENV) {
                if (start > frame.cursor) {
                    output.append(frame.source.data() + frame.cursor,
                        start - frame.cursor);
                }
                emit_env_lookup(
                    output, info.open_tag, frame.source, ctx.warnings);
                frame.cursor = end;
                continue;
            }

            if (kind == TAG_IF) {
                if (start > frame.cursor) {
                    output.append(frame.source.data() + frame.cursor,
                        start - frame.cursor);
                }
                frame.cursor = end;

                const auto cond_attr
                    = find_attribute(info.open_tag, frame.source, "cond");
                const auto type_attr
                    = find_attribute(info.open_tag, frame.source, "type");
                const auto key_attr
                    = find_attribute(info.open_tag, frame.source, "key");

                const IfCond if_cond = classify_if_cond(cond_attr.value_or(""));
                const IfType if_type = classify_if_type(type_attr.value_or(""));

                if (if_cond == IF_COND_NONE) {
                    return std::unexpected(
                        "<wm-if> invalid or missing 'cond' attribute");
                }
                if (if_type == IF_TYPE_NONE) {
                    return std::unexpected(
                        "<wm-if> invalid or missing 'type' attribute");
                }
                if (!key_attr.has_value() || key_attr->empty()) {
                    return std::unexpected(
                        "<wm-if> missing required 'key' attribute");
                }

                const auto val_attr
                    = find_attribute(info.open_tag, frame.source, "value");
                const std::string expected = val_attr.has_value()
                    ? expand_inline_meta(
                          *val_attr, scopes[scope_id], ctx.warnings)
                    : std::string { };

                const auto actual
                    = lookup_if_value(if_type, *key_attr, scopes[scope_id]);
                const bool matched = eval_if_cond(if_cond, actual, expected);

                if (info.close_tag.has_value()) {
                    const std::uint32_t body_start
                        = ts_node_end_byte(info.open_tag);
                    const std::uint32_t body_end
                        = ts_node_start_byte(*info.close_tag);

                    std::optional<TSNode> else_node;
                    const std::uint32_t if_children = ts_node_child_count(node);
                    for (std::uint32_t i = 0; i < if_children; ++i) {
                        const TSNode ch = ts_node_child(node, i);
                        if (std::string_view(ts_node_type(ch)) == "element") {
                            const TagInfo ch_info
                                = inspect_element(ch, frame.source);
                            if (classify_tag(ch_info.name) == TAG_ELSE) {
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
                            const std::uint32_t else_end
                                = ts_node_end_byte(*else_node);
                            if (else_start > body_start) {
                                body.append(frame.source.data() + body_start,
                                    else_start - body_start);
                            }
                            if (body_end > else_end) {
                                body.append(frame.source.data() + else_end,
                                    body_end - else_end);
                            }
                        } else {
                            body.assign(frame.source.data() + body_start,
                                body_end - body_start);
                        }
                        if (!body.empty()) {
                            frames.push_back(
                                make_frame(std::move(body), scope_id));
                        }
                    } else if (!matched && else_node.has_value()) {
                        const TagInfo else_info
                            = inspect_element(*else_node, frame.source);
                        if (else_info.close_tag.has_value()) {
                            const std::uint32_t es
                                = ts_node_end_byte(else_info.open_tag);
                            const std::uint32_t ee
                                = ts_node_start_byte(*else_info.close_tag);
                            if (ee > es) {
                                frames.push_back(make_frame(
                                    std::string(
                                        frame.source.data() + es, ee - es),
                                    scope_id));
                            }
                        }
                    }
                }
                continue;
            }

            if (kind == TAG_COMP_BODY) {
                if (start > frame.cursor) {
                    output.append(frame.source.data() + frame.cursor,
                        start - frame.cursor);
                }
                frame.cursor = end;

                if (!scopes[scope_id].slot_html.empty()) {
                    std::string slot_copy        = scopes[scope_id].slot_html;
                    const std::size_t slot_scope = scopes[scope_id].slot_scope;
                    frames.push_back(
                        make_frame(std::move(slot_copy), slot_scope));
                }
                continue;
            }

            if (kind == TAG_COMP) {
                if (start > frame.cursor) {
                    output.append(frame.source.data() + frame.cursor,
                        start - frame.cursor);
                }
                frame.cursor = end;

                const auto src_attr
                    = find_attribute(info.open_tag, frame.source, "src");
                if (!src_attr.has_value() || src_attr->empty()) {
                    return std::unexpected(
                        "<wm-comp> is missing required 'src' attribute");
                }

                const auto resolved
                    = resolve_component(ctx.components, *src_attr);
                if (!resolved.has_value()) {
                    return std::unexpected(
                        "Component not found: " + std::string(*src_attr));
                }

                const auto& [comp_key, comp_html] = *resolved;
                const auto& parent_stack          = scopes[scope_id].comp_stack;
                if (std::ranges::find(parent_stack, comp_key)
                    != parent_stack.end()) {
                    return std::unexpected(
                        "Circular component inclusion detected: " + comp_key);
                }

                RenderScope child_scope;
                child_scope.current_dir = scopes[scope_id].current_dir;
                child_scope.active_doc  = scopes[scope_id].active_doc;
                child_scope.slot_scope  = scope_id;
                child_scope.comp_stack  = parent_stack;
                child_scope.comp_stack.push_back(comp_key);

                const auto attrs
                    = collect_attributes(info.open_tag, frame.source);
                for (const TagAttribute& attr : attrs) {
                    if (attr.name == "src") {
                        continue;
                    }
                    child_scope.comp_meta.emplace(std::string(attr.name),
                        expand_inline_meta(
                            attr.value, scopes[scope_id], ctx.warnings));
                }

                if (info.close_tag.has_value()) {
                    const std::uint32_t body_start
                        = ts_node_end_byte(info.open_tag);
                    const std::uint32_t body_end
                        = ts_node_start_byte(*info.close_tag);
                    if (body_end >= body_start) {
                        child_scope.slot_html.assign(
                            frame.source.data() + body_start,
                            body_end - body_start);
                    }
                }

                const std::size_t child_id = scopes.size();
                scopes.push_back(std::move(child_scope));
                frames.push_back(make_frame(*comp_html, child_id));
                continue;
            }

            if (kind == TAG_ITER) {
                if (start > frame.cursor) {
                    output.append(frame.source.data() + frame.cursor,
                        start - frame.cursor);
                }
                frame.cursor = end;

                if (info.close_tag.has_value()) {
                    const std::uint32_t body_start
                        = ts_node_end_byte(info.open_tag);
                    const std::uint32_t body_end
                        = ts_node_start_byte(*info.close_tag);

                    if (body_end >= body_start) {
                        const std::string body(frame.source.data() + body_start,
                            body_end - body_start);
                        const auto matched = select_iter_docs(ctx.docs,
                            scopes[scope_id].current_dir, info.open_tag,
                            frame.source);

                        for (auto it = matched.rbegin(); it != matched.rend();
                            ++it) {
                            RenderScope iter_scope    = scopes[scope_id];
                            iter_scope.active_doc     = *it;
                            const std::size_t iter_id = scopes.size();
                            scopes.push_back(std::move(iter_scope));
                            frames.push_back(make_frame(body, iter_id));
                        }
                    }
                }
                continue;
            }
        }

        if (type == "quoted_attribute_value") {
            const std::string_view raw = node_text(node, frame.source);
            if (raw.size() >= 2
                && raw.find(WM_TAG_PREFIX) != std::string_view::npos) {
                if (start > frame.cursor) {
                    output.append(frame.source.data() + frame.cursor,
                        start - frame.cursor);
                }
                frame.cursor = end;

                const char quote = raw.front();
                std::string inner(raw.substr(1, raw.size() - 2));

                output.push_back(quote);
                frames.push_back(make_frame(std::move(inner), scope_id, quote));
                continue;
            }
        }

        if (type == "raw_text") {
            const std::string_view raw = node_text(node, frame.source);
            if (raw.find(WM_TAG_PREFIX) != std::string_view::npos) {
                if (start > frame.cursor) {
                    output.append(frame.source.data() + frame.cursor,
                        start - frame.cursor);
                }
                frame.cursor = end;

                frames.push_back(make_frame(std::string(raw), scope_id));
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
