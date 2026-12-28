#include "wmake.h"

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/terminal.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <expected>
#include <format>
#include <functional>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace wm {

namespace {

    constexpr int MIN_DASHBOARD_WIDTH = 60;
    constexpr int MAX_LOG_ENTRIES     = 6;
    constexpr int MAX_DIAG_ENTRIES    = 5;
    constexpr int ANIM_TICK_MS        = 80;

    struct DashboardState {
        std::mutex mutex;
        std::condition_variable anim_cv;
        int port          = 0;
        bool building     = true;
        std::size_t frame = 0;
        ServeBuildReport last;
        std::deque<ServeRequestReport> requests;
        std::function<void()> trigger_rebuild;
        std::expected<void, std::string> server_result;
    };

    ftxui::Element section_title(std::string_view title)
    {
        return ftxui::text(std::string(title)) | ftxui::bold | ftxui::dim;
    }

    ftxui::Color status_color(int code) noexcept
    {
        if (code >= 500) {
            return ftxui::Color::Red;
        }
        if (code >= 400) {
            return ftxui::Color::Yellow;
        }
        return ftxui::Color::Green;
    }

} // namespace

std::expected<void, std::string> run_serve_ui(const ServeOptions& options)
{
    DashboardState ui;
    auto screen = ftxui::ScreenInteractive::FitComponent();

    ServeOptions srv_opts = options;
    srv_opts.quiet        = true;

    srv_opts.on_listening = [&](int port) {
        {
            std::scoped_lock lock(ui.mutex);
            ui.port = port;
        }
        screen.PostEvent(ftxui::Event::Custom);
    };

    srv_opts.on_trigger_ready = [&](std::function<void()> trigger) {
        std::scoped_lock lock(ui.mutex);
        ui.trigger_rebuild = std::move(trigger);
    };

    srv_opts.on_build_start = [&] {
        {
            std::scoped_lock lock(ui.mutex);
            ui.building = true;
        }
        ui.anim_cv.notify_all();
        screen.PostEvent(ftxui::Event::Custom);
    };

    srv_opts.on_build_done = [&](const ServeBuildReport& report) {
        {
            std::scoped_lock lock(ui.mutex);
            ui.building = false;
            ui.last     = report;
        }
        screen.PostEvent(ftxui::Event::Custom);
    };

    srv_opts.on_request = [&](const ServeRequestReport& req) {
        {
            std::scoped_lock lock(ui.mutex);
            ui.requests.push_back(req);
            while (static_cast<int>(ui.requests.size()) > MAX_LOG_ENTRIES) {
                ui.requests.pop_front();
            }
        }
        screen.PostEvent(ftxui::Event::Custom);
    };

    std::stop_source stop_src;
    std::atomic<bool> anim_running { true };

    std::jthread server_thread([&] {
        auto res = serve_site(srv_opts, stop_src.get_token());
        {
            std::scoped_lock lock(ui.mutex);
            ui.server_result = std::move(res);
        }
        screen.Exit();
    });

    std::jthread anim_thread([&] {
        while (anim_running.load(std::memory_order_acquire)) {
            {
                std::unique_lock lock(ui.mutex);
                ui.anim_cv.wait(lock, [&] {
                    return !anim_running.load(std::memory_order_acquire)
                        || ui.building;
                });
                if (!anim_running.load(std::memory_order_acquire)) {
                    break;
                }
                ++ui.frame;
            }
            screen.PostEvent(ftxui::Event::Custom);
            std::this_thread::sleep_for(
                std::chrono::milliseconds(ANIM_TICK_MS));
        }
    });

    auto trigger_rebuild = [&] {
        std::function<void()> fn;
        {
            std::scoped_lock lock(ui.mutex);
            fn = ui.trigger_rebuild;
        }
        if (fn) {
            fn();
        }
    };

    auto renderer = ftxui::Renderer([&] {
        int port          = 0;
        bool building     = true;
        std::size_t frame = 0;
        ServeBuildReport report;
        std::deque<ServeRequestReport> reqs;
        {
            std::scoped_lock lock(ui.mutex);
            port     = ui.port;
            building = ui.building;
            frame    = ui.frame;
            report   = ui.last;
            reqs     = ui.requests;
        }

        const std::string url = port > 0
            ? std::format("http://{}:{}", options.host, port)
            : std::format("http://{}:...", options.host);

        ftxui::Element status_badge;
        if (building) {
            status_badge = ftxui::hbox({
                ftxui::spinner(15, frame) | ftxui::color(ftxui::Color::Cyan),
                ftxui::text(" rebuilding...") | ftxui::color(ftxui::Color::Cyan)
                    | ftxui::bold,
            });
        } else if (!report.ok) {
            status_badge
                = ftxui::text(std::format("● failed ({}ms)", report.elapsed_ms))
                | ftxui::color(ftxui::Color::Red);
        } else if (!report.stats.warnings.empty()) {
            status_badge = ftxui::text(std::format("● {} warning{} ({}ms)",
                               report.stats.warnings.size(),
                               report.stats.warnings.size() == 1 ? "" : "s",
                               report.elapsed_ms))
                | ftxui::color(ftxui::Color::Yellow);
        } else {
            status_badge
                = ftxui::text(std::format("● ready ({}ms)", report.elapsed_ms))
                | ftxui::color(ftxui::Color::Green);
        }

        auto brand = ftxui::hbox({
            ftxui::text("w") | ftxui::dim | ftxui::underlined,
            ftxui::text("M") | ftxui::bold | ftxui::underlined,
            ftxui::text("ake") | ftxui::bold,
            ftxui::text(std::format(" v{}", WMAKE_VERSION)) | ftxui::dim,
        });

        ftxui::Elements sections;
        sections.push_back(ftxui::hbox({
            std::move(brand),
            ftxui::text("  "),
            std::move(status_badge),
            ftxui::text("  "),
            ftxui::text(url) | ftxui::color(ftxui::Color::Cyan)
                | ftxui::underlined | ftxui::hyperlink(url),
            ftxui::filler(),
            ftxui::text("r rebuild") | ftxui::dim,
        }));

        if (!report.ok) {
            sections.push_back(ftxui::separatorEmpty());
            sections.push_back(ftxui::text("Error") | ftxui::bold
                | ftxui::color(ftxui::Color::Red));
            std::size_t pos   = 0;
            bool first_line   = true;
            const auto& err_s = report.error;
            while (pos <= err_s.size()) {
                const std::size_t nl   = err_s.find('\n', pos);
                const std::string line = (nl == std::string::npos)
                    ? err_s.substr(pos)
                    : err_s.substr(pos, nl - pos);
                ftxui::Element el;
                const auto is_caret_line = [](std::string_view l) {
                    const std::size_t bar = l.find('|');
                    if (bar == std::string_view::npos || !l.starts_with("  ")) {
                        return false;
                    }
                    const std::string_view after = l.substr(bar + 1);
                    const std::size_t caret      = after.find('^');
                    return caret != std::string_view::npos
                        && after.find_first_not_of(" \t^")
                        == std::string_view::npos;
                };
                if (first_line) {
                    el = ftxui::paragraph(line)
                        | ftxui::color(ftxui::Color::Red) | ftxui::bold
                        | ftxui::flex;
                } else if (line.starts_with("  hint:")) {
                    el = ftxui::paragraph(line)
                        | ftxui::color(ftxui::Color::Cyan) | ftxui::flex;
                } else if (line.starts_with("> ") || is_caret_line(line)) {
                    el = ftxui::text(line) | ftxui::color(ftxui::Color::Red);
                } else {
                    el = ftxui::text(line) | ftxui::dim;
                }
                sections.push_back(ftxui::hbox({
                    ftxui::text("  "),
                    std::move(el),
                }));
                first_line = false;
                if (nl == std::string::npos) {
                    break;
                }
                pos = nl + 1;
            }
        }
        if (!report.stats.warnings.empty()) {
            sections.push_back(ftxui::separatorEmpty());
            sections.push_back(ftxui::text("Warnings") | ftxui::bold
                | ftxui::color(ftxui::Color::Yellow));
            const std::size_t shown = std::min<std::size_t>(
                report.stats.warnings.size(), MAX_DIAG_ENTRIES);
            for (std::size_t i = 0; i < shown; ++i) {
                sections.push_back(ftxui::hbox({
                    ftxui::text("  "),
                    ftxui::paragraph(report.stats.warnings[i])
                        | ftxui::color(ftxui::Color::Yellow) | ftxui::flex,
                }));
            }
            if (report.stats.warnings.size() > shown) {
                sections.push_back(ftxui::text(std::format("  ... and {} more",
                                       report.stats.warnings.size() - shown))
                    | ftxui::color(ftxui::Color::Yellow) | ftxui::dim);
            }
        }

        sections.push_back(ftxui::separatorEmpty());
        sections.push_back(section_title("Requests"));

        ftxui::Elements req_rows;
        if (reqs.empty()) {
            req_rows.push_back(
                ftxui::text("  waiting for requests...") | ftxui::dim);
        } else {
            for (const ServeRequestReport& r : reqs) {
                req_rows.push_back(ftxui::hbox({
                    ftxui::text("  "),
                    ftxui::text(std::format("{:>3} ", r.status)) | ftxui::bold
                        | ftxui::color(status_color(r.status)),
                    ftxui::text(r.method + " ") | ftxui::dim,
                    ftxui::text(r.path),
                }));
            }
        }
        sections.push_back(ftxui::vbox(std::move(req_rows))
            | ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, MAX_LOG_ENTRIES));

        const int term_width
            = std::max(MIN_DASHBOARD_WIDTH, ftxui::Terminal::Size().dimx);

        return ftxui::vbox({
                   ftxui::separatorEmpty(),
                   ftxui::hbox({ ftxui::text("  "),
                       ftxui::vbox(std::move(sections)) | ftxui::flex,
                       ftxui::text("  ") }),
                   ftxui::separatorEmpty(),
               })
            | ftxui::size(ftxui::WIDTH, ftxui::EQUAL, term_width);
    });

    auto root = ftxui::CatchEvent(renderer, [&](const ftxui::Event& event) {
        if (event == ftxui::Event::Character('r')
            || event == ftxui::Event::Character('R')) {
            trigger_rebuild();
            return true;
        }
        return false;
    });

    screen.Loop(root);

    anim_running.store(false, std::memory_order_release);
    ui.anim_cv.notify_all();
    stop_src.request_stop();
    if (server_thread.joinable()) {
        server_thread.join();
    }

    std::scoped_lock lock(ui.mutex);
    return ui.server_result;
}

} // namespace wm
