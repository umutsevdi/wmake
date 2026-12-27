#include "webmake.h"

#include <CLI/CLI.hpp>

#include <unistd.h>

#include <cstdlib>
#include <print>
#include <string>

int main(int argc, char** argv)
{
    CLI::App app { "webmake - Static site generator" };
    app.require_subcommand(0, 1);

    wm::BuildOptions build_options;
    app.add_option("-i,--input", build_options.input_dir, "Site root directory")
        ->default_val(".");
    app.add_option("-o,--output", build_options.output_dir, "Output directory")
        ->default_val("out");
    app.add_option(
           "-j,--jobs", build_options.threads, "Worker thread count (0=auto)")
        ->default_val(0);

    auto* build_cmd = app.add_subcommand("build", "Build the static site");
    build_cmd
        ->add_option(
            "-i,--input", build_options.input_dir, "Site root directory")
        ->default_val(".");
    build_cmd
        ->add_option(
            "-o,--output", build_options.output_dir, "Output directory")
        ->default_val("out");
    build_cmd
        ->add_option(
            "-j,--jobs", build_options.threads, "Worker thread count (0=auto)")
        ->default_val(0);

    wm::InitOptions init_options;
    std::string tmpl_name = "blog";
    bool non_interactive  = false;

    auto* init_cmd = app.add_subcommand("init", "Initialize a new site");
    init_cmd->add_option("dir", init_options.target_dir, "Target directory")
        ->default_val(".");
    init_cmd
        ->add_option(
            "-t,--template", tmpl_name, "Starter template (blog|minimal)")
        ->check(CLI::IsMember({ "blog", "minimal" }))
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

    CLI11_PARSE(app, argc, argv);

    if (init_cmd->parsed()) {
        init_options.tmpl
            = tmpl_name == "minimal" ? wm::INIT_MINIMAL : wm::INIT_BLOG;

        const bool is_tty
            = (isatty(STDIN_FILENO) != 0) && (isatty(STDOUT_FILENO) != 0);
        if (!non_interactive && is_tty) {
            if (!wm::run_init_wizard(init_options)) {
                std::println("init cancelled.");
                return EXIT_SUCCESS;
            }
        }

        const auto res = wm::init_project(init_options);
        if (!res) {
            std::println(stderr, "error: {}", res.error());
            return EXIT_FAILURE;
        }

        std::println("initialized {} ({} files created{}{})",
            init_options.target_dir.string(), res->files_created,
            res->git_initialized ? ", git init" : "",
            res->npm_installed ? ", npm install" : "");
        return EXIT_SUCCESS;
    }

    const auto result = wm::build_site(build_options);
    if (!result) {
        std::println(stderr, "error: {}", result.error());
        return EXIT_FAILURE;
    }

    for (const std::string& warning : result->warnings) {
        std::println(stderr, "warning: {}", warning);
    }

    std::println("built site -> {} ({} static, {} comps, {} pre, {} pages, "
                 "{} md pages, {} lists, {} post)",
        build_options.output_dir.string(), result->static_files,
        result->components, result->pre_pages, result->regular_pages,
        result->each_pages, result->list_pages, result->post_pages);
    return EXIT_SUCCESS;
}
