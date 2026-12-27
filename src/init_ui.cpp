#include "wmake.h"

#include <ftxui/component/component.hpp>
#include <ftxui/component/component_options.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wm {

namespace {

    constexpr int LEFT_WIDTH        = 46;
    constexpr int RIGHT_WIDTH       = 34;
    constexpr int PANEL_HEIGHT      = 23;
    constexpr std::size_t MAX_FILES = 14;

    ftxui::Element section_title(std::string_view title)
    {
        return ftxui::text(std::string(title)) | ftxui::bold | ftxui::dim;
    }

    ftxui::InputOption field_option(
        std::string* content, std::string placeholder)
    {
        ftxui::InputOption opt;
        opt.content     = content;
        opt.placeholder = std::move(placeholder);
        opt.multiline   = false;
        opt.transform   = [](const ftxui::InputState& state) {
            ftxui::Element el = state.element;
            if (state.is_placeholder) {
                el = std::move(el) | ftxui::dim;
            }
            el = std::move(el) | ftxui::underlined;
            if (state.focused) {
                el = std::move(el) | ftxui::bold;
            }
            return el;
        };
        return opt;
    }

    ftxui::Element choice_label(
        std::string_view label, bool selected, bool focused)
    {
        ftxui::Element el = ftxui::text(std::string(label));
        if (focused) {
            return std::move(el) | ftxui::bold | ftxui::inverted;
        }
        if (selected) {
            return std::move(el) | ftxui::bold;
        }
        return std::move(el) | ftxui::dim;
    }

    ftxui::RadioboxOption make_radio_option(
        const std::vector<std::string>* entries, int* selected)
    {
        ftxui::RadioboxOption opt;
        opt.entries   = entries;
        opt.selected  = selected;
        opt.transform = [](const ftxui::EntryState& state) {
            const std::string marker = state.state ? "◉ " : "○ ";
            return choice_label(
                marker + state.label, state.state, state.focused);
        };
        return opt;
    }

    ftxui::CheckboxOption make_checkbox_option(std::string label, bool* checked)
    {
        ftxui::CheckboxOption opt;
        opt.label     = std::move(label);
        opt.checked   = checked;
        opt.transform = [](const ftxui::EntryState& state) {
            const std::string marker = state.state ? "▣ " : "☐ ";
            return choice_label(
                marker + state.label, state.state, state.focused);
        };
        return opt;
    }

    ftxui::ButtonOption action_button_option()
    {
        ftxui::ButtonOption opt;
        opt.transform = [](const ftxui::EntryState& state) {
            ftxui::Element el = ftxui::text(" " + state.label + " ");
            if (state.focused) {
                return std::move(el) | ftxui::bold | ftxui::inverted;
            }
            return std::move(el) | ftxui::dim | ftxui::inverted;
        };
        return opt;
    }

    ftxui::Element preview_file_row(std::string_view rel_path, bool is_last)
    {
        const std::string_view branch = is_last ? "└─ " : "├─ ";
        auto label                    = ftxui::text(std::string(rel_path));

        if (rel_path.find("[post]") != std::string_view::npos
            || rel_path.find("[pre]") != std::string_view::npos) {
            label = std::move(label) | ftxui::color(ftxui::Color::Yellow);
        } else if (rel_path.find("[each]") != std::string_view::npos
            || rel_path.find("[list]") != std::string_view::npos) {
            label = std::move(label) | ftxui::color(ftxui::Color::Cyan);
        } else if (rel_path == ".gitignore" || rel_path == "package.json"
            || rel_path.starts_with("static/")) {
            label = std::move(label) | ftxui::dim;
        }

        return ftxui::hbox({
            ftxui::text(std::string(branch)) | ftxui::dim,
            std::move(label),
        });
    }

