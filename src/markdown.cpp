#include "wmake.h"

#include <cmark-gfm-core-extensions.h>
#include <cmark-gfm-extension_api.h>
#include <cmark-gfm.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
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
        bool has_highlighted_code = false;
    };

    bool highlight_code_blocks(cmark_node* document)
    {
        std::vector<cmark_node*> blocks;
        auto free_iter = [](cmark_iter* it) noexcept { cmark_iter_free(it); };
        std::unique_ptr<cmark_iter, decltype(free_iter)> iter(
            cmark_iter_new(document), free_iter);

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

        auto headings              = collect_headings(document.get());
        const bool has_highlighted = highlight_code_blocks(document.get());

        std::unique_ptr<char, decltype(free_cstr)> rendered(
            cmark_render_html(document.get(), CMARK_OPTIONS,
                cmark_parser_get_syntax_extensions(parser.get())),
            free_cstr);
        if (!rendered) {
            throw std::runtime_error("Failed to render markdown document");
        }

        RenderedMarkdown out;
        out.html                 = inject_heading_ids(rendered.get(), headings);
        out.headings             = std::move(headings);
        out.has_highlighted_code = has_highlighted;
        return out;
    }

    constexpr bool is_ascii_space(unsigned char ch) noexcept
    {
        return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v'
            || ch == '\f';
    }

    constexpr bool is_ascii_alnum(unsigned char ch) noexcept
    {
        return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z')
            || (ch >= 'a' && ch <= 'z');
    }

    constexpr char ascii_tolower(unsigned char ch) noexcept
    {
        if (ch >= 'A' && ch <= 'Z') {
            return static_cast<char>(ch + ('a' - 'A'));
        }
        return static_cast<char>(ch);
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

std::filesystem::path clean_html_out_rel(const std::filesystem::path& page_rel)
{
    if (page_rel.extension() != ".html" && page_rel.extension() != ".htm") {
        return page_rel;
    }
    const std::string fname = page_rel.filename().string();
    if (fname == "index.html" || fname == "index.htm"
        || page_rel.generic_string() == "404.html") {
        return page_rel;
    }
    const auto parent = page_rel.parent_path();
    const auto stem   = page_rel.stem();
    return parent.empty() ? (stem / "index.html")
                          : (parent / stem / "index.html");
}

std::string clean_out_url(const std::filesystem::path& out_rel)
{
    const std::string generic = out_rel.generic_string();
    if (generic == "index.html" || generic == "index.htm") {
        return "/";
    }
    const std::string fname = out_rel.filename().string();
    if (fname == "index.html" || fname == "index.htm") {
        return "/" + out_rel.parent_path().generic_string() + "/";
    }
    return "/" + generic;
}

std::string slugify(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    bool prev_dash = false;
    for (const unsigned char ch : text) {
        if (is_ascii_alnum(ch)) {
            out.push_back(ascii_tolower(ch));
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

std::vector<std::string> split_delimited(
    std::string_view raw, std::string_view sep)
{
    std::vector<std::string> items;
    if (sep.empty()) {
        const std::string_view trimmed = trim_sv(raw);
        if (!trimmed.empty()) {
            items.emplace_back(trimmed);
        }
        return items;
    }
    while (!raw.empty()) {
        const std::size_t pos = raw.find(sep);
        const std::string_view part
            = pos == std::string_view::npos ? raw : raw.substr(0, pos);
        const std::string_view trimmed = trim_sv(part);
        if (!trimmed.empty()) {
            items.emplace_back(trimmed);
        }
        if (pos == std::string_view::npos) {
            break;
        }
        raw.remove_prefix(pos + sep.size());
    }
    return items;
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

    std::size_t line_start   = first_nl + 1;
    std::uint32_t line_count = 1;
    std::unordered_map<std::string, std::string> parsed;

    while (line_start < raw.size()) {
        const std::size_t line_end  = raw.find('\n', line_start);
        const std::string_view line = line_end == std::string_view::npos
            ? raw.substr(line_start)
            : raw.substr(line_start, line_end - line_start);
        ++line_count;

        if (trim_sv(line) == "---") {
            result.meta             = std::move(parsed);
            result.body             = line_end == std::string_view::npos
                ? std::string_view { }
                : raw.substr(line_end + 1);
            result.body_line_offset = line_count;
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

EnvMap parse_dotenv(std::string_view raw)
{
    EnvMap env;
    std::size_t pos = 0;
    if (raw.starts_with("\xEF\xBB\xBF")) {
        pos = 3;
    }

    while (pos < raw.size()) {
        const std::size_t nl  = raw.find('\n', pos);
        std::string_view line = nl == std::string_view::npos
            ? raw.substr(pos)
            : raw.substr(pos, nl - pos);
        pos = nl == std::string_view::npos ? raw.size() : nl + 1;

        line = trim_sv(line);
        if (line.empty() || line.front() == '#') {
            continue;
        }

        if (line.starts_with("export ") || line.starts_with("export\t")) {
            line.remove_prefix(6);
            line = trim_sv(line);
        }

        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }

        const std::string_view key = trim_sv(line.substr(0, eq));
        if (key.empty()) {
            continue;
        }

        std::string_view val_sv = trim_sv(line.substr(eq + 1));
        std::string val;
        if (val_sv.size() >= 2 && val_sv.front() == '"'
            && val_sv.back() == '"') {
            val_sv.remove_prefix(1);
            val_sv.remove_suffix(1);
            val.reserve(val_sv.size());
            for (std::size_t i = 0; i < val_sv.size(); ++i) {
                if (val_sv[i] == '\\' && i + 1 < val_sv.size()) {
                    ++i;
                    switch (val_sv[i]) {
                    case 'n': val.push_back('\n'); break;
                    case 'r': val.push_back('\r'); break;
                    case 't': val.push_back('\t'); break;
                    case '"': val.push_back('"'); break;
                    case '\\': val.push_back('\\'); break;
                    default:
                        val.push_back('\\');
                        val.push_back(val_sv[i]);
                        break;
                    }
                } else {
                    val.push_back(val_sv[i]);
                }
            }
        } else if (val_sv.size() >= 2 && val_sv.front() == '\''
            && val_sv.back() == '\'') {
            val_sv.remove_prefix(1);
            val_sv.remove_suffix(1);
            val.assign(val_sv);
        } else {
            for (std::size_t i = 0; i < val_sv.size(); ++i) {
                if (val_sv[i] == '#' && i > 0
                    && (val_sv[i - 1] == ' ' || val_sv[i - 1] == '\t')) {
                    val_sv = trim_sv(val_sv.substr(0, i));
                    break;
                }
            }
            val.assign(val_sv);
        }

        env.insert_or_assign(std::string(key), std::move(val));
    }

    return env;
}

std::expected<void, std::string> validate_route_frontmatter(
    const std::unordered_map<std::string, std::string>& meta,
    std::string_view source_label)
{
    if (meta.contains("url")) {
        return std::unexpected(std::format(
            "{}: frontmatter key 'url' cannot be overridden directly.\n"
            "  hint: Use 'slug: my-page' to customize the page's URL segment.",
            source_label));
    }
    if (const auto it = meta.find("slug"); it != meta.end()) {
        const std::string_view s = it->second;
        bool valid               = !s.empty() && s != "." && s != "..";
        if (valid) {
            for (const char ch : s) {
                if (ch == '/' || ch == '\\' || ch == '\0'
                    || static_cast<unsigned char>(ch) < 0x20) {
                    valid = false;
                    break;
                }
            }
        }
        if (!valid) {
            return std::unexpected(std::format(
                "{}: invalid frontmatter slug '{}'.\n"
                "  hint: 'slug' must be a single non-empty URL segment without "
                "'/' or '..'.",
                source_label, s));
        }
    }
    return { };
}

std::string render_markdown(std::string_view body)
{
    return render_markdown_full(body).html;
}

std::expected<MarkdownDoc, std::string> load_markdown_doc(
    const std::filesystem::path& abs_path,
    const std::filesystem::path& pages_root,
    const std::filesystem::path& route_dir)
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

    auto [meta, body, body_line_offset] = parse_frontmatter(*raw);
    (void)body_line_offset;
    if (auto valid = validate_route_frontmatter(meta, abs_path.string());
        !valid) {
        return std::unexpected(std::move(valid.error()));
    }

    std::string slug = rel_path.stem().string();
    if (const auto it = meta.find("slug"); it != meta.end()) {
        slug = it->second;
    }

    const auto html_rel = (rel_dir == ".")
        ? std::filesystem::path(slug + ".html")
        : (rel_dir / (slug + ".html"));
    const auto out_rel  = clean_html_out_rel(html_rel);

    auto rendered         = render_markdown_full(body);
    const std::size_t wc  = count_words(body);
    const std::size_t min = wc == 0 ? 1 : (wc + 199) / 200;

    MarkdownDoc doc;
    doc.rel_path = rel_path;
    doc.rel_dir  = rel_dir;
    doc.out_rel  = out_rel;
    doc.filename = rel_path.filename().string();
    doc.slug     = std::move(slug);
    doc.url      = clean_out_url(out_rel);
    doc.meta     = std::move(meta);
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
