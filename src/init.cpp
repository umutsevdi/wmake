#include "webmake.h"

#include <sys/wait.h>
#include <unistd.h>

#include <cctype>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace wm {

namespace {

    struct GeneratedFile {
        std::filesystem::path rel_path;
        std::string contents;
    };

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

    std::expected<void, std::string> write_generated_file(
        const std::filesystem::path& path, std::string_view contents)
    {
        std::error_code ec;
        if (path.has_parent_path()) {
            std::filesystem::create_directories(path.parent_path(), ec);
            if (ec) {
                return std::unexpected("Failed to create directory "
                    + path.parent_path().string() + ": " + ec.message());
            }
        }

        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        if (!output) {
            return std::unexpected("Failed to write file: " + path.string());
        }
        output.write(
            contents.data(), static_cast<std::streamsize>(contents.size()));
        if (!output) {
            return std::unexpected(
                "Error while writing file: " + path.string());
        }
        return { };
    }

    std::expected<void, std::string> run_subcommand(
        const std::filesystem::path& cwd, const std::vector<std::string>& args)
    {
        const auto pid = fork();
        if (pid < 0) {
            return std::unexpected("Failed to fork process for " + args[0]);
        }

        if (pid == 0) {
            if (chdir(cwd.c_str()) != 0) {
                _exit(127);
            }
            std::vector<char*> argv;
            argv.reserve(args.size() + 1);
            for (const std::string& arg : args) {
                argv.push_back(const_cast<char*>(arg.c_str()));
            }
            argv.push_back(nullptr);
            execvp(argv[0], argv.data());
            _exit(127);
        }

        int status = 0;
        if (waitpid(pid, &status, 0) < 0) {
            return std::unexpected("Failed waiting for command: " + args[0]);
        }
        if (status != 0) {
            return std::unexpected("Command failed: " + args[0]);
        }
        return { };
    }

    constexpr std::string_view DEFAULT_CSS = R"(body {
    font-family: system-ui, -apple-system, sans-serif;
    line-height: 1.6;
    max-width: 44rem;
    margin: 2rem auto;
    padding: 0 1rem;
    color: #1f2937;
}

nav {
    display: flex;
    gap: 1rem;
    padding-bottom: 1rem;
    margin-bottom: 2rem;
    border-bottom: 1px solid #e5e7eb;
}

a {
    color: #2563eb;
}
)";

    constexpr std::string_view DEFAULT_GITIGNORE = R"(out/
node_modules/
.DS_Store
)";

} // namespace