    ftxui::Element render_preview(const std::string& target_dir,
        const std::string& site_title, const std::string& base_url,
        const TemplateEntry& tmpl, bool run_git, bool run_npm)
    {
        const std::string root_name
            = target_dir.empty() ? "./" : (target_dir + "/");

        ftxui::Elements tree;
        tree.push_back(section_title("Preview"));
        tree.push_back(ftxui::separatorEmpty());
        tree.push_back(ftxui::text(root_name) | ftxui::bold);

        const std::size_t shown = std::min(tmpl.files.size(), MAX_FILES);
        const bool truncated    = tmpl.files.size() > shown;
        for (std::size_t i = 0; i < shown; ++i) {
            const bool is_last = !truncated && (i + 1 == shown);
            tree.push_back(preview_file_row(tmpl.files[i].rel_path, is_last));
        }
        if (truncated) {
            tree.push_back(ftxui::text(std::format(
                               "└─ ... +{} more", tmpl.files.size() - shown))
                | ftxui::dim);
        }

        auto hooks_row = ftxui::hbox({
            ftxui::text("hooks ") | ftxui::dim,
            run_git ? (ftxui::text("▣ git") | ftxui::color(ftxui::Color::Green))
                    : (ftxui::text("☐ git") | ftxui::dim),
            ftxui::text("  "),
            run_npm ? (ftxui::text("▣ npm") | ftxui::color(ftxui::Color::Green))
                    : (ftxui::text("☐ npm") | ftxui::dim),
        });

        auto meta_box = ftxui::vbox({
            ftxui::separatorLight() | ftxui::dim,
            ftxui::hbox({
                ftxui::text("files ") | ftxui::dim,
                ftxui::text(std::to_string(tmpl.files.size())),
            }),
            ftxui::hbox({
                ftxui::text("title ") | ftxui::dim,
                ftxui::text(site_title.empty() ? "My Site" : site_title),
            }),
            ftxui::hbox({
                ftxui::text("url   ") | ftxui::dim,
                ftxui::text(base_url.empty() ? "https://example.com" : base_url)
                    | ftxui::color(ftxui::Color::Cyan),
            }),
            std::move(hooks_row),
        });

        return ftxui::vbox({
                   ftxui::vbox(std::move(tree)) | ftxui::flex,
                   std::move(meta_box),
               })
            | ftxui::size(ftxui::WIDTH, ftxui::EQUAL, RIGHT_WIDTH)
            | ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, PANEL_HEIGHT);
    }

} // namespace

