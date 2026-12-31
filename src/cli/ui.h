#pragma once

#include "wmake.h"

#include <ftxui/dom/elements.hpp>

#include <expected>
#include <format>
#include <string>
#include <string_view>

namespace wm {

[[nodiscard]] inline ftxui::Element ui_section_title(std::string_view title)
{
    return ftxui::text(std::string(title)) | ftxui::bold | ftxui::dim;
}

[[nodiscard]] inline ftxui::Element ui_brand_header(
    std::string_view suffix = { })
{
    ftxui::Elements parts {
        ftxui::text("w") | ftxui::dim | ftxui::underlined,
        ftxui::text("M") | ftxui::bold | ftxui::underlined,
        ftxui::text("ake") | ftxui::bold,
        ftxui::text(std::format(" v{}", WMAKE_VERSION)) | ftxui::dim,
    };
    if (!suffix.empty()) {
        parts.push_back(ftxui::text("  " + std::string(suffix)) | ftxui::bold);
    }
    return ftxui::hbox(std::move(parts));
}

[[nodiscard]] bool run_init_wizard(InitOptions& options);

[[nodiscard]] std::expected<void, std::string> run_serve_ui(
    const ServeOptions& options);

} // namespace wm
