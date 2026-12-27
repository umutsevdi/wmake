#include "webmake.h"

#include <cmark-gfm-core-extensions.h>
#include <cmark-gfm-extension_api.h>
#include <cmark-gfm.h>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>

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

} // namespace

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
    ensure_extensions_registered();

    constexpr int CMARK_OPTIONS = CMARK_OPT_DEFAULT | CMARK_OPT_UNSAFE;

    auto free_parser = [](cmark_parser* p) noexcept { cmark_parser_free(p); };
    auto free_node   = [](cmark_node* n) noexcept { cmark_node_free(n); };
    auto free_cstr   = [](char* s) noexcept { std::free(s); };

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

    std::unique_ptr<char, decltype(free_cstr)> rendered(
        cmark_render_html(document.get(), CMARK_OPTIONS,
            cmark_parser_get_syntax_extensions(parser.get())),
        free_cstr);
    if (!rendered) {
        throw std::runtime_error("Failed to render markdown document");
    }

    return std::string(rendered.get());
}

std::expected<MarkdownDoc, std::string> load_markdown_doc(
    const std::filesystem::path& abs_path,
    const std::filesystem::path& pages_root)
{
    std::ifstream file(abs_path, std::ios::binary);
    if (!file) {
        return std::unexpected("Failed to read markdown: " + abs_path.string());
    }

    std::ostringstream buffer;
    buffer << file.rdbuf();
    const std::string raw = buffer.str();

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

    auto [meta, body] = parse_frontmatter(raw);

    MarkdownDoc doc;
    doc.rel_path = rel_path;
    doc.rel_dir  = rel_dir;
    doc.filename = rel_path.filename().string();
    doc.slug     = rel_path.stem().string();
    doc.url      = "/" + url_path.generic_string();
    doc.meta     = std::move(meta);
    doc.meta.try_emplace("url", doc.url);
    doc.meta.try_emplace("slug", doc.slug);
    doc.html = render_markdown(body);

    return doc;
}

} // namespace wm
