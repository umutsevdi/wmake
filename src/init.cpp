#include "webmake.h"

#include "embedded_templates.h"

#include <cctype>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace wm {

namespace {

    std::string sanitize_package_name(const std::filesystem::path& dir)
    {
        std::error_code ec;
        auto abs = std::filesystem::weakly_canonical(dir, ec);
        std::string raw
            = (!ec && !abs.filename().empty()) ? abs.filename().string() : "";

        std::string out;
        out.reserve(raw.size());
        for (const unsigned char ch : raw) {
            if (std::isalnum(ch) != 0) {
                out.push_back(static_cast<char>(std::tolower(ch)));
            } else if (ch == '-' || ch == '_' || ch == ' ') {
                if (!out.empty() && out.back() != '-') {
                    out.push_back('-');
                }
            }
        }
        while (!out.empty() && out.back() == '-') {
            out.pop_back();
        }
        return out.empty() ? "webmake-site" : out;
    }

    std::string strip_trailing_slash(std::string_view url)
    {
        while (!url.empty() && url.back() == '/') {
            url.remove_suffix(1);
        }
        return std::string(url);
    }

    void replace_all(std::string& target, std::string_view needle,
        std::string_view replacement)
    {
        if (needle.empty()) {
            return;
        }
        std::size_t pos = 0;
        while ((pos = target.find(needle, pos)) != std::string::npos) {
            target.replace(pos, needle.size(), replacement);
            pos += replacement.size();
        }
    }

    std::string render_template_file(std::string_view raw,
        std::string_view pkg_name, std::string_view site_title,
        std::string_view base_url)
    {
        std::string out(raw);
        replace_all(out, "__WM_PKG_NAME__", pkg_name);
        replace_all(out, "__WM_SITE_TITLE__", site_title);
        replace_all(out, "__WM_BASE_URL__", base_url);
        return out;
    }

    const TemplateEntry* find_template(std::string_view name) noexcept
    {
        for (const TemplateEntry& entry : embedded::ALL_TEMPLATES) {
            if (entry.name == name) {
                return &entry;
            }
        }
        return nullptr;
    }

} // namespace

std::span<const TemplateEntry> embedded_templates() noexcept
{
    return embedded::ALL_TEMPLATES;
}

std::expected<InitResult, std::string> init_project(const InitOptions& options)
{
    const TemplateEntry* tmpl = find_template(options.tmpl);
    if (tmpl == nullptr) {
        return std::unexpected("Unknown starter template: " + options.tmpl);
    }

    if (!options.force) {
        std::error_code ec;
        for (const TemplateFileEntry& file : tmpl->files) {
            const auto dst
                = options.target_dir / std::filesystem::path(file.rel_path);
            if (std::filesystem::exists(dst, ec)) {
                return std::unexpected(
                    "Target file already exists (use --force to overwrite): "
                    + dst.string());
            }
        }
    }

    std::error_code ec;
    std::filesystem::create_directories(options.target_dir, ec);
    if (ec) {
        return std::unexpected("Failed to create target directory "
            + options.target_dir.string() + ": " + ec.message());
    }

    const std::string pkg_name = sanitize_package_name(options.target_dir);
    const std::string base_url = strip_trailing_slash(options.base_url);

    for (const TemplateFileEntry& file : tmpl->files) {
        const std::string rendered = render_template_file(
            file.content, pkg_name, options.site_title, base_url);
        const auto dst
            = options.target_dir / std::filesystem::path(file.rel_path);
        if (auto res = write_file(dst, rendered); !res) {
            return std::unexpected(std::move(res.error()));
        }
    }

    InitResult result;
    result.files_created = tmpl->files.size();

    if (options.run_git_init) {
        if (auto res = run_command(options.target_dir, { "git", "init" });
            !res) {
            return std::unexpected(std::move(res.error()));
        }
        result.git_initialized = true;
    }

    if (options.run_npm_install) {
        if (auto res = run_command(options.target_dir, { "npm", "install" });
            !res) {
            return std::unexpected(std::move(res.error()));
        }
        result.npm_installed = true;
    }

    return result;
}

} // namespace wm
