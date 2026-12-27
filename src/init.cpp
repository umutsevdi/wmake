#include "webmake.h"

#include <cctype>
#include <expected>
#include <filesystem>
#include <format>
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

    constexpr std::string_view TMPL_PACKAGE_JSON = R"({{
  "name": "{}",
  "version": "0.1.0",
  "private": true,
  "scripts": {{
    "build": "webmake build"
  }},
  "devDependencies": {{}}
}}
)";

    constexpr std::string_view TMPL_MINIMAL_BASE = R"(<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1.0">
  <title><wm-meta key="title" default="{}" /></title>
  <meta name="description" content="<wm-meta key='desc' />">
  <link rel="stylesheet" href="/static/css/style.css">
</head>
<body>
  <main>
    <wm-comp-body />
  </main>
</body>
</html>
)";

    constexpr std::string_view TMPL_MINIMAL_INDEX
        = R"(<wm-comp src="/base.html" title="{0}" desc="Welcome to {0}">
  <h1>{0}</h1>
  <p>Edit <code>pages/index.html</code> to get started.</p>
</wm-comp>
)";

    constexpr std::string_view TMPL_BLOG_NAV = R"(<nav>
  <a href="/"><wm-meta key="brand" default="{}" /></a>
  <a href="/blog/index.html">Blog</a>
</nav>
)";

    constexpr std::string_view TMPL_BLOG_BASE = R"(<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1.0">
  <title><wm-meta key="title" default="{0}" /></title>
  <meta name="description" content="<wm-meta key='desc' />">
  <link rel="stylesheet" href="/static/css/style.css">
</head>
<body>
  <wm-comp src="/nav.html" brand="{0}" />
  <main>
    <wm-comp-body />
  </main>
</body>
</html>
)";

    constexpr std::string_view TMPL_BLOG_CARD = R"(<article>
  <h2><a href="<wm-meta key='url' />"><wm-meta key="title" /></a></h2>
  <p><wm-meta key="desc" /></p>
</article>
)";

    constexpr std::string_view TMPL_BLOG_INDEX
        = R"(<wm-comp src="/base.html" title="{0}" desc="Welcome to {0}">
  <h1>{0}</h1>
  <section>
    <h2>Latest Posts</h2>
    <wm-iter src="blog" depth="1" sort="-date">
      <wm-comp src="/blog/card.html" />
    </wm-iter>
  </section>
</wm-comp>
)";

    constexpr std::string_view TMPL_BLOG_EACH = R"(<wm-comp
  src="/base.html"
  title="<wm-meta key='title' />"
  desc="<wm-meta key='desc' />">
  <article>
    <h1><wm-meta key="title" /></h1>
    <p><wm-meta key="date" /></p>
    <wm-md />
  </article>
</wm-comp>
)";

    constexpr std::string_view TMPL_BLOG_LIST
        = R"(<wm-comp src="/base.html" title="Blog - {}" desc="All blog posts">
  <h1>Blog</h1>
  <wm-iter sort="-date">
    <wm-comp src="/blog/card.html" />
  </wm-iter>
</wm-comp>
)";

    constexpr std::string_view TMPL_HELLO_POST = R"(---
title: Hello World
desc: First post powered by webmake
date: 2026-01-01
---

Welcome to your new **webmake** site!
)";

    constexpr std::string_view TMPL_SITEMAP
        = R"(<?xml version="1.0" encoding="UTF-8"?>
<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">
<wm-iter src="." depth="0" accept="*.html">
  <url>
    <loc>{}<wm-meta key="url" /></loc>
  </url>
</wm-iter>
</urlset>
)";

    constexpr std::string_view TMPL_RSS
        = R"(<?xml version="1.0" encoding="UTF-8"?>
<rss version="2.0">
<channel>
  <title>{0}</title>
  <link>{1}</link>
<wm-iter src="blog" depth="1" accept="*.html" ignore="index.html" sort="-date">
  <item>
    <title><wm-meta key="title" /></title>
    <link>{1}<wm-meta key="url" /></link>
    <description><wm-meta key="desc" /></description>
  </item>
</wm-iter>
</channel>
</rss>
)";

} // namespace

std::expected<InitResult, std::string> init_project(const InitOptions& options)
{
    const std::string pkg_name = sanitize_package_name(options.target_dir);
    const std::string base_url = strip_trailing_slash(options.base_url);

    std::vector<GeneratedFile> files;
    files.push_back(GeneratedFile {
        "package.json", std::format(TMPL_PACKAGE_JSON, pkg_name) });
    files.push_back(
        GeneratedFile { ".gitignore", std::string(DEFAULT_GITIGNORE) });
    files.push_back(
        GeneratedFile { "static/css/style.css", std::string(DEFAULT_CSS) });

    if (options.tmpl == INIT_MINIMAL) {
        files.push_back(GeneratedFile {
            "comp/base.html",
            std::format(TMPL_MINIMAL_BASE, options.site_title),
        });
        files.push_back(GeneratedFile {
            "pages/index.html",
            std::format(TMPL_MINIMAL_INDEX, options.site_title),
        });
    } else {
        files.push_back(GeneratedFile {
            "comp/nav.html",
            std::format(TMPL_BLOG_NAV, options.site_title),
        });
        files.push_back(GeneratedFile {
            "comp/base.html",
            std::format(TMPL_BLOG_BASE, options.site_title),
        });
        files.push_back(GeneratedFile {
            "comp/blog/card.html",
            std::string(TMPL_BLOG_CARD),
        });
        files.push_back(GeneratedFile {
            "pages/index.html",
            std::format(TMPL_BLOG_INDEX, options.site_title),
        });
        files.push_back(GeneratedFile {
            "pages/blog/[each].html",
            std::string(TMPL_BLOG_EACH),
        });
        files.push_back(GeneratedFile {
            "pages/blog/[list].html",
            std::format(TMPL_BLOG_LIST, options.site_title),
        });
        files.push_back(GeneratedFile {
            "pages/blog/hello-world.md",
            std::string(TMPL_HELLO_POST),
        });
        files.push_back(GeneratedFile {
            "pages/sitemap[post].xml",
            std::format(TMPL_SITEMAP, base_url),
        });
        files.push_back(GeneratedFile {
            "pages/rss[post].xml",
            std::format(TMPL_RSS, options.site_title, base_url),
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
        if (auto res
            = write_file(options.target_dir / file.rel_path, file.contents);
            !res) {
            return std::unexpected(std::move(res.error()));
        }
    }

    InitResult result;
    result.files_created = files.size();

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
