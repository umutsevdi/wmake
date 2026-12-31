#pragma once

#include "wmake.h"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace wm {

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

constexpr bool ascii_iequals(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (ascii_tolower(static_cast<unsigned char>(a[i]))
            != ascii_tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

constexpr std::string_view trim_sv(std::string_view sv) noexcept
{
    while (!sv.empty()
        && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty()
        && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
        sv.remove_suffix(1);
    }
    return sv;
}

constexpr std::string_view trim_ws(std::string_view sv) noexcept
{
    while (!sv.empty()
        && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\n'
            || sv.front() == '\r')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty()
        && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\n'
            || sv.back() == '\r')) {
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

constexpr EscapeMode escape_mode_for_ext(std::string_view ext) noexcept
{
    if (ext == ".html" || ext == ".htm" || ext == ".xml" || ext == ".svg"
        || ext == ".xhtml") {
        return ESCAPE_HTML;
    }
    return ESCAPE_NONE;
}

[[nodiscard]] EscapeMode escape_mode_for_path(const std::filesystem::path& p);

[[nodiscard]] std::string ascii_lower(std::string_view text);

void append_html_escaped(
    std::string& out, std::string_view text, bool escape_apos = true);

void append_escaped(std::string& out, std::string_view text, EscapeMode mode);

[[nodiscard]] std::filesystem::path normalize_rel_dir(
    const std::filesystem::path& p);

[[nodiscard]] bool is_valid_slug(std::string_view slug) noexcept;

[[nodiscard]] bool is_safe_rel_path(const std::filesystem::path& rel);

[[nodiscard]] std::optional<std::filesystem::path> resolve_safe_path(
    const std::filesystem::path& canonical_root, std::string_view raw_rel);

[[nodiscard]] std::optional<std::filesystem::path> resolve_allowed_path(
    const std::filesystem::path& canonical_root, std::string_view raw_rel,
    std::span<const std::filesystem::path> extra_roots = { });

} // namespace wm
