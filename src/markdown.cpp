#include "webmake.h"

#include <cmark-gfm-core-extensions.h>
#include <cmark-gfm-extension_api.h>
#include <cmark-gfm.h>

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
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

    constexpr std::string_view trim_sv(std::string_view sv) noexcept
    {
        while (!sv.empty()
            && (sv.front() == ' ' || sv.front() == '\t'
                || sv.front() == '\r')) {
            sv.remove_prefix(1);
        }
        while (!sv.empty()
            && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
            sv.remove_suffix(1);
        }
        return sv;
    }

    constexpr std::string_view strip_quotes(std::string_view sv) noexcept
    {
        if (sv.size() >= 2
            && ((sv.front() == '"' && sv.back() == '"')
                || (sv.front() == '\'' && sv.back() == '\''))) {
            sv.remove_prefix(1);
            sv.remove_suffix(1);
        }
        return sv;
    }

    std::once_flag g_extensions_once;

    void ensure_extensions_registered()
    {
        std::call_once(g_extensions_once,
            [] { cmark_gfm_core_extensions_ensure_registered(); });
    }

    struct RenderedMarkdown {
        std::string html;
        std::vector<HeadingEntry> headings;
    };

    std::string extract_heading_text(cmark_node* heading)
    {
        std::string out;
        auto free_iter = [](cmark_iter* it) noexcept { cmark_iter_free(it); };
        std::unique_ptr<cmark_iter, decltype(free_iter)> iter(
            cmark_iter_new(heading), free_iter);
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
        std::unordered_map<std::string, std::size_t> slug_counts;

        auto free_iter = [](cmark_iter* it) noexcept { cmark_iter_free(it); };
        std::unique_ptr<cmark_iter, decltype(free_iter)> iter(
            cmark_iter_new(document), free_iter);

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

    RenderedMarkdown render_markdown_full(std::string_view body)
    {
        ensure_extensions_registered();

        constexpr int CMARK_OPTIONS = CMARK_OPT_DEFAULT | CMARK_OPT_UNSAFE;

        auto free_parser
            = [](cmark_parser* p) noexcept { cmark_parser_free(p); };
        auto free_node = [](cmark_node* n) noexcept { cmark_node_free(n); };
        auto free_cstr = [](char* s) noexcept { std::free(s); };

        std::unique_ptr<cmark_parser, decltype(free_parser)> parser(
            cmark_parser_new(CMARK_OPTIONS), free_parser);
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

        std::unique_ptr<cmark_node, decltype(free_node)> document(
            cmark_parser_finish(parser.get()), free_node);
        if (!document) {
            throw std::runtime_error("Failed to parse markdown document");
        }

        auto headings = collect_headings(document.get());

        std::unique_ptr<char, decltype(free_cstr)> rendered(
            cmark_render_html(document.get(), CMARK_OPTIONS,
                cmark_parser_get_syntax_extensions(parser.get())),
            free_cstr);
        if (!rendered) {
            throw std::runtime_error("Failed to render markdown document");
        }

        RenderedMarkdown out;
        out.html     = inject_heading_ids(rendered.get(), headings);
        out.headings = std::move(headings);
        return out;
    }

} // namespace

std::string slugify(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    bool prev_dash = false;
    for (const unsigned char ch : text) {
        if (std::isalnum(ch) != 0) {
            out.push_back(static_cast<char>(std::tolower(ch)));
            prev_dash = false;
        } else if (ch == ' ' || ch == '-' || ch == '_' || ch == '/'
            || ch == '.') {
            if (!out.empty() && !prev_dash) {
                out.push_back('-');
                prev_dash = true;
            }
        }
    }
    while (!out.empty() && out.back() == '-') {
        out.pop_back();
    }
    return out;
}

std::vector<std::string> split_tags(std::string_view raw)
{
    std::vector<std::string> tags;
    while (!raw.empty()) {
        const std::size_t comma = raw.find(',');
        const std::string_view part
            = comma == std::string_view::npos ? raw : raw.substr(0, comma);
        const std::string_view trimmed = trim_sv(part);
        if (!trimmed.empty()) {
            tags.emplace_back(trimmed);
        }
        if (comma == std::string_view::npos) {
            break;
        }
        raw.remove_prefix(comma + 1);
    }
    return tags;
}

FrontmatterResult parse_frontmatter(std::string_view raw)
{
    FrontmatterResult result;
    result.body = raw;

    std::size_t pos = 0;
    if (raw.starts_with("\xEF\xBB\xBF")) {
        pos = 3;
    }

    const std::size_t first_nl = raw.find('\n', pos);
    if (first_nl == std::string_view::npos) {
        return result;
    }

    if (trim_sv(raw.substr(pos, first_nl - pos)) != "---") {
        return result;
    }

    std::size_t line_start = first_nl + 1;
    std::unordered_map<std::string, std::string> parsed;

    while (line_start < raw.size()) {
        const std::size_t line_end  = raw.find('\n', line_start);
        const std::string_view line = line_end == std::string_view::npos
            ? raw.substr(line_start)
            : raw.substr(line_start, line_end - line_start);

        if (trim_sv(line) == "---") {
            result.meta = std::move(parsed);
            result.body = line_end == std::string_view::npos
                ? std::string_view { }
                : raw.substr(line_end + 1);
            return result;
        }

        const std::size_t colon = line.find(':');
        if (colon != std::string_view::npos) {
            const std::string_view key = trim_sv(line.substr(0, colon));
            const std::string_view val
                = strip_quotes(trim_sv(line.substr(colon + 1)));
            if (!key.empty()) {
                parsed.emplace(std::string(key), std::string(val));
            }
        }

        if (line_end == std::string_view::npos) {
            break;
        }
        line_start = line_end + 1;
    }

    return result;
}

std::string render_markdown(std::string_view body)
{
    return render_markdown_full(body).html;
}

std::expected<MarkdownDoc, std::string> load_markdown_doc(
    const std::filesystem::path& abs_path,
    const std::filesystem::path& pages_root)
{
    auto raw = read_file(abs_path);
    if (!raw) {
        return std::unexpected(std::move(raw.error()));
    }

    std::error_code ec;
    const auto rel_path = std::filesystem::relative(abs_path, pages_root, ec);
    if (ec) {
        return std::unexpected(
            "Failed to resolve relative path: " + abs_path.string());
    }

    auto rel_dir = rel_path.parent_path();
    if (rel_dir.empty()) {
        rel_dir = ".";
    }

    auto url_path = rel_path;
    url_path.replace_extension(".html");

    auto [meta, body] = parse_frontmatter(*raw);
    auto rendered     = render_markdown_full(body);

    MarkdownDoc doc;
    doc.rel_path = rel_path;
    doc.rel_dir  = rel_dir;
    doc.filename = rel_path.filename().string();
    doc.slug     = rel_path.stem().string();
    doc.url      = "/" + url_path.generic_string();
    doc.meta     = std::move(meta);
    doc.meta.try_emplace("url", doc.url);
    doc.meta.try_emplace("slug", doc.slug);
    doc.html     = std::move(rendered.html);
    doc.headings = std::move(rendered.headings);

    return doc;
}

} // namespace wm
