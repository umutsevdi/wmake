#include <cmark-gfm.h>
#include <CLI/CLI.hpp>

#include <cstdlib>
#include <memory>
#include <print>
#include <string_view>

int main(int argc, char** argv)
{
    CLI::App app { "webmake - Static site generator" };
    CLI11_PARSE(app, argc, argv);

    constexpr std::string_view md = "# webmake";
    auto free_cstr                = [](char* ptr) noexcept { std::free(ptr); };
    std::unique_ptr<char, decltype(free_cstr)> html(
        cmark_markdown_to_html(md.data(), md.size(), CMARK_OPT_DEFAULT),
        free_cstr);

    std::println("{}", html.get());
    return 0;
}
