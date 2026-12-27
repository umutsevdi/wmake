#include "webmake.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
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

    enum TagKind : std::uint8_t {
        TAG_NONE,
        TAG_MD,
        TAG_MD_META,
        TAG_ITER,
    };

    constexpr std::string_view WEBMAKE_TAG_PREFIX = "<webmake-";

    constexpr TagKind classify_tag(std::string_view name) noexcept
    {
        if (name == "webmake-md") {
            return TAG_MD;
        }
        if (name == "webmake-md-meta") {
            return TAG_MD_META;
        }
        if (name == "webmake-iter") {
            return TAG_ITER;
        }
        return TAG_NONE;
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

    struct RenderFrame {
        std::string source;
        std::unique_ptr<TSTree, TreeDeleter> tree;
        std::vector<TSNode> nodes;
        std::uint32_t cursor = 0;
        std::filesystem::path current_dir;
        const MarkdownDoc* active_doc = nullptr;
        char wrap_quote               = '\0';
    };

    RenderFrame make_frame(std::string source,
        std::filesystem::path current_dir, const MarkdownDoc* active_doc,
        char wrap_quote = '\0')
    {
        RenderFrame frame;
        frame.source      = std::move(source);
        frame.current_dir = std::move(current_dir);
        frame.active_doc  = active_doc;
        frame.wrap_quote  = wrap_quote;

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

std::string render_html_template(
    std::string_view html, const RenderContext& ctx)
{
    std::string output;
    output.reserve(html.size());

    std::vector<RenderFrame> frames;
    frames.push_back(
        make_frame(std::string(html), ctx.current_dir, ctx.active_doc));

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

        if (type == "element") {
            const TagInfo info = inspect_element(node, frame.source);
            const TagKind kind = classify_tag(info.name);

            if (kind == TAG_MD) {
                if (start > frame.cursor) {
                    output.append(frame.source.data() + frame.cursor,
                        start - frame.cursor);
                }
                if (frame.active_doc != nullptr) {
                    output.append(frame.active_doc->html);
                }
                frame.cursor = end;
                continue;
            }

            if (kind == TAG_MD_META) {
                if (start > frame.cursor) {
                    output.append(frame.source.data() + frame.cursor,
                        start - frame.cursor);
                }
                const auto key
                    = find_attribute(info.open_tag, frame.source, "key");
                const auto fallback
                    = find_attribute(info.open_tag, frame.source, "default");
                bool emitted = false;
                if (key.has_value() && frame.active_doc != nullptr) {
                    const auto it
                        = frame.active_doc->meta.find(std::string(*key));
                    if (it != frame.active_doc->meta.end()) {
                        output.append(it->second);
                        emitted = true;
                    }
                }
                if (!emitted && fallback.has_value()) {
                    output.append(*fallback);
                }
                frame.cursor = end;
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
                            frame.current_dir, info.open_tag, frame.source);
                        const auto cur_dir = frame.current_dir;

                        for (auto it = matched.rbegin(); it != matched.rend();
                            ++it) {
                            frames.push_back(make_frame(body, cur_dir, *it));
                        }
                    }
                }
                continue;
            }
        }

        if (type == "quoted_attribute_value") {
            const std::string_view raw = node_text(node, frame.source);
            if (raw.size() >= 2
                && raw.find(WEBMAKE_TAG_PREFIX) != std::string_view::npos) {
                if (start > frame.cursor) {
                    output.append(frame.source.data() + frame.cursor,
                        start - frame.cursor);
                }
                frame.cursor = end;

                const char quote = raw.front();
                std::string inner(raw.substr(1, raw.size() - 2));
                const auto cur_dir        = frame.current_dir;
                const MarkdownDoc* active = frame.active_doc;

                output.push_back(quote);
                frames.push_back(
                    make_frame(std::move(inner), cur_dir, active, quote));
                continue;
            }
        }

        if (type == "raw_text") {
            const std::string_view raw = node_text(node, frame.source);
            if (raw.find(WEBMAKE_TAG_PREFIX) != std::string_view::npos) {
                if (start > frame.cursor) {
                    output.append(frame.source.data() + frame.cursor,
                        start - frame.cursor);
                }
                frame.cursor = end;

                std::string inner(raw);
                const auto cur_dir        = frame.current_dir;
                const MarkdownDoc* active = frame.active_doc;
                frames.push_back(make_frame(std::move(inner), cur_dir, active));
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
