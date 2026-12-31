#include "core/util.h"
#include "wmake.h"

#include <cmark-gfm-core-extensions.h>
#include <cmark-gfm-extension_api.h>
#include <cmark-gfm.h>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace wm {

namespace {

    constexpr std::array<const char*, 5> DEFAULT_EXTENSIONS = {
        "table",
        "strikethrough",
        "autolink",
        "tagfilter",
        "tasklist",
    };

    struct CmarkIterDeleter {
        void operator()(cmark_iter* it) const noexcept { cmark_iter_free(it); }
    };

    struct CmarkParserDeleter {
        void operator()(cmark_parser* p) const noexcept
        {
            cmark_parser_free(p);
        }
    };

    struct CmarkNodeDeleter {
        void operator()(cmark_node* n) const noexcept { cmark_node_free(n); }
    };

    struct CstrDeleter {
        void operator()(char* s) const noexcept { std::free(s); }
    };

    using CmarkIterPtr   = std::unique_ptr<cmark_iter, CmarkIterDeleter>;
    using CmarkParserPtr = std::unique_ptr<cmark_parser, CmarkParserDeleter>;
    using CmarkNodePtr   = std::unique_ptr<cmark_node, CmarkNodeDeleter>;
    using CstrPtr        = std::unique_ptr<char, CstrDeleter>;

    std::once_flag g_extensions_once;

    void ensure_extensions_registered()
    {
        std::call_once(g_extensions_once,
            [] { cmark_gfm_core_extensions_ensure_registered(); });
    }

    struct RenderedMarkdown {
        std::string html;
        std::vector<HeadingEntry> headings;
        bool has_highlighted_code = false;
    };

    bool highlight_code_blocks(cmark_node* document)
    {
        std::vector<cmark_node*> blocks;
        const CmarkIterPtr iter(cmark_iter_new(document));

        cmark_event_type ev = CMARK_EVENT_NONE;
        while ((ev = cmark_iter_next(iter.get())) != CMARK_EVENT_DONE) {
            if (ev != CMARK_EVENT_ENTER) {
                continue;
            }
            cmark_node* node = cmark_iter_get_node(iter.get());
            if (cmark_node_get_type(node) == CMARK_NODE_CODE_BLOCK) {
                blocks.push_back(node);
            }
        }

        bool any_highlighted = false;
        for (cmark_node* node : blocks) {
            const char* fence = cmark_node_get_fence_info(node);
            if (fence == nullptr || *fence == '\0') {
                continue;
            }
            const char* lit = cmark_node_get_literal(node);
            const std::string_view code
                = lit != nullptr ? std::string_view(lit) : std::string_view { };
            auto hl = highlight_code_html(code, fence);
            if (!hl.has_value()) {
                continue;
            }

            std::string html;
            html.reserve(hl->html.size() + hl->lang.size() * 2 + 64);
            html.append("<pre class=\"wm-code\" data-lang=\"");
            html.append(hl->lang);
            html.append("\"><code class=\"language-");
            html.append(hl->lang);
            html.append("\">");
            html.append(hl->html);
            html.append("</code></pre>\n");

            cmark_node* replacement = cmark_node_new(CMARK_NODE_HTML_BLOCK);
            if (replacement != nullptr) {
                cmark_node_set_literal(replacement, html.c_str());
                if (cmark_node_replace(node, replacement) != 0) {
                    cmark_node_free(node);
                    any_highlighted = true;
                } else {
                    cmark_node_free(replacement);
                }
            }
        }
        return any_highlighted;
    }

    std::string extract_heading_text(cmark_node* heading)
    {
        std::string out;
        const CmarkIterPtr iter(cmark_iter_new(heading));
        cmark_event_type ev = CMARK_EVENT_NONE;
        while ((ev = cmark_iter_next(iter.get())) != CMARK_EVENT_DONE) {
            if (ev != CMARK_EVENT_ENTER) {
                continue;
            }
            cmark_node* cur      = cmark_iter_get_node(iter.get());
            const auto node_type = cmark_node_get_type(cur);
            if (node_type == CMARK_NODE_TEXT || node_type == CMARK_NODE_CODE) {
                const char* lit = cmark_node_get_literal(cur);
                if (lit != nullptr) {
                    out.append(lit);
                }
            } else if (node_type == CMARK_NODE_SOFTBREAK
                || node_type == CMARK_NODE_LINEBREAK) {
                out.push_back(' ');
            }
        }
        return out;
    }

