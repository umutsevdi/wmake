#include "core/util.h"
#include "wmake.h"

#include <array>
#include <charconv>
#include <chrono>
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

std::optional<std::filesystem::path> resolve_allowed_path(
    const std::filesystem::path& canonical_root, std::string_view raw_rel,
    std::span<const std::filesystem::path> extra_roots)
{
    if (extra_roots.empty()) {
        return resolve_safe_path(canonical_root, raw_rel);
    }
    if (auto inside = resolve_safe_path(canonical_root, raw_rel);
        inside.has_value()) {
        return inside;
    }

    const std::string_view trimmed = trim_sv(raw_rel);
    if (trimmed.empty()) {
        return std::nullopt;
    }
    std::filesystem::path p(trimmed);
    std::error_code ec;
    auto candidate = p.is_absolute()
        ? std::filesystem::weakly_canonical(p, ec)
        : std::filesystem::weakly_canonical(canonical_root / p, ec);
    if (ec) {
        return std::nullopt;
    }
    if (is_path_within(candidate, canonical_root)) {
        return candidate;
    }
    for (const std::filesystem::path& root : extra_roots) {
        if (is_path_within(candidate, root)) {
            return candidate;
        }
    }
    return std::nullopt;
}

std::expected<HttpHeaders, std::string> parse_http_headers(std::string_view raw)
{
    HttpHeaders out;
    std::size_t pos = 0;
    while (pos < raw.size()) {
        std::size_t end = raw.find_first_of(";\n", pos);
        if (end == std::string_view::npos) {
            end = raw.size();
        }
        const std::string_view entry = trim_sv(raw.substr(pos, end - pos));
        pos                          = (end < raw.size()) ? (end + 1) : end;
        if (entry.empty()) {
            continue;
        }
        const std::size_t colon = entry.find(':');
        if (colon == std::string_view::npos) {
            return std::unexpected(std::format(
                "Invalid HTTP header '{}': expected 'Name: Value'.", entry));
        }
        const std::string_view name  = trim_sv(entry.substr(0, colon));
        const std::string_view value = trim_sv(entry.substr(colon + 1));
        if (name.empty()) {
            return std::unexpected(std::format(
                "Invalid HTTP header '{}': empty header name.", entry));
        }
        for (const char ch : name) {
            const auto u = static_cast<unsigned char>(ch);
            if (u <= 0x20 || u >= 0x7F || ch == ':') {
                return std::unexpected(std::format(
                    "Invalid character in HTTP header name '{}'.", name));
            }
        }
        for (const char ch : value) {
            if (ch == '\r' || ch == '\n' || ch == '\0') {
                return std::unexpected(std::format(
                    "Invalid control character in HTTP header '{}'.", name));
            }
        }
        out.emplace_back(std::string(name), std::string(value));
    }
    return out;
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

namespace {

    constexpr std::array<std::string_view, 12> SHORT_MONTHS = {
        "Jan",
        "Feb",
        "Mar",
        "Apr",
        "May",
        "Jun",
        "Jul",
        "Aug",
        "Sep",
        "Oct",
        "Nov",
        "Dec",
    };

    constexpr std::array<std::string_view, 12> LONG_MONTHS = {
        "January",
        "February",
        "March",
        "April",
        "May",
        "June",
        "July",
        "August",
        "September",
        "October",
        "November",
        "December",
    };

    constexpr std::array<std::string_view, 7> SHORT_WEEKDAYS = {
        "Sun",
        "Mon",
        "Tue",
        "Wed",
        "Thu",
        "Fri",
        "Sat",
    };

    constexpr std::array<std::string_view, 7> LONG_WEEKDAYS = {
        "Sunday",
        "Monday",
        "Tuesday",
        "Wednesday",
        "Thursday",
        "Friday",
        "Saturday",
    };

    bool parse_fixed_uint(
        std::string_view sv, std::size_t pos, std::size_t len, unsigned& out)
    {
        if (pos + len > sv.size()) {
            return false;
        }
        for (std::size_t i = 0; i < len; ++i) {
            const char ch = sv[pos + i];
            if (ch < '0' || ch > '9') {
                return false;
            }
        }
        unsigned val = 0;
        const auto [ptr, ec]
            = std::from_chars(sv.data() + pos, sv.data() + pos + len, val);
        if (ec != std::errc { } || ptr != sv.data() + pos + len) {
            return false;
        }
        out = val;
        return true;
    }

    struct ParsedDateTime {
        int year           = 0;
        unsigned month     = 0;
        unsigned day       = 0;
        unsigned weekday   = 0; // 0 = Sun .. 6 = Sat
        unsigned hour      = 0;
        unsigned minute    = 0;
        unsigned second    = 0;
        int tz_offset_mins = 0;
    };

    std::expected<ParsedDateTime, std::string> parse_iso_datetime(
        std::string_view raw)
    {
        const std::string_view sv = trim_sv(raw);
        unsigned y                = 0;
        unsigned m                = 0;
        unsigned d                = 0;
        if (sv.size() < 10 || sv[4] != '-' || sv[7] != '-'
            || !parse_fixed_uint(sv, 0, 4, y) || !parse_fixed_uint(sv, 5, 2, m)
            || !parse_fixed_uint(sv, 8, 2, d)) {
            return std::unexpected(
                std::format("Invalid date '{}': expected ISO-8601 format (e.g. "
                            "YYYY-MM-DD or YYYY-MM-DDTHH:MM:SSZ).",
                    sv));
        }

        const std::chrono::year_month_day ymd {
            std::chrono::year(static_cast<int>(y)),
            std::chrono::month(m),
            std::chrono::day(d),
        };
        if (!ymd.ok()) {
            return std::unexpected(
                std::format("Invalid calendar date '{}'.", sv));
        }

        unsigned hh     = 0;
        unsigned mm     = 0;
        unsigned ss     = 0;
        int tz_mins     = 0;
        std::size_t pos = 10;

        if (pos < sv.size()) {
            if (sv[pos] != 'T' && sv[pos] != 't' && sv[pos] != ' ') {
                return std::unexpected(std::format(
                    "Invalid date '{}': unexpected trailing characters.", sv));
            }
            ++pos;
            if (pos + 5 > sv.size() || sv[pos + 2] != ':'
                || !parse_fixed_uint(sv, pos, 2, hh)
                || !parse_fixed_uint(sv, pos + 3, 2, mm)) {
                return std::unexpected(
                    std::format("Invalid time component in date '{}'.", sv));
            }
            pos += 5;

            if (pos < sv.size() && sv[pos] == ':') {
                ++pos;
                if (!parse_fixed_uint(sv, pos, 2, ss)) {
                    return std::unexpected(std::format(
                        "Invalid seconds component in date '{}'.", sv));
                }
                pos += 2;
            }

            if (pos < sv.size() && (sv[pos] == '.' || sv[pos] == ',')) {
                ++pos;
                const std::size_t frac_start = pos;
                while (pos < sv.size() && sv[pos] >= '0' && sv[pos] <= '9') {
                    ++pos;
                }
                if (pos == frac_start) {
                    return std::unexpected(std::format(
                        "Invalid fractional seconds in date '{}'.", sv));
                }
            }

            if (pos < sv.size()) {
                if (sv[pos] == 'Z' || sv[pos] == 'z') {
                    ++pos;
                } else if (sv[pos] == '+' || sv[pos] == '-') {
                    const int sign = sv[pos] == '-' ? -1 : 1;
                    ++pos;
                    unsigned tzh = 0;
                    unsigned tzm = 0;
                    if (pos + 5 <= sv.size() && sv[pos + 2] == ':'
                        && parse_fixed_uint(sv, pos, 2, tzh)
                        && parse_fixed_uint(sv, pos + 3, 2, tzm)) {
                        pos += 5;
                    } else if (pos + 4 <= sv.size()
                        && parse_fixed_uint(sv, pos, 2, tzh)
                        && parse_fixed_uint(sv, pos + 2, 2, tzm)) {
                        pos += 4;
                    } else {
                        return std::unexpected(std::format(
                            "Invalid timezone offset in date '{}'.", sv));
                    }
                    if (tzh > 23 || tzm > 59) {
                        return std::unexpected(std::format(
                            "Timezone offset out of range in date '{}'.", sv));
                    }
                    tz_mins = sign * static_cast<int>(tzh * 60 + tzm);
                }
            }

            if (pos != sv.size()) {
                return std::unexpected(std::format(
                    "Invalid date '{}': unexpected trailing characters.", sv));
            }
            if (hh > 23 || mm > 59 || ss > 59) {
                return std::unexpected(
                    std::format("Time out of range in date '{}'.", sv));
            }
        }

        const std::chrono::weekday wd { std::chrono::sys_days(ymd) };
        return ParsedDateTime {
            .year           = static_cast<int>(y),
            .month          = m,
            .day            = d,
            .weekday        = wd.c_encoding(),
            .hour           = hh,
            .minute         = mm,
            .second         = ss,
            .tz_offset_mins = tz_mins,
        };
    }

    ParsedDateTime to_utc_datetime(const ParsedDateTime& dt)
    {
        const std::chrono::year_month_day ymd {
            std::chrono::year(dt.year),
            std::chrono::month(dt.month),
            std::chrono::day(dt.day),
        };
        const auto utc_tp = std::chrono::sys_days(ymd)
            + std::chrono::hours(dt.hour) + std::chrono::minutes(dt.minute)
            + std::chrono::seconds(dt.second)
            - std::chrono::minutes(dt.tz_offset_mins);
        const auto utc_days
            = std::chrono::floor<std::chrono::sys_days::duration>(utc_tp);
        const std::chrono::year_month_day uymd(utc_days);
        const std::chrono::hh_mm_ss tod(utc_tp - utc_days);
        const std::chrono::weekday wd(utc_days);

        return ParsedDateTime {
            .year           = static_cast<int>(uymd.year()),
            .month          = static_cast<unsigned>(uymd.month()),
            .day            = static_cast<unsigned>(uymd.day()),
            .weekday        = wd.c_encoding(),
            .hour           = static_cast<unsigned>(tod.hours().count()),
            .minute         = static_cast<unsigned>(tod.minutes().count()),
            .second         = static_cast<unsigned>(tod.seconds().count()),
            .tz_offset_mins = 0,
        };
    }

    std::expected<std::string, std::string> format_pattern(
        const ParsedDateTime& dt, std::string_view fmt)
    {
        std::string out;
        out.reserve(fmt.size() + 16);

        for (std::size_t i = 0; i < fmt.size(); ++i) {
            if (fmt[i] != '%' || i + 1 >= fmt.size()) {
                out.push_back(fmt[i]);
                continue;
            }
            ++i;
            bool no_pad = false;
            if (fmt[i] == '-' && i + 1 < fmt.size()) {
                no_pad = true;
                ++i;
            }

            if (fmt[i] == ':' && i + 1 < fmt.size() && fmt[i + 1] == 'z') {
                ++i;
                const char sign   = dt.tz_offset_mins < 0 ? '-' : '+';
                const int abs_min = dt.tz_offset_mins < 0 ? -dt.tz_offset_mins
                                                          : dt.tz_offset_mins;
                out.append(std::format(
                    "{}{:02d}:{:02d}", sign, abs_min / 60, abs_min % 60));
                continue;
            }

            const unsigned h12 = (dt.hour % 12 == 0) ? 12 : (dt.hour % 12);
            switch (fmt[i]) {
            case '%': out.push_back('%'); break;
            case 'Y': out.append(std::format("{:04d}", dt.year)); break;
            case 'y':
                out.append(std::format("{:02d}", (dt.year % 100 + 100) % 100));
                break;
            case 'm':
                out.append(no_pad ? std::format("{}", dt.month)
                                  : std::format("{:02d}", dt.month));
                break;
            case 'd':
                out.append(no_pad ? std::format("{}", dt.day)
                                  : std::format("{:02d}", dt.day));
                break;
            case 'b': out.append(SHORT_MONTHS[dt.month - 1]); break;
            case 'B': out.append(LONG_MONTHS[dt.month - 1]); break;
            case 'a': out.append(SHORT_WEEKDAYS[dt.weekday]); break;
            case 'A': out.append(LONG_WEEKDAYS[dt.weekday]); break;
            case 'H':
                out.append(no_pad ? std::format("{}", dt.hour)
                                  : std::format("{:02d}", dt.hour));
                break;
            case 'I':
                out.append(no_pad ? std::format("{}", h12)
                                  : std::format("{:02d}", h12));
                break;
            case 'p': out.append(dt.hour < 12 ? "AM" : "PM"); break;
            case 'M':
                out.append(no_pad ? std::format("{}", dt.minute)
                                  : std::format("{:02d}", dt.minute));
                break;
            case 'S':
                out.append(no_pad ? std::format("{}", dt.second)
                                  : std::format("{:02d}", dt.second));
                break;
            case 'z': {
                const char sign   = dt.tz_offset_mins < 0 ? '-' : '+';
                const int abs_min = dt.tz_offset_mins < 0 ? -dt.tz_offset_mins
                                                          : dt.tz_offset_mins;
                out.append(std::format(
                    "{}{:02d}{:02d}", sign, abs_min / 60, abs_min % 60));
                break;
            }
            default:
                return std::unexpected(
                    std::format("Unknown date format specifier '%{}{}'.",
                        no_pad ? "-" : "", fmt[i]));
            }
        }
        return out;
    }

} // namespace

std::expected<std::string, std::string> format_date(
    std::string_view input, std::string_view fmt)
{
    auto parsed = parse_iso_datetime(input);
    if (!parsed) {
        return std::unexpected(std::move(parsed.error()));
    }
    if (fmt == "rfc822") {
        const ParsedDateTime utc = to_utc_datetime(*parsed);
        return format_pattern(utc, "%a, %d %b %Y %H:%M:%S GMT");
    }
    if (fmt == "iso") {
        const ParsedDateTime utc = to_utc_datetime(*parsed);
        return format_pattern(utc, "%Y-%m-%dT%H:%M:%SZ");
    }
    if (fmt == "date") {
        return format_pattern(*parsed, "%Y-%m-%d");
    }
    return format_pattern(*parsed, fmt);
}

} // namespace wm
