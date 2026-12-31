#include "core/util.h"
#include "wmake.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace wm {

EscapeMode escape_mode_for_path(const std::filesystem::path& p)
{
    return escape_mode_for_ext(p.extension().string());
}

std::string ascii_lower(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (const unsigned char ch : text) {
        out.push_back(ascii_tolower(ch));
    }
    return out;
}

void append_html_escaped(
    std::string& out, std::string_view text, bool escape_apos)
{
    out.reserve(out.size() + text.size());
    for (const char ch : text) {
        switch (ch) {
        case '&': out.append("&amp;"); break;
        case '<': out.append("&lt;"); break;
        case '>': out.append("&gt;"); break;
        case '"': out.append("&quot;"); break;
        case '\'':
            if (escape_apos) {
                out.append("&#39;");
            } else {
                out.push_back(ch);
            }
            break;
        default: out.push_back(ch); break;
        }
    }
}

void append_escaped(std::string& out, std::string_view text, EscapeMode mode)
{
    if (mode == ESCAPE_NONE) {
        out.append(text);
        return;
    }
    append_html_escaped(out, text, true);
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

bool is_valid_slug(std::string_view slug) noexcept
{
    if (slug.empty() || slug == "." || slug == "..") {
        return false;
    }
    for (const char ch : slug) {
        if (ch == '/' || ch == '\\' || ch == '\0'
            || static_cast<unsigned char>(ch) < 0x20) {
            return false;
        }
    }
    return true;
}

bool is_safe_rel_path(const std::filesystem::path& rel)
{
    if (rel.empty() || rel.is_absolute() || rel == ".") {
        return false;
    }
    for (const auto& part : rel) {
        if (part == "..") {
            return false;
        }
    }
    return true;
}

std::optional<std::filesystem::path> resolve_safe_path(
    const std::filesystem::path& canonical_root, std::string_view raw_rel)
{
    while (!raw_rel.empty()
        && (raw_rel.front() == '/' || raw_rel.front() == '\\')) {
        raw_rel.remove_prefix(1);
    }
    const auto rel_path = std::filesystem::path(raw_rel).lexically_normal();
    if (!is_safe_rel_path(rel_path)) {
        return std::nullopt;
    }
    std::error_code ec;
    auto candidate
        = std::filesystem::weakly_canonical(canonical_root / rel_path, ec);
    if (ec || !is_path_within(candidate, canonical_root)) {
        return std::nullopt;
    }
    return candidate;
}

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
    StringMap<std::string> parsed;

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
    const StringMap<std::string>& meta, std::string_view source_label)
{
    if (meta.contains("url")) {
        return std::unexpected(std::format(
            "{}: frontmatter key 'url' cannot be overridden directly.\n"
            "  hint: Use 'slug: my-page' to customize the page's URL segment.",
            source_label));
    }
    if (const auto it = meta.find("slug"); it != meta.end()) {
        if (!is_valid_slug(it->second)) {
            return std::unexpected(std::format(
                "{}: invalid frontmatter slug '{}'.\n"
                "  hint: 'slug' must be a single non-empty URL segment without "
                "'/' or '..'.",
                source_label, it->second));
        }
    }
    return { };
}

} // namespace wm