    std::vector<HeadingEntry> collect_headings(cmark_node* document)
    {
        std::vector<HeadingEntry> headings;
        StringMap<std::size_t> slug_counts;
        const CmarkIterPtr iter(cmark_iter_new(document));

        cmark_event_type ev = CMARK_EVENT_NONE;
        while ((ev = cmark_iter_next(iter.get())) != CMARK_EVENT_DONE) {
            if (ev != CMARK_EVENT_ENTER) {
                continue;
            }
            cmark_node* node = cmark_iter_get_node(iter.get());
            if (cmark_node_get_type(node) != CMARK_NODE_HEADING) {
                continue;
            }

            const int level  = cmark_node_get_heading_level(node);
            std::string text = extract_heading_text(node);
            std::string base = slugify(text);
            if (base.empty()) {
                base = "section";
            }

            std::string id    = base;
            std::size_t& seen = slug_counts[base];
            ++seen;
            if (seen > 1) {
                id = base + "-" + std::to_string(seen);
            }

            headings.push_back(
                HeadingEntry { level, std::move(id), std::move(text) });
        }

        return headings;
    }

    std::string inject_heading_ids(
        std::string_view html, const std::vector<HeadingEntry>& headings)
    {
        if (headings.empty()) {
            return std::string(html);
        }

        std::string out;
        out.reserve(html.size() + headings.size() * 24);

        std::size_t cursor  = 0;
        std::size_t h_index = 0;

        while (cursor < html.size() && h_index < headings.size()) {
            const std::size_t lt = html.find('<', cursor);
            if (lt == std::string_view::npos) {
                break;
            }

            const HeadingEntry& h = headings[h_index];
            const char level_ch   = static_cast<char>('0' + h.level);
            if (lt + 3 < html.size() && html[lt + 1] == 'h'
                && html[lt + 2] == level_ch && html[lt + 3] == '>') {
                out.append(html.data() + cursor, lt + 3 - cursor);
                out.append(" id=\"");
                out.append(h.id);
                out.append("\">");
                cursor = lt + 4;
                ++h_index;
                continue;
            }

            out.append(html.data() + cursor, lt + 1 - cursor);
            cursor = lt + 1;
        }

        if (cursor < html.size()) {
            out.append(html.data() + cursor, html.size() - cursor);
        }
        return out;
    }

    RenderedMarkdown render_markdown_full(
        std::string_view body, bool smart_typography)
    {
        ensure_extensions_registered();

        int cmark_options = CMARK_OPT_DEFAULT | CMARK_OPT_UNSAFE;
        if (smart_typography) {
            cmark_options |= CMARK_OPT_SMART;
        }

        const CmarkParserPtr parser(cmark_parser_new(cmark_options));
        if (!parser) {
            throw std::runtime_error("Failed to create cmark-gfm parser");
        }

        for (const char* ext_name : DEFAULT_EXTENSIONS) {
            cmark_syntax_extension* ext = cmark_find_syntax_extension(ext_name);
            if (ext != nullptr) {
                cmark_parser_attach_syntax_extension(parser.get(), ext);
            }
        }

        cmark_parser_feed(parser.get(), body.data(), body.size());

        const CmarkNodePtr document(cmark_parser_finish(parser.get()));
        if (!document) {
            throw std::runtime_error("Failed to parse markdown document");
        }

        auto headings              = collect_headings(document.get());
        const bool has_highlighted = highlight_code_blocks(document.get());

        const CstrPtr rendered(cmark_render_html(document.get(), cmark_options,
            cmark_parser_get_syntax_extensions(parser.get())));
        if (!rendered) {
            throw std::runtime_error("Failed to render markdown document");
        }

        RenderedMarkdown out;
        out.html                 = inject_heading_ids(rendered.get(), headings);
        out.headings             = std::move(headings);
        out.has_highlighted_code = has_highlighted;
        return out;
    }

    struct StrippedPrefix {
        std::string order;
        std::string slug;
    };

    std::optional<StrippedPrefix> strip_numeric_prefix(std::string_view stem)
    {
        std::size_t digits = 0;
        while (digits < stem.size() && stem[digits] >= '0'
            && stem[digits] <= '9') {
            ++digits;
        }
        if (digits == 0 || digits + 1 >= stem.size()
            || (stem[digits] != '_' && stem[digits] != '-')) {
            return std::nullopt;
        }
        std::string rest_slug = slugify(stem.substr(digits + 1));
        if (rest_slug.empty()) {
            return std::nullopt;
        }
        std::string_view num = stem.substr(0, digits);
        while (num.size() > 1 && num.front() == '0') {
            num.remove_prefix(1);
        }
        return StrippedPrefix { std::string(num), std::move(rest_slug) };
    }

