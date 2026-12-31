#include "cli/ui.h"
#include "wmake.h"

#include <CLI/CLI.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace {

volatile std::sig_atomic_t g_shutdown_requested = 0;

void handle_shutdown_signal(int) { g_shutdown_requested = 1; }

struct BuildOptionHandles {
    CLI::Option* out_opt = nullptr;
};

BuildOptionHandles add_build_options(
    CLI::App* cmd, wm::BuildOptions& options, bool& skip_npm, bool& skip_exec)
{
    cmd->add_option("-i,--input", options.input_dir, "Site root directory")
        ->default_val(".");
    auto* out_opt = cmd->add_option("-o,--output", options.output_dir,
        "Output directory (default: <input>/out)");
    cmd->add_option(
           "-j,--jobs", options.threads, "Worker thread count (0=auto)")
        ->default_val(0);
    cmd->add_flag(
        "--drafts", options.include_drafts, "Include draft: true posts");
    cmd->add_flag(
        "--no-npm", skip_npm, "Skip npm install and npm hook scripts");
    cmd->add_flag(
        "--no-exec", skip_exec, "Disable <wm-exec> template command execution");
    cmd->add_flag("--offline", options.offline,
        "Use cached remote responses only (no network requests)");
    cmd->add_option("--allow-root", options.extra_roots,
        "Additional root directory allowed for [each] src:, <wm-fetch>, and "
        "JSON <wm-iter> (repeatable)");
    return BuildOptionHandles { out_opt };
}

std::filesystem::path default_output_for_input(
    const std::filesystem::path& input_dir)
{
    return (input_dir == ".") ? std::filesystem::path("out")
                              : (input_dir / "out");
}

} // namespace

