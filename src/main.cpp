#include "webmake.h"

#include <CLI/CLI.hpp>

#include <cstdlib>
#include <print>

int main(int argc, char** argv)
{
    CLI::App app { "webmake - Static site generator" };

    wm::BuildOptions options;
    app.add_option("-i,--input", options.input_dir, "Site root directory")
        ->default_val(".");
    app.add_option("-o,--output", options.output_dir, "Output directory")
        ->default_val("out");
    app.add_option("-j,--jobs", options.threads, "Worker thread count (0=auto)")
        ->default_val(0);

    CLI11_PARSE(app, argc, argv);

    const auto result = wm::build_site(options);
    if (!result) {
        std::println(stderr, "error: {}", result.error());
        return EXIT_FAILURE;
    }

    std::println("built site -> {} ({} static, {} comps, {} pre, {} pages, "
                 "{} md pages, {} lists, {} post)",
        options.output_dir.string(), result->static_files, result->components,
        result->pre_pages, result->regular_pages, result->each_pages,
        result->list_pages, result->post_pages);
    return EXIT_SUCCESS;
}