bool run_init_wizard(InitOptions& options)
{
    const auto all_tmpls = embedded_templates();
    if (all_tmpls.empty()) {
        return false;
    }

    std::string target_dir = options.target_dir.string();
    std::string site_title = options.site_title;
    std::string base_url   = options.base_url;
    bool run_git           = options.run_git_init;
    bool run_npm           = options.run_npm_install;
    bool confirmed         = false;

    std::vector<std::string> template_labels;
    template_labels.reserve(all_tmpls.size());
    int tmpl_index = 0;
    for (std::size_t i = 0; i < all_tmpls.size(); ++i) {
        template_labels.push_back(std::format(
            "{:<10} ({} files)", all_tmpls[i].name, all_tmpls[i].files.size()));
        if (all_tmpls[i].name == options.tmpl) {
            tmpl_index = static_cast<int>(i);
        }
    }

    auto screen = ftxui::ScreenInteractive::FitComponent();

    auto dir_input   = ftxui::Input(field_option(&target_dir, "./my-site"));
    auto title_input = ftxui::Input(field_option(&site_title, "My Site"));
    auto url_input
        = ftxui::Input(field_option(&base_url, "https://example.com"));
    auto tmpl_radio
        = ftxui::Radiobox(make_radio_option(&template_labels, &tmpl_index));
    auto git_check = ftxui::Checkbox(
        make_checkbox_option("Initialize git repository", &run_git));
    auto npm_check
        = ftxui::Checkbox(make_checkbox_option("Run npm install", &run_npm));

    auto create_btn = ftxui::Button(
        "Create Project",
        [&] {
            confirmed = true;
            screen.Exit();
        },
        action_button_option());

    auto cancel_btn = ftxui::Button(
        "Cancel", [&] { screen.Exit(); }, action_button_option());

    auto buttons = ftxui::Container::Horizontal({ create_btn, cancel_btn });
    auto form    = ftxui::Container::Vertical({
        dir_input,
        title_input,
        url_input,
        tmpl_radio,
        git_check,
        npm_check,
        buttons,
    });

    auto renderer = ftxui::Renderer(form, [&] {
        auto field_row = [](std::string_view label, ftxui::Element input) {
            return ftxui::hbox({
                ftxui::text(std::string(label))
                    | ftxui::size(ftxui::WIDTH, ftxui::EQUAL, 11) | ftxui::dim,
                std::move(input) | ftxui::flex,
            });
        };

        auto header = ftxui::vbox({
            ftxui::hbox({
                ftxui::text("w") | ftxui::dim | ftxui::underlined,
                ftxui::text("M") | ftxui::bold | ftxui::underlined,
                ftxui::text("ake") | ftxui::bold,
                ftxui::text(std::format(" v{}", WMAKE_VERSION)) | ftxui::dim,
                ftxui::text("  init") | ftxui::bold,
            }),
            ftxui::text("Scaffold a new static site project") | ftxui::dim,
            ftxui::separatorEmpty(),
        });

        auto left_panel = ftxui::vbox({
                              section_title("Project"),
                              ftxui::separatorEmpty(),
                              field_row("Directory", dir_input->Render()),
                              field_row("Site Title", title_input->Render()),
                              field_row("Base URL", url_input->Render()),
                              ftxui::separatorEmpty(),
                              ftxui::separatorLight() | ftxui::dim,
                              ftxui::separatorEmpty(),
                              section_title("Template"),
                              ftxui::separatorEmpty(),
                              tmpl_radio->Render(),
                              ftxui::separatorEmpty(),
                              ftxui::separatorLight() | ftxui::dim,
                              ftxui::separatorEmpty(),
                              section_title("Actions"),
                              ftxui::separatorEmpty(),
                              git_check->Render(),
                              npm_check->Render(),
                              ftxui::filler(),
                              ftxui::hbox({
                                  create_btn->Render(),
                                  ftxui::text(" "),
                                  cancel_btn->Render(),
                              }),
                          })
            | ftxui::size(ftxui::WIDTH, ftxui::EQUAL, LEFT_WIDTH)
            | ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, PANEL_HEIGHT);

        const auto selected_idx = static_cast<std::size_t>(
            std::clamp(tmpl_index, 0, static_cast<int>(all_tmpls.size()) - 1));
        auto right_panel = render_preview(target_dir, site_title, base_url,
            all_tmpls[selected_idx], run_git, run_npm);

        auto body = ftxui::hbox({
            std::move(left_panel),
            ftxui::text(" "),
            ftxui::separatorLight() | ftxui::dim,
            ftxui::text(" "),
            std::move(right_panel),
        });

        auto hint = ftxui::hbox({
            ftxui::filler(),
            ftxui::text("↑↓ move · Space toggle · Enter confirm · Esc cancel")
                | ftxui::dim,
        });

        auto inner = ftxui::vbox({
            std::move(header),
            std::move(body),
            ftxui::separatorEmpty(),
            std::move(hint),
        });

        return ftxui::vbox({
            ftxui::separatorEmpty(),
            ftxui::hbox(
                { ftxui::text("  "), std::move(inner), ftxui::text("  ") }),
            ftxui::separatorEmpty(),
        });
    });

    auto root = ftxui::CatchEvent(renderer, [&](const ftxui::Event& event) {
        if (event == ftxui::Event::Escape) {
            screen.Exit();
            return true;
        }
        return false;
    });

    screen.Loop(root);

    if (!confirmed) {
        return false;
    }

    const auto chosen_idx = static_cast<std::size_t>(
        std::clamp(tmpl_index, 0, static_cast<int>(all_tmpls.size()) - 1));
    options.target_dir   = target_dir.empty() ? "." : target_dir;
    options.site_title   = site_title.empty() ? "My Site" : site_title;
    options.base_url     = base_url.empty() ? "https://example.com" : base_url;
    options.tmpl         = std::string(all_tmpls[chosen_idx].name);
    options.run_git_init = run_git;
    options.run_npm_install = run_npm;
    return true;
}

} // namespace wm
