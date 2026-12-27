#include "webmake.h"

#include <ftxui/component/component.hpp>
#include <ftxui/component/component_options.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wm {

namespace {

    constexpr int LEFT_WIDTH   = 46;
    constexpr int RIGHT_WIDTH  = 34;
    constexpr int PANEL_HEIGHT = 23;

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

    ftxui::Element tree_row(std::string_view branch, std::string_view name,
        ftxui::Color fg = ftxui::Color::Default, bool muted = false)
    {
        auto label = ftxui::text(std::string(name)) | ftxui::color(fg);
        if (muted) {
            label = std::move(label) | ftxui::dim;
        }
        return ftxui::hbox({
            ftxui::text(std::string(branch)) | ftxui::dim,
            std::move(label),
        });
    }

    ftxui::Element render_preview(const std::string& target_dir,
        const std::string& site_title, const std::string& base_url,
        bool is_minimal, bool run_git, bool run_npm)
    {
        const std::string root_name
            = target_dir.empty() ? "./" : (target_dir + "/");

        ftxui::Elements tree;
        tree.push_back(section_title("Preview"));
        tree.push_back(ftxui::separatorEmpty());
        tree.push_back(ftxui::text(root_name) | ftxui::bold);
        tree.push_back(
            tree_row("├─ ", "package.json", ftxui::Color::Default, true));
        tree.push_back(
            tree_row("├─ ", ".gitignore", ftxui::Color::Default, true));
        tree.push_back(tree_row(
            "├─ ", "static/css/style.css", ftxui::Color::Default, true));

        if (is_minimal) {
            tree.push_back(tree_row("├─ ", "comp/base.html"));
            tree.push_back(tree_row("└─ ", "pages/index.html"));
        } else {
            tree.push_back(tree_row("├─ ", "comp/"));
            tree.push_back(tree_row("│  ├─ ", "base.html"));
            tree.push_back(tree_row("│  ├─ ", "nav.html"));
            tree.push_back(tree_row("│  └─ ", "blog/card.html"));
            tree.push_back(tree_row("└─ ", "pages/"));
            tree.push_back(tree_row("   ├─ ", "index.html"));
            tree.push_back(
                tree_row("   ├─ ", "sitemap[post].xml", ftxui::Color::Yellow));
            tree.push_back(
                tree_row("   ├─ ", "rss[post].xml", ftxui::Color::Yellow));
            tree.push_back(tree_row("   └─ ", "blog/"));
            tree.push_back(
                tree_row("      ├─ ", "[each].html", ftxui::Color::Cyan));
            tree.push_back(
                tree_row("      ├─ ", "[list].html", ftxui::Color::Cyan));
            tree.push_back(tree_row("      └─ ", "hello-world.md"));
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
                ftxui::text(is_minimal ? "5" : "12"),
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
    std::string target_dir = options.target_dir.string();
    std::string site_title = options.site_title;
    std::string base_url   = options.base_url;
    int tmpl_index         = options.tmpl == INIT_MINIMAL ? 1 : 0;
    bool run_git           = options.run_git_init;
    bool run_npm           = options.run_npm_install;
    bool confirmed         = false;

    const std::vector<std::string> templates = {
        "Blog     [each], [list], sitemap & rss",
        "Minimal  base layout + index.html",
    };

    auto screen = ftxui::ScreenInteractive::FitComponent();

    auto dir_input   = ftxui::Input(field_option(&target_dir, "./my-site"));
    auto title_input = ftxui::Input(field_option(&site_title, "My Site"));
    auto url_input
        = ftxui::Input(field_option(&base_url, "https://example.com"));
    auto tmpl_radio
        = ftxui::Radiobox(make_radio_option(&templates, &tmpl_index));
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
            ftxui::text("webmake init") | ftxui::bold,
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

        auto right_panel = render_preview(target_dir, site_title, base_url,
            tmpl_index == 1, run_git, run_npm);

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

    options.target_dir   = target_dir.empty() ? "." : target_dir;
    options.site_title   = site_title.empty() ? "My Site" : site_title;
    options.base_url     = base_url.empty() ? "https://example.com" : base_url;
    options.tmpl         = tmpl_index == 1 ? INIT_MINIMAL : INIT_BLOG;
    options.run_git_init = run_git;
    options.run_npm_install = run_npm;
    return true;
}

} // namespace wm