int main(int argc, char** argv)
{
    CLI::App app { wm::format_brand()
        + " v" WMAKE_VERSION " - Static site generator" };
    app.set_version_flag("-v,--version",
        wm::format_brand()
            + " v" WMAKE_VERSION " (Umut Sevdi <mail@umutsevdi.com>)");
    app.require_subcommand(0, 1);

    wm::BuildOptions build_options;
    bool skip_npm  = false;
    bool skip_exec = false;
    const auto root_handles
        = add_build_options(&app, build_options, skip_npm, skip_exec);

    auto* build_cmd = app.add_subcommand("build", "Build the static site");
    const auto build_handles
        = add_build_options(build_cmd, build_options, skip_npm, skip_exec);

    wm::ServeOptions serve_options;
    bool serve_skip_npm  = false;
    bool serve_skip_exec = false;
    bool disable_reload  = false;
    auto* serve_cmd      = app.add_subcommand(
        "serve", "Watch files, rebuild on change, and serve locally");
    const auto serve_handles = add_build_options(
        serve_cmd, serve_options.build, serve_skip_npm, serve_skip_exec);
    serve_cmd->add_option("--host", serve_options.host, "Bind address")
        ->default_val("127.0.0.1");
    serve_cmd->add_option("-p,--port", serve_options.port, "HTTP port")
        ->default_val(8080);
    serve_cmd
        ->add_option(
            "--poll", serve_options.poll_ms, "Watch poll interval (ms)")
        ->default_val(200);
    serve_cmd->add_flag(
        "--no-reload", disable_reload, "Disable live browser reload");

    wm::InitOptions init_options;
    bool non_interactive = false;

    std::vector<std::string> template_names;
    for (const wm::TemplateEntry& entry : wm::embedded_templates()) {
        template_names.emplace_back(entry.name);
    }

    auto* init_cmd = app.add_subcommand("init", "Initialize a new site");
    init_cmd->add_option("dir", init_options.target_dir, "Target directory")
        ->default_val(".");
    init_cmd->add_option("-t,--template", init_options.tmpl, "Starter template")
        ->check(CLI::IsMember(template_names))
        ->default_val("blog");
    init_cmd->add_option("--title", init_options.site_title, "Site title")
        ->default_val("My Site");
    init_cmd->add_option("--url", init_options.base_url, "Site base URL")
        ->default_val("https://example.com");
    init_cmd->add_flag("--git", init_options.run_git_init, "Run git init");
    init_cmd->add_flag(
        "--npm", init_options.run_npm_install, "Run npm install");
    init_cmd->add_flag(
        "-f,--force", init_options.force, "Overwrite existing files");
    init_cmd->add_flag(
        "-y,--yes", non_interactive, "Skip interactive wizard and use flags");

    auto* skill_cmd = app.add_subcommand(
        "skill", "Print the embedded agent skill (SKILL.md) to stdout");

    CLI11_PARSE(app, argc, argv);

    if (skill_cmd->parsed()) {
        wm::write_stdout_raw(wm::embedded_skill());
        return EXIT_SUCCESS;
    }

    if (init_cmd->parsed()) {
        if (!non_interactive && wm::is_interactive_tty()) {
            if (!wm::run_init_wizard(init_options)) {
                wm::print_warning("init cancelled");
                return EXIT_SUCCESS;
            }
        }

        const auto res = wm::init_project(init_options);
        if (!res) {
            wm::print_error(res.error());
            return EXIT_FAILURE;
        }

        wm::print_ok(std::format("initialized {} ({} files created{}{})",
            init_options.target_dir.string(), res->files_created,
            res->git_initialized ? ", git init" : "",
            res->npm_installed ? ", npm install" : ""));
        return EXIT_SUCCESS;
    }

    if (serve_cmd->parsed()) {
        if (serve_handles.out_opt->count() == 0) {
            serve_options.build.output_dir
                = default_output_for_input(serve_options.build.input_dir);
        }
        serve_options.build.run_npm    = !serve_skip_npm;
        serve_options.build.allow_exec = !serve_skip_exec;
        serve_options.live_reload      = !disable_reload;

        if (wm::is_interactive_tty()) {
            const auto res = wm::run_serve_ui(serve_options);
            if (!res) {
                wm::print_error(res.error());
                return EXIT_FAILURE;
            }
            return EXIT_SUCCESS;
        }

        std::stop_source stop_src;
        g_shutdown_requested = 0;
        std::signal(SIGINT, handle_shutdown_signal);
#ifndef _WIN32
        std::signal(SIGTERM, handle_shutdown_signal);
#endif

        std::atomic<bool> serve_done { false };
        std::jthread signal_watcher([&] {
            while (!serve_done.load(std::memory_order_acquire)) {
                if (g_shutdown_requested != 0) {
                    stop_src.request_stop();
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        });

        const auto res = wm::serve_site(serve_options, stop_src.get_token());
        serve_done.store(true, std::memory_order_release);
        signal_watcher.join();
        if (!res) {
            wm::print_error(res.error());
            return EXIT_FAILURE;
        }
        return EXIT_SUCCESS;
    }

    if (root_handles.out_opt->count() == 0
        && build_handles.out_opt->count() == 0) {
        build_options.output_dir
            = default_output_for_input(build_options.input_dir);
    }
    build_options.run_npm    = !skip_npm;
    build_options.allow_exec = !skip_exec;
    const auto result        = wm::build_site(build_options);
    if (!result) {
        for (const std::string& warning : result.error().warnings) {
            wm::print_warning(warning);
        }
        wm::print_error(result.error().message);
        return EXIT_FAILURE;
    }

    for (const std::string& warning : result->warnings) {
        wm::print_warning(warning);
    }

    wm::print_ok(
        std::format("built site -> {} ({} static, {} comps, {} pre, {} pages, "
                    "{} md pages, {} lists, {} emitted, {} post, {} pruned)",
            build_options.output_dir.string(), result->static_files,
            result->components, result->pre_pages, result->regular_pages,
            result->each_pages, result->list_pages, result->emitted_pages,
            result->post_pages, result->pruned_files));
    return EXIT_SUCCESS;
}