    std::size_t count_words(std::string_view text) noexcept
    {
        std::size_t words = 0;
        bool in_word      = false;
        bool has_alnum    = false;

        for (const unsigned char ch : text) {
            if (is_ascii_space(ch)) {
                if (in_word && has_alnum) {
                    ++words;
                }
                in_word   = false;
                has_alnum = false;
            } else {
                in_word = true;
                if (is_ascii_alnum(ch)) {
                    has_alnum = true;
                }
            }
        }
        if (in_word && has_alnum) {
            ++words;
        }
        return words;
    }

} // namespace

std::expected<MarkdownDoc, std::string> load_markdown_doc(
    const std::filesystem::path& abs_path,
    const std::filesystem::path& pages_root,
    const std::filesystem::path& route_dir, MarkdownOptions md_opts)
{
    auto raw = read_file(abs_path);
    if (!raw) {
        return std::unexpected(std::move(raw.error()));
    }

    std::filesystem::path rel_path;
    std::filesystem::path rel_dir;
    if (route_dir.empty()) {
        std::error_code ec;
        rel_path = std::filesystem::relative(abs_path, pages_root, ec);
        if (ec) {
            return std::unexpected(
                "Failed to resolve relative path: " + abs_path.string());
        }
        rel_dir = rel_path.parent_path();
        if (rel_dir.empty()) {
            rel_dir = ".";
        }
    } else {
        rel_dir  = route_dir;
        rel_path = (rel_dir == ".") ? abs_path.filename()
                                    : (rel_dir / abs_path.filename());
    }

    auto fm = parse_frontmatter(*raw);
    if (auto valid = validate_route_frontmatter(fm.meta, abs_path.string());
        !valid) {
        return std::unexpected(std::move(valid.error()));
    }

    bool smart_typography = md_opts.smart_typography;
    if (const auto sit = fm.meta.find("smart"); sit != fm.meta.end()) {
        const std::string lower = ascii_lower(sit->second);
        if (lower == "true" || lower == "yes" || lower == "1") {
            smart_typography = true;
        } else if (lower == "false" || lower == "no" || lower == "0") {
            smart_typography = false;
        }
    }

    std::string slug = rel_path.stem().string();
    std::optional<std::string> derived_order;
    if (md_opts.strip_prefix) {
        if (auto stripped = strip_numeric_prefix(slug); stripped.has_value()) {
            slug          = std::move(stripped->slug);
            derived_order = std::move(stripped->order);
        }
    }
    if (const auto it = fm.meta.find("slug"); it != fm.meta.end()) {
        slug = it->second;
    }

    const auto html_rel = (rel_dir == ".")
        ? std::filesystem::path(slug + ".html")
        : (rel_dir / (slug + ".html"));
    const auto out_rel  = clean_html_out_rel(html_rel);

    auto rendered         = render_markdown_full(fm.body, smart_typography);
    const std::size_t wc  = count_words(fm.body);
    const std::size_t min = wc == 0 ? 1 : (wc + 199) / 200;

    MarkdownDoc doc;
    doc.rel_path = rel_path;
    doc.rel_dir  = rel_dir;
    doc.out_rel  = out_rel;
    doc.filename = rel_path.filename().string();
    doc.slug     = std::move(slug);
    doc.url      = clean_out_url(out_rel);
    doc.meta     = std::move(fm.meta);
    if (derived_order.has_value()) {
        doc.meta.try_emplace("order", std::move(*derived_order));
    }
    if (const auto tit = doc.meta.find("title");
        tit == doc.meta.end() || tit->second.empty()) {
        for (const HeadingEntry& h : rendered.headings) {
            if (h.level == 1 && !h.text.empty()) {
                doc.meta.insert_or_assign("title", h.text);
                break;
            }
        }
    }
    doc.meta.insert_or_assign("url", doc.url);
    doc.meta.insert_or_assign("slug", doc.slug);
    doc.meta.try_emplace("word_count", std::to_string(wc));
    doc.meta.try_emplace("reading_time", std::to_string(min) + " min read");
    doc.html                 = std::move(rendered.html);
    doc.headings             = std::move(rendered.headings);
    doc.has_highlighted_code = rendered.has_highlighted_code;

    return doc;
}

} // namespace wm