std::expected<InitResult, std::string> init_project(const InitOptions& options)
{
    const std::string pkg_name = sanitize_package_name(options.target_dir);
    const std::string base_url = strip_trailing_slash(options.base_url);

    std::vector<GeneratedFile> files;

    files.push_back(GeneratedFile {
        "package.json",
        std::format("{{\n"
                    "  \"name\": \"{}\",\n"
                    "  \"version\": \"0.1.0\",\n"
                    "  \"private\": true,\n"
                    "  \"scripts\": {{\n"
                    "    \"build\": \"webmake build\"\n"
                    "  }},\n"
                    "  \"devDependencies\": {{}}\n"
                    "}}\n",
            pkg_name),
    });

    files.push_back(
        GeneratedFile { ".gitignore", std::string(DEFAULT_GITIGNORE) });
    files.push_back(
        GeneratedFile { "static/css/style.css", std::string(DEFAULT_CSS) });

    if (options.tmpl == INIT_MINIMAL) {
        files.push_back(GeneratedFile {
            "comp/base.html",
            std::format(
                "<!DOCTYPE html>\n"
                "<html lang=\"en\">\n"
                "<head>\n"
                "  <meta charset=\"UTF-8\">\n"
                "  <meta name=\"viewport\" content=\"width=device-width, "
                "initial-scale=1.0\">\n"
                "  <title><webmake-comp-meta key=\"title\" default=\"{}\" "
                "/></title>\n"
                "  <meta name=\"description\" content=\"<webmake-comp-meta "
                "key='desc' />\">\n"
                "  <link rel=\"stylesheet\" href=\"/static/css/style.css\">\n"
                "</head>\n"
                "<body>\n"
                "  <main>\n"
                "    <webmake-content />\n"
                "  </main>\n"
                "</body>\n"
                "</html>\n",
                options.site_title),
        });

        files.push_back(GeneratedFile {
            "pages/index.html",
            std::format(
                "<webmake-comp src=\"/base.html\" title=\"{}\" desc=\"Welcome "
                "to {}\">\n"
                "  <h1>{}</h1>\n"
                "  <p>Edit <code>pages/index.html</code> to get started.</p>\n"
                "</webmake-comp>\n",
                options.site_title, options.site_title, options.site_title),
        });
    } else {
        files.push_back(GeneratedFile {
            "comp/nav.html",
            std::format("<nav>\n"
                        "  <a href=\"/\"><webmake-comp-meta key=\"brand\" "
                        "default=\"{}\" /></a>\n"
                        "  <a href=\"/blog/index.html\">Blog</a>\n"
                        "</nav>\n",
                options.site_title),
        });

        files.push_back(GeneratedFile {
            "comp/base.html",
            std::format(
                "<!DOCTYPE html>\n"
                "<html lang=\"en\">\n"
                "<head>\n"
                "  <meta charset=\"UTF-8\">\n"
                "  <meta name=\"viewport\" content=\"width=device-width, "
                "initial-scale=1.0\">\n"
                "  <title><webmake-comp-meta key=\"title\" default=\"{}\" "
                "/></title>\n"
                "  <meta name=\"description\" content=\"<webmake-comp-meta "
                "key='desc' />\">\n"
                "  <link rel=\"stylesheet\" href=\"/static/css/style.css\">\n"
                "</head>\n"
                "<body>\n"
                "  <webmake-comp src=\"/nav.html\" brand=\"{}\" />\n"
                "  <main>\n"
                "    <webmake-content />\n"
                "  </main>\n"
                "</body>\n"
                "</html>\n",
                options.site_title, options.site_title),
        });

        files.push_back(GeneratedFile {
            "comp/blog/card.html",
            "<article>\n"
            "  <h2><a href=\"<webmake-md-meta key='url' />\"><webmake-md-meta "
            "key=\"title\" /></a></h2>\n"
            "  <p><webmake-md-meta key=\"desc\" /></p>\n"
            "</article>\n",
        });

        files.push_back(GeneratedFile {
            "pages/index.html",
            std::format(
                "<webmake-comp src=\"/base.html\" title=\"{}\" desc=\"Welcome "
                "to {}\">\n"
                "  <h1>{}</h1>\n"
                "  <section>\n"
                "    <h2>Latest Posts</h2>\n"
                "    <webmake-iter src=\"blog\" depth=\"1\" sort=\"-date\">\n"
                "      <webmake-comp src=\"/blog/card.html\" />\n"
                "    </webmake-iter>\n"
                "  </section>\n"
                "</webmake-comp>\n",
                options.site_title, options.site_title, options.site_title),
        });

        files.push_back(GeneratedFile {
            "pages/blog/[each].html",
            "<webmake-comp\n"
            "  src=\"/base.html\"\n"
            "  title=\"<webmake-md-meta key='title' />\"\n"
            "  desc=\"<webmake-md-meta key='desc' />\">\n"
            "  <article>\n"
            "    <h1><webmake-md-meta key=\"title\" /></h1>\n"
            "    <p><webmake-md-meta key=\"date\" /></p>\n"
            "    <webmake-md />\n"
            "  </article>\n"
            "</webmake-comp>\n",
        });

        files.push_back(GeneratedFile {
            "pages/blog/[list].html",
            std::format("<webmake-comp src=\"/base.html\" title=\"Blog - {}\" "
                        "desc=\"All blog posts\">\n"
                        "  <h1>Blog</h1>\n"
                        "  <webmake-iter sort=\"-date\">\n"
                        "    <webmake-comp src=\"/blog/card.html\" />\n"
                        "  </webmake-iter>\n"
                        "</webmake-comp>\n",
                options.site_title),
        });

        files.push_back(GeneratedFile {
            "pages/blog/hello-world.md",
            "---\n"
            "title: Hello World\n"
            "desc: First post powered by webmake\n"
            "date: 2026-01-01\n"
            "---\n\n"
            "Welcome to your new **webmake** site!\n",
        });

        files.push_back(GeneratedFile {
            "pages/sitemap[post].xml",
            std::format(
                "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                "<urlset "
                "xmlns=\"http://www.sitemaps.org/schemas/sitemap/0.9\">\n"
                "<webmake-iter src=\".\" depth=\"0\" accept=\"*.html\">\n"
                "  <url>\n"
                "    <loc>{}<webmake-md-meta key=\"url\" /></loc>\n"
                "  </url>\n"
                "</webmake-iter>\n"
                "</urlset>\n",
                base_url),
        });

        files.push_back(GeneratedFile {
            "pages/rss[post].xml",
            std::format(
                "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                "<rss version=\"2.0\">\n"
                "<channel>\n"
                "  <title>{}</title>\n"
                "  <link>{}</link>\n"
                "<webmake-iter src=\"blog\" depth=\"1\" accept=\"*.html\" "
                "ignore=\"index.html\" sort=\"-date\">\n"
                "  <item>\n"
                "    <title><webmake-md-meta key=\"title\" /></title>\n"
                "    <link>{}<webmake-md-meta key=\"url\" /></link>\n"
                "    <description><webmake-md-meta key=\"desc\" "
                "/></description>\n"
                "  </item>\n"
                "</webmake-iter>\n"
                "</channel>\n"
                "</rss>\n",
                options.site_title, base_url, base_url),
        });
    }

    if (!options.force) {
        std::error_code ec;
        for (const GeneratedFile& file : files) {
            const auto dst = options.target_dir / file.rel_path;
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

    for (const GeneratedFile& file : files) {
        const auto dst = options.target_dir / file.rel_path;
        if (auto res = write_generated_file(dst, file.contents); !res) {
            return std::unexpected(std::move(res.error()));
        }
    }

    InitResult result;
    result.files_created = files.size();

    if (options.run_git_init) {
        if (auto res = run_subcommand(options.target_dir, { "git", "init" });
            !res) {
            return std::unexpected(std::move(res.error()));
        }
        result.git_initialized = true;
    }

    if (options.run_npm_install) {
        if (auto res = run_subcommand(options.target_dir, { "npm", "install" });
            !res) {
            return std::unexpected(std::move(res.error()));
        }
        result.npm_installed = true;
    }

    return result;
}

} // namespace wm
