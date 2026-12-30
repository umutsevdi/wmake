#include "wmake.h"

#include <doctest/doctest.h>
#include <httplib.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib> // NOLINT(misc-include-cleaner) -- POSIX setenv/unsetenv
#include <expected>
#include <filesystem>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

struct TempDir {
    std::filesystem::path path;

    explicit TempDir(std::string_view name)
        : path(std::filesystem::temp_directory_path() / name)
    {
        std::filesystem::remove_all(path);
    }

    TempDir(const TempDir&)            = delete;
    TempDir& operator=(const TempDir&) = delete;
    TempDir(TempDir&&)                 = delete;
    TempDir& operator=(TempDir&&)      = delete;

    ~TempDir() { std::filesystem::remove_all(path); }
};

std::string read_all(const std::filesystem::path& path)
{
    auto res = wm::read_file(path);
    REQUIRE(res.has_value());
    return std::move(*res);
}

void write_file(const std::filesystem::path& path, std::string_view text)
{
    REQUIRE(wm::write_file(path, text).has_value());
}

void set_test_env(const char* key, const char* value)
{
#ifdef _WIN32
    _putenv_s(key, value);
#else
    setenv(key, value, 1); // NOLINT(misc-include-cleaner)
#endif
}

void unset_test_env(const char* key)
{
#ifdef _WIN32
    _putenv_s(key, "");
#else
    unsetenv(key); // NOLINT(misc-include-cleaner)
#endif
}

wm::MarkdownDoc make_doc(std::string_view rel_path,
    std::unordered_map<std::string, std::string> meta = { },
    std::string html                                  = { })
{
    wm::MarkdownDoc doc;
    doc.rel_path = rel_path;
    doc.rel_dir  = doc.rel_path.parent_path();
    if (doc.rel_dir.empty()) {
        doc.rel_dir = ".";
    }
    doc.filename  = doc.rel_path.filename().string();
    doc.slug      = doc.rel_path.stem().string();
    auto html_rel = doc.rel_path;
    html_rel.replace_extension(".html");
    doc.url  = "/" + html_rel.generic_string();
    doc.meta = std::move(meta);
    doc.meta.try_emplace("url", doc.url);
    doc.meta.try_emplace("slug", doc.slug);
    doc.html = std::move(html);
    return doc;
}

template <typename Pred> bool poll_until(Pred&& pred, int attempts = 40)
{
    for (int i = 0; i < attempts; ++i) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

} // namespace

TEST_CASE("constexpr glob_match and parse_frontmatter")
{
    static_assert(wm::glob_match("*.md", "post.md"));
    static_assert(!wm::glob_match("*.md", "post.html"));
    static_assert(wm::glob_match("draft-?.md", "draft-1.md"));
    static_assert(wm::glob_match_any("*.xml, draft-*.md", "draft-foo.md"));
    static_assert(!wm::glob_match_any("*.xml, draft-*.md", "post.md"));

    CHECK(wm::glob_match("blog/*.md", "blog/post.md"));
    CHECK_FALSE(wm::glob_match("blog/*.md", "notes/post.md"));

    const auto res = wm::parse_frontmatter("---\n"
                                           "title: \"Hello World\"\n"
                                           "desc: Simple intro\n"
                                           "author: Umut\n"
                                           "---\n"
                                           "# Body\n");
    CHECK(res.meta.at("title") == "Hello World");
    CHECK(res.meta.at("desc") == "Simple intro");
    CHECK(res.meta.at("author") == "Umut");
    CHECK(res.body == "# Body\n");
    CHECK(wm::slugify("Hello, World! 2026") == "hello-world-2026");
    CHECK(wm::slugify("Caf\xC3\xA9 & C++") == "caf-c");
}

TEST_CASE("components: args, default and named slots, scoping, and errors")
{
    SUBCASE("nested components, markdown context, and named slots")
    {
        const std::vector<wm::MarkdownDoc> docs {
            make_doc("blog/post.md",
                { { "title", "Post Title" }, { "desc", "Post Desc" } },
                "<p>Body</p>"),
        };

        wm::ComponentMap comps = {
            { "nav.html",
                "<nav><wm-meta key=\"brand\" default=\"wm\" /></nav>" },
            { "layout/base.html",
                "<!DOCTYPE html><html><head>"
                "<title><wm-meta key=\"title\" /></title>"
                "<meta name=\"description\" content=\"<wm-meta key='desc' />\">"
                "<wm-comp-body name=\"head\" />"
                "</head><body>"
                "<wm-comp src=\"/nav.html\" brand=\"wmake\" />"
                "<main><wm-comp-body /></main>"
                "</body></html>" },
        };

        const std::string page = "<wm-comp src=\"/layout/base.html\" "
                                 "title=\"<wm-meta key='title' />\" "
                                 "desc=\"<wm-meta key='desc' />\">"
                                 "<wm-slot name=\"head\"><link "
                                 "rel=\"stylesheet\" href=\"/a.css\"></wm-slot>"
                                 "<article><wm-md /></article>"
                                 "</wm-comp>";

        const wm::RenderContext ctx { docs, comps, "blog", &docs[0] };
        const auto rendered = wm::render_html_template(page, ctx);
        REQUIRE(rendered.has_value());

        CHECK(rendered->find("<title>Post Title</title>") != std::string::npos);
        CHECK(rendered->find("content=\"Post Desc\"") != std::string::npos);
        CHECK(rendered->find("<link rel=\"stylesheet\" href=\"/a.css\">")
            != std::string::npos);
        CHECK(rendered->find("<nav>wmake</nav>") != std::string::npos);
        CHECK(rendered->find("<main><article><p>Body</p></article></main>")
            != std::string::npos);
    }

    SUBCASE("slot content preserves caller component meta scope")
    {
        const std::vector<wm::MarkdownDoc> docs;
        const wm::ComponentMap comps = {
            { "outer.html",
                "<wm-comp src=\"/inner.html\" label=\"inner\">"
                "<span class=\"from-outer\"><wm-meta key=\"label\" /></span>"
                "<wm-comp-body />"
                "</wm-comp>" },
            { "inner.html",
                "<div data-inner=\"<wm-meta key='label' />\"><wm-comp-body "
                "/></div>" },
        };

        const wm::RenderContext ctx { docs, comps, ".", nullptr };
        const auto rendered
            = wm::render_html_template("<wm-comp src=\"/outer.html\" "
                                       "label=\"outer\"><b>leaf</b></wm-comp>",
                ctx);
        REQUIRE(rendered.has_value());
        CHECK(*rendered
            == "<div data-inner=\"inner\">"
               "<span class=\"from-outer\">outer</span>"
               "<b>leaf</b></div>");
    }

    SUBCASE(
        "missing components, circular includes, and file:line:col locations")
    {
        const std::vector<wm::MarkdownDoc> docs;
        const wm::ComponentMap comps = {
            { "a.html", "<wm-comp src=\"/b.html\" />" },
            { "b.html", "<wm-comp src=\"/a.html\" />" },
            { "broken.html",
                "<div>\n  <wm-comp src=\"/nope.html\" />\n</div>\n" },
            { "warn.html", "<p>\n  <wm-meta key=\"missing_k\" />\n</p>\n" },
        };

        std::vector<std::string> warnings;
        const wm::RenderContext ctx { docs, comps, ".", nullptr, &warnings,
            wm::ESCAPE_HTML, "src/pages/index.html" };

        const auto cycle_err
            = wm::render_html_template("<wm-comp src=\"/a.html\" />", ctx);
        REQUIRE_FALSE(cycle_err.has_value());
        CHECK(cycle_err.error().find("a.html -> b.html -> a.html")
            != std::string::npos);

        const auto err_in_page = wm::render_html_template(
            "<html>\n<body>\n  <wm-if cond=\"bad\" type=\"env\" "
            "key=\"X\">x</wm-if>\n</body>\n</html>",
            ctx);
        REQUIRE_FALSE(err_in_page.has_value());
        CHECK(err_in_page.error().find("src/pages/index.html:3:3:")
            != std::string::npos);
        CHECK(err_in_page.error().find("> 3 |") != std::string::npos);
        CHECK(err_in_page.error().find("^^^") != std::string::npos);
        CHECK(err_in_page.error().find("hint:") != std::string::npos);

        const auto err_in_comp
            = wm::render_html_template("<wm-comp src=\"/broken.html\" />", ctx);
        REQUIRE_FALSE(err_in_comp.has_value());
        CHECK(err_in_comp.error().find("src/comp/broken.html:2:3:")
            != std::string::npos);
        CHECK(err_in_comp.error().find("expected src/comp/nope.html")
            != std::string::npos);
        CHECK(err_in_comp.error().find("> 2 |") != std::string::npos);

        const auto warn_in_comp
            = wm::render_html_template("<wm-comp src=\"/warn.html\" />", ctx);
        REQUIRE(warn_in_comp.has_value());
        REQUIRE(warnings.size() == 1);
        CHECK(warnings[0].find("src/comp/warn.html:2:3:") != std::string::npos);
    }

    SUBCASE("strict tag, attribute, and value validation with suggestions")
    {
        std::vector<wm::MarkdownDoc> docs;
        wm::ComponentMap comps;
        std::vector<std::string> warnings;
        const wm::RenderContext ctx { docs, comps, ".", nullptr, &warnings,
            wm::ESCAPE_HTML, "src/pages/tags.html" };

        const auto bad_iter_attr = wm::render_html_template(
            "<wm-iter types=\"tags\" scope=\"site\" sort=\"-tag_count\">"
            "x</wm-iter>",
            ctx);
        REQUIRE_FALSE(bad_iter_attr.has_value());
        CHECK(bad_iter_attr.error().find("Unknown attribute 'types'")
            != std::string::npos);
        CHECK(bad_iter_attr.error().find("Did you mean 'type'?")
            != std::string::npos);

        const auto bad_tag
            = wm::render_html_template("<wm-mets key=\"title\" />", ctx);
        REQUIRE_FALSE(bad_tag.has_value());
        CHECK(
            bad_tag.error().find("Unknown tag <wm-mets>") != std::string::npos);
        CHECK(bad_tag.error().find("Did you mean <wm-meta>?")
            != std::string::npos);

        const auto bad_iter_type = wm::render_html_template(
            "<wm-iter type=\"posts\">x</wm-iter>", ctx);
        REQUIRE_FALSE(bad_iter_type.has_value());
        CHECK(bad_iter_type.error().find("Invalid type 'posts'")
            != std::string::npos);

        const auto bad_tag_scope = wm::render_html_template(
            "<wm-iter type=\"tags\" scope=\"global\">x</wm-iter>", ctx);
        REQUIRE_FALSE(bad_tag_scope.has_value());
        CHECK(bad_tag_scope.error().find("Invalid scope 'global'")
            != std::string::npos);

        const auto bad_tag_sort = wm::render_html_template(
            "<wm-iter type=\"tags\" sort=\"-tag_counts\">x</wm-iter>", ctx);
        REQUIRE_FALSE(bad_tag_sort.has_value());
        CHECK(bad_tag_sort.error().find("Did you mean '-tag_count'?")
            != std::string::npos);

        const auto bad_depth = wm::render_html_template(
            "<wm-iter depth=\"abc\">x</wm-iter>", ctx);
        REQUIRE_FALSE(bad_depth.has_value());
        CHECK(bad_depth.error().find("Invalid value 'abc' for 'depth'")
            != std::string::npos);

        const auto bad_meta_type = wm::render_html_template(
            "<wm-meta key=\"title\" type=\"pages\" />", ctx);
        REQUIRE_FALSE(bad_meta_type.has_value());
        CHECK(bad_meta_type.error().find("Invalid type 'pages'")
            != std::string::npos);

        const auto bad_raw = wm::render_html_template(
            "<wm-meta key=\"title\" raw=\"yes\" />", ctx);
        REQUIRE_FALSE(bad_raw.has_value());
        CHECK(bad_raw.error().find("Invalid value 'yes' for 'raw'")
            != std::string::npos);

        const auto bad_toc
            = wm::render_html_template("<wm-toc min=\"4\" max=\"2\" />", ctx);
        REQUIRE_FALSE(bad_toc.has_value());
        CHECK(bad_toc.error().find("greater than max") != std::string::npos);

        const auto bad_else
            = wm::render_html_template("<wm-else>x</wm-else>", ctx);
        REQUIRE_FALSE(bad_else.has_value());
        CHECK(bad_else.error().find("only be used inside <wm-if>")
            != std::string::npos);

        const auto bad_slot
            = wm::render_html_template("<wm-slot name=\"a\">x</wm-slot>", ctx);
        REQUIRE_FALSE(bad_slot.has_value());
        CHECK(bad_slot.error().find("only be used directly inside <wm-comp>")
            != std::string::npos);

        const auto missing_val = wm::render_html_template(
            "<wm-if cond=\"eq\" type=\"env\" key=\"X\">x</wm-if>", ctx);
        REQUIRE_FALSE(missing_val.has_value());
        CHECK(missing_val.error().find("requires a 'value' attribute")
            != std::string::npos);

        const auto warn_exist_val = wm::render_html_template(
            "<wm-if cond=\"exist\" type=\"env\" key=\"X\" value=\"1\">x"
            "</wm-if>",
            ctx);
        REQUIRE(warn_exist_val.has_value());
        REQUIRE(warnings.size() == 1);
        CHECK(warnings[0].find("is ignored") != std::string::npos);
    }
}

TEST_CASE("escaping, raw meta, wm-iter limit, wm-getenv, and wm-if")
{
    SUBCASE("html escaping avoids double-escaping and supports raw")
    {
        const std::vector<wm::MarkdownDoc> docs {
            make_doc("blog/p.md",
                {
                    { "title", "R&D \"Notes\" <v1>" },
                    { "badge", "<b>OK</b>" },
                }),
        };

        wm::ComponentMap comps = {
            { "base.html",
                "<title><wm-meta key=\"title\" /></title>"
                "<meta content=\"<wm-meta key='title' />\">"
                "<wm-meta key=\"badge\" raw=\"true\" />" },
        };

        const wm::RenderContext ctx { docs, comps, "blog", &docs[0] };
        const auto rendered = wm::render_html_template(
            "<wm-comp src=\"/base.html\" title=\"<wm-meta key='title' />\" />",
            ctx);
        REQUIRE(rendered.has_value());
        CHECK(*rendered
            == "<title>R&amp;D &quot;Notes&quot; &lt;v1&gt;</title>"
               "<meta content=\"R&amp;D &quot;Notes&quot; &lt;v1&gt;\">"
               "<b>OK</b>");
    }

    SUBCASE("wm-iter limit applies after sorting")
    {
        const std::vector<wm::MarkdownDoc> docs {
            make_doc("blog/a.md", { { "date", "2026-01-01" } }),
            make_doc("blog/b.md", { { "date", "2026-01-03" } }),
            make_doc("blog/c.md", { { "date", "2026-01-02" } }),
        };

        const wm::ComponentMap comps;
        const wm::RenderContext ctx { docs, comps, ".", nullptr };
        const auto rendered = wm::render_html_template(
            "<wm-iter src=\"blog\" sort=\"-date\" limit=\"2\">"
            "<wm-meta key=\"slug\" />,"
            "</wm-iter>",
            ctx);
        REQUIRE(rendered.has_value());
        CHECK(*rendered == "b,c,");
    }

    SUBCASE("wm-iter type=tags on untagged doc does not fall back to site tags")
    {
        const std::vector<wm::MarkdownDoc> docs {
            make_doc("blog/a.md", { { "tags", "alpha, beta" } }),
            make_doc("blog/b.md"),
        };
        const wm::ComponentMap comps;
        const wm::RenderContext ctx { docs, comps, "blog", &docs[1] };

        const auto implicit_page = wm::render_html_template(
            "<wm-iter type=\"tags\"><wm-meta key=\"tag\" /></wm-iter>", ctx);
        REQUIRE(implicit_page.has_value());
        CHECK(implicit_page->empty());

        const auto explicit_page = wm::render_html_template(
            "<wm-iter type=\"tags\" scope=\"page\"><wm-meta key=\"tag\" "
            "/></wm-iter>",
            ctx);
        REQUIRE(explicit_page.has_value());
        CHECK(explicit_page->empty());

        const auto explicit_site = wm::render_html_template(
            "<wm-iter type=\"tags\" scope=\"site\">[<wm-meta key=\"tag\" "
            "/>]</wm-iter>",
            ctx);
        REQUIRE(explicit_site.has_value());
        CHECK(*explicit_site == "[alpha][beta]");
    }

    SUBCASE("wm-getenv and wm-if across page, comp, and env")
    {
        set_test_env("WM_TEST_ENV", "Release");
        unset_test_env("WM_TEST_MISSING");

        const std::vector<wm::MarkdownDoc> docs {
            make_doc("blog/post.md",
                { { "title", "C++ Guide" }, { "tags", "cpp, wmake" } }),
        };

        wm::ComponentMap comps = {
            { "banner.html",
                "<wm-if cond=\"exist\" type=\"comp\" key=\"subtitle\">"
                "<em><wm-meta key=\"subtitle\" /></em>"
                "<wm-else><em>none</em></wm-else>"
                "</wm-if>"
                "<wm-if cond=\"eq\" type=\"env\" key=\"WM_TEST_ENV\" "
                "value=\"Release\">"
                "<b>prod:<wm-getenv key=\"WM_TEST_ENV\" /></b>"
                "</wm-if>"
                "<wm-if cond=\"neq\" type=\"env\" key=\"WM_TEST_ENV\" "
                "value=\"Debug\">"
                "<i>not-debug</i>"
                "</wm-if>"
                "<wm-if cond=\"match\" type=\"page\" key=\"tags\" "
                "value=\"*cpp*\">"
                "<u>cpp-tag</u>"
                "</wm-if>" },
        };

        std::vector<std::string> warnings;
        const wm::RenderContext ctx { docs, comps, "blog", &docs[0],
            &warnings };

        const auto with_sub = wm::render_html_template(
            "<wm-comp src=\"/banner.html\" subtitle=\"Hello\" />", ctx);
        REQUIRE(with_sub.has_value());
        CHECK(*with_sub
            == "<em>Hello</em><b>prod:Release</b><i>not-debug</i><u>cpp-tag</"
               "u>");

        const auto without_sub
            = wm::render_html_template("<wm-comp src=\"/banner.html\" />", ctx);
        REQUIRE(without_sub.has_value());
        CHECK(*without_sub
            == "<em>none</em><b>prod:Release</b><i>not-debug</i><u>cpp-tag</"
               "u>");

        const auto env_default = wm::render_html_template(
            "<a href=\"<wm-getenv key='WM_TEST_MISSING' "
            "default='https://fallback.test' />\">x</a>",
            ctx);
        REQUIRE(env_default.has_value());
        CHECK(*env_default == "<a href=\"https://fallback.test\">x</a>");
        CHECK(warnings.empty());

        unset_test_env("WM_TEST_ENV");
    }
}

TEST_CASE("build_site integrates static, comp, pages, [each], [list], [pre], "
          "and [post]")
{
    const TempDir root("wmake_test_site_full");
    const auto site = root.path / "site";
    const auto out  = root.path / "out";

    write_file(site / "static/css/main.css", "body{}");
    write_file(site / "src/comp/base.html",
        "<html><head><title><wm-meta key=\"title\" /></title></head>"
        "<body><wm-comp-body /></body></html>");
    write_file(site / "src/comp/card.html",
        "<article><a href=\"<wm-meta key='url' />\">"
        "<wm-meta key=\"title\" /></a></article>");

    write_file(site / "src/pages/index.html",
        "<wm-comp src=\"/base.html\" title=\"Home\">"
        "<wm-iter src=\"blog\" depth=\"2\" sort=\"-date\">"
        "<wm-comp src=\"/card.html\" />"
        "</wm-iter>"
        "</wm-comp>");
    write_file(site / "src/pages/blog/[each].html",
        "<wm-comp src=\"/base.html\" title=\"<wm-meta key='title' />\">"
        "<wm-md />"
        "</wm-comp>");
    write_file(site / "src/pages/blog/[list].html",
        "<wm-comp src=\"/base.html\" title=\"Blog\">"
        "<wm-iter ignore=\"draft-*.md\">"
        "<wm-comp src=\"/card.html\" />"
        "</wm-iter>"
        "</wm-comp>");
    write_file(site / "src/pages/blog/p1.md",
        "---\ntitle: First\ndesc: Post Summary\ndate: 2026-01-01\n---\nHello "
        "**1**\n");
    write_file(site / "src/pages/blog/draft-p2.md",
        "---\ntitle: Draft\ndate: 2026-01-02\n---\nSecret\n");
    write_file(site / "src/pages/blog/sub/[each].html", "<wm-md />");
    write_file(site / "src/pages/blog/sub/deep.md",
        "---\ntitle: Deep\ndate: 2026-01-03\n---\nDeep body\n");

    write_file(site / "src/pages/sources[pre].txt",
        "<wm-iter src=\".\" depth=\"0\" accept=\"*\"><wm-meta key=\"url\" "
        "/>\n</wm-iter>");
    write_file(site / "src/pages/sitemap[post].xml",
        "<urlset><wm-iter src=\".\" depth=\"0\" accept=\"*.html\">"
        "<loc>https://example.com<wm-meta key=\"url\" /></loc>"
        "</wm-iter></urlset>");
    write_file(site / "src/pages/blog/rss[post].xml",
        "<rss><wm-iter src=\".\" depth=\"1\" accept=\"*.html\" "
        "ignore=\"index.html\">"
        "<item><title><wm-meta key=\"title\" /></title>"
        "<desc><wm-meta key=\"desc\" default=\"\" /></desc></item>"
        "</wm-iter></rss>");

    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;

    const auto stats = wm::build_site(opts);
    REQUIRE(stats.has_value());
    CHECK(stats->static_files == 1);
    CHECK(stats->components == 2);
    CHECK(stats->pre_pages == 1);
    CHECK(stats->regular_pages == 1);
    CHECK(stats->each_pages == 3);
    CHECK(stats->list_pages == 1);
    CHECK(stats->post_pages == 2);

    CHECK(read_all(out / "static/css/main.css") == "body{}");

    const std::string home = read_all(out / "index.html");
    const auto pos_deep    = home.find("/blog/sub/deep/");
    const auto pos_draft   = home.find("/blog/draft-p2/");
    const auto pos_p1      = home.find("/blog/p1/");
    REQUIRE(pos_deep != std::string::npos);
    REQUIRE(pos_draft != std::string::npos);
    REQUIRE(pos_p1 != std::string::npos);
    CHECK(pos_deep < pos_draft);
    CHECK(pos_draft < pos_p1);

    const std::string blog_list = read_all(out / "blog/index.html");
    CHECK(blog_list.find("/blog/p1/") != std::string::npos);
    CHECK(blog_list.find("/blog/draft-p2/") == std::string::npos);
    CHECK(blog_list.find("/blog/sub/deep/") == std::string::npos);

    const std::string pre_txt = read_all(out / "sources.txt");
    CHECK(pre_txt.find("\n") != std::string::npos);
    CHECK(pre_txt.find("/blog/p1/") != std::string::npos);
    CHECK(pre_txt.find("/static/css/main.css") == std::string::npos);

    const std::string sitemap = read_all(out / "sitemap.xml");
    CHECK(sitemap.find("https://example.com/blog/") != std::string::npos);
    CHECK(sitemap.find("https://example.com/blog/p1/") != std::string::npos);
    CHECK(sitemap.find("sitemap.xml") == std::string::npos);

    const std::string rss = read_all(out / "blog/rss.xml");
    CHECK(rss.find("<title>First</title>") != std::string::npos);
    CHECK(rss.find("<desc>Post Summary</desc>") != std::string::npos);

    write_file(site / "src/pages/index[post].html", "<h1>Dup</h1>");
    CHECK_FALSE(wm::build_site(opts).has_value());
}

TEST_CASE("missing substitutions emit warnings without failing the build")
{
    const TempDir root("wmake_test_warnings");
    const auto site = root.path / "site";
    const auto out  = root.path / "out";

    unset_test_env("WM_TEST_UNSET_VAR");

    write_file(site / "src/comp/box.html",
        "<p><wm-meta key=\"missing_prop\" /></p>"
        "<p><wm-meta key=\"has_default\" default=\"ok\" /></p>");
    write_file(site / "src/pages/index.html",
        "<wm-comp src=\"/box.html\" />"
        "<span><wm-getenv key=\"WM_TEST_UNSET_VAR\" /></span>");
    write_file(site / "src/pages/blog/[each].html",
        "<h1><wm-meta key=\"title\" /></h1>"
        "<p><wm-meta key=\"missing_frontmatter\" /></p>");
    write_file(site / "src/pages/blog/p.md", "---\ntitle: Post\n---\nHi\n");

    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;

    const auto stats = wm::build_site(opts);
    REQUIRE(stats.has_value());
    CHECK(stats->warnings.size() == 3);
    CHECK(read_all(out / "index.html") == "<p></p><p>ok</p><span></span>");
    CHECK(read_all(out / "blog/p/index.html") == "<h1>Post</h1><p></p>");

    write_file(site / "src/pages/broken.html",
        "<p><wm-meta key=\"before_err\" /></p>"
        "<wm-comp src=\"/does-not-exist.html\" />");

    const auto failed = wm::build_site(opts);
    REQUIRE_FALSE(failed.has_value());
    CHECK(failed.error().message.find("Component not found")
        != std::string::npos);
    CHECK(failed.error().warnings.size() == 4);
}

TEST_CASE("heading anchors, wm-toc, reading_time, drafts, prev/next, "
          "pagination, and tags")
{
    const TempDir root("wmake_test_blog_features");
    const auto site = root.path / "site";
    const auto out  = root.path / "out";

    write_file(site / "src/pages/blog/[each].html",
        "<h1><wm-meta key=\"title\" /></h1>"
        "<span class=\"rt\"><wm-meta key=\"reading_time\" /> (<wm-meta "
        "key=\"word_count\" />)</span>"
        "<div class=\"tags\"><wm-iter type=\"tags\">"
        "<a href=\"<wm-meta key='tag_url' />\">#<wm-meta key=\"tag\" /></a>"
        "</wm-iter></div>"
        "<wm-toc min=\"2\" max=\"3\" />"
        "<main><wm-md /></main>"
        "<wm-if cond=\"exist\" type=\"page\" key=\"prev_url\">"
        "<a class=\"prev\" href=\"<wm-meta key='prev_url' />\"><wm-meta "
        "key=\"prev_title\" /></a>"
        "</wm-if>"
        "<wm-if cond=\"exist\" type=\"page\" key=\"next_url\">"
        "<a class=\"next\" href=\"<wm-meta key='next_url' />\"><wm-meta "
        "key=\"next_title\" /></a>"
        "</wm-if>");

    write_file(site / "src/pages/blog/[list].html",
        "<p><wm-meta key=\"page_num\" />/<wm-meta key=\"page_count\" /></p>"
        "<ul><wm-iter sort=\"-date\" paginate=\"2\">"
        "<li><wm-meta key=\"slug\" /></li>"
        "</wm-iter></ul>"
        "<wm-if cond=\"exist\" type=\"page\" key=\"prev_page_url\">"
        "<a rel=\"prev\" href=\"<wm-meta key='prev_page_url' />\">prev</a>"
        "</wm-if>"
        "<wm-if cond=\"exist\" type=\"page\" key=\"next_page_url\">"
        "<a rel=\"next\" href=\"<wm-meta key='next_page_url' />\">next</a>"
        "</wm-if>");

    write_file(site / "src/pages/tags/index.html",
        "<ul><wm-iter type=\"tags\" scope=\"site\" sort=\"-tag_count\">"
        "<li><a href=\"<wm-meta key='tag_url' />\"><wm-meta key=\"tag\" "
        "/>:<wm-meta key=\"tag_count\" /></a></li>"
        "</wm-iter></ul>");

    write_file(site / "src/pages/tags/[tag].html",
        "<h1>#<wm-meta key=\"tag\" /> (<wm-meta key=\"tag_count\" />)</h1>"
        "<ul><wm-iter src=\"/\" depth=\"0\" sort=\"-date\">"
        "<li><wm-meta key=\"slug\" /></li>"
        "</wm-iter></ul>");

    write_file(site / "src/pages/sitemap[post].xml",
        "<urls><wm-iter src=\".\" depth=\"0\" accept=\"*.html\">"
        "<u href=\"<wm-meta key='url' />\" />"
        "</wm-iter></urls>");

    write_file(site / "src/pages/blog/p1.md",
        "---\ntitle: One\ndate: 2026-01-01\ntags: cpp, web\n---\n"
        "# H1\n## Intro\n### Sub\n## Intro\n#### Deep\n");
    write_file(site / "src/pages/blog/p2.md",
        "---\ntitle: Two\ndate: 2026-01-02\ntags: cpp\n---\nB\n");
    write_file(site / "src/pages/blog/p3.md",
        "---\ntitle: Three\ndate: 2026-01-03\ntags: web\n---\nC\n");
    write_file(site / "src/pages/blog/wip.md",
        "---\ntitle: Secret\ndate: 2026-01-04\ndraft: true\ntags: "
        "secret\n---\nD\n");

    wm::BuildOptions opts;
    opts.input_dir      = site;
    opts.output_dir     = out;
    opts.include_drafts = false;

    const auto prod = wm::build_site(opts);
    REQUIRE(prod.has_value());
    CHECK(prod->each_pages == 3);
    CHECK(prod->list_pages == 2);
    CHECK(prod->tag_pages == 2);
    CHECK_FALSE(std::filesystem::exists(out / "blog/wip/index.html"));
    CHECK_FALSE(std::filesystem::exists(out / "tags/secret/index.html"));

    const std::string p1_html = read_all(out / "blog/p1/index.html");
    CHECK(p1_html.find("1 min read (5)") != std::string::npos);
    CHECK(p1_html.find("<a href=\"/tags/cpp/\">#cpp</a>") != std::string::npos);
    CHECK(p1_html.find("<a href=\"/tags/web/\">#web</a>") != std::string::npos);
    CHECK(p1_html.find("<h1 id=\"h1\">H1</h1>") != std::string::npos);
    CHECK(p1_html.find("<h2 id=\"intro\">Intro</h2>") != std::string::npos);
    CHECK(p1_html.find("<h2 id=\"intro-2\">Intro</h2>") != std::string::npos);
    CHECK(p1_html.find("href=\"#intro\"") != std::string::npos);
    CHECK(p1_html.find("href=\"#intro-2\"") != std::string::npos);
    CHECK(p1_html.find("href=\"#sub\"") != std::string::npos);
    CHECK(p1_html.find("href=\"#h1\"") == std::string::npos);
    CHECK(p1_html.find("href=\"#deep\"") == std::string::npos);

    const std::string p2_html = read_all(out / "blog/p2/index.html");
    CHECK(p2_html.find("href=\"/blog/p1/\"") != std::string::npos);
    CHECK(p2_html.find("href=\"/blog/p3/\"") != std::string::npos);

    const std::string page1 = read_all(out / "blog/index.html");
    CHECK(page1.find("<p>1/2</p>") != std::string::npos);
    CHECK(page1.find("<li>p3</li>") != std::string::npos);
    CHECK(page1.find("<li>p2</li>") != std::string::npos);
    CHECK(page1.find("<li>p1</li>") == std::string::npos);
    CHECK(page1.find("href=\"/blog/2/\"") != std::string::npos);

    const std::string page2 = read_all(out / "blog/2/index.html");
    CHECK(page2.find("<p>2/2</p>") != std::string::npos);
    CHECK(page2.find("<li>p1</li>") != std::string::npos);
    CHECK(page2.find("href=\"/blog/\"") != std::string::npos);

    const std::string tags_index = read_all(out / "tags/index.html");
    CHECK(tags_index.find("cpp:2") != std::string::npos);
    CHECK(tags_index.find("web:2") != std::string::npos);

    const std::string tag_cpp = read_all(out / "tags/cpp/index.html");
    CHECK(tag_cpp.find("#cpp (2)") != std::string::npos);
    CHECK(tag_cpp.find("<li>p2</li>") != std::string::npos);
    CHECK(tag_cpp.find("<li>p1</li>") != std::string::npos);
    CHECK(tag_cpp.find("<li>p3</li>") == std::string::npos);

    const std::string sitemap = read_all(out / "sitemap.xml");
    CHECK(sitemap.find("href=\"/blog/2/\"") != std::string::npos);
    CHECK(sitemap.find("href=\"/tags/cpp/\"") != std::string::npos);

    opts.include_drafts = true;
    const auto dev      = wm::build_site(opts);
    REQUIRE(dev.has_value());
    CHECK(dev->each_pages == 4);
    CHECK(std::filesystem::exists(out / "blog/wip/index.html"));
    CHECK(std::filesystem::exists(out / "tags/secret/index.html"));
}

TEST_CASE(
    "build_site prunes stale outputs and runs npm hooks from package.json")
{
    const TempDir root("wmake_test_prune_npm");
    const auto site = root.path / "site";
    const auto out  = root.path / "out";

    write_file(site / "src/pages/index.html", "<h1>Home</h1>");
    write_file(site / "src/pages/old.html", "<h1>Old</h1>");
    write_file(site / "static/keep.txt", "keep");

    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;

    REQUIRE(wm::build_site(opts).has_value());
    CHECK(std::filesystem::exists(out / "old/index.html"));

    std::filesystem::remove(site / "src/pages/old.html");
    write_file(out / "external/keep.txt", "untouched");

    const auto second = wm::build_site(opts);
    REQUIRE(second.has_value());
    CHECK(second->pruned_files == 1);
    CHECK_FALSE(std::filesystem::exists(out / "old"));
    CHECK(read_all(out / "external/keep.txt") == "untouched");

    write_file(site / "package.json",
        R"({
  "name": "hook-test",
  "version": "0.1.0",
  "scripts": {
    "wmake:pre": "node -e \"const fs=require('fs');fs.mkdirSync('static',{recursive:true});fs.writeFileSync('static/from-pre.txt','pre')\"",
    "wmake:post": "node -e \"const fs=require('fs'),p=require('path');fs.writeFileSync(p.join(process.env.WMAKE_OUT,'from-post.txt'),'post')\""
  }
})");

    const auto third = wm::build_site(opts);
    REQUIRE(third.has_value());
    CHECK(read_all(out / "static/from-pre.txt") == "pre");
    CHECK(read_all(out / "from-post.txt") == "post");

    opts.run_npm      = false;
    const auto fourth = wm::build_site(opts);
    REQUIRE(fourth.has_value());
    CHECK(read_all(out / "from-post.txt") == "post");

    SUBCASE("rejects unsafe output directories")
    {
        wm::BuildOptions bad_opts;
        bad_opts.input_dir = site;
        bad_opts.run_npm   = false;

        bad_opts.output_dir = root.path;
        CHECK_FALSE(wm::build_site(bad_opts).has_value());

        bad_opts.output_dir = site / "src";
        CHECK_FALSE(wm::build_site(bad_opts).has_value());

        bad_opts.output_dir = site / "static";
        CHECK_FALSE(wm::build_site(bad_opts).has_value());

        const auto git_out = root.path / "other_repo";
        write_file(git_out / ".git/HEAD", "ref: refs/heads/main\n");
        bad_opts.output_dir = git_out;
        CHECK_FALSE(wm::build_site(bad_opts).has_value());
    }
}

TEST_CASE("init_project scaffolds and builds all embedded templates cleanly")
{
    const TempDir root("wmake_test_init");

    for (const wm::TemplateEntry& entry : wm::embedded_templates()) {
        const auto dir = root.path / std::string(entry.name);
        wm::InitOptions init_opts;
        init_opts.target_dir = dir;
        init_opts.site_title = "Site " + std::string(entry.name);
        init_opts.base_url   = "https://example.test/";
        init_opts.tmpl       = std::string(entry.name);

        const auto init_res = wm::init_project(init_opts);
        REQUIRE(init_res.has_value());
        CHECK(init_res->files_created == entry.files.size());
        CHECK_FALSE(wm::init_project(init_opts).has_value());

        init_opts.force = true;
        CHECK(wm::init_project(init_opts).has_value());

        wm::BuildOptions build_opts;
        build_opts.input_dir  = dir;
        build_opts.output_dir = dir / "out";
        build_opts.run_npm    = false;

        const auto build_res = wm::build_site(build_opts);
        REQUIRE(build_res.has_value());
        CHECK(build_res->warnings.empty());
        CHECK(read_all(dir / "out/index.html")
                  .find("<title>Site " + std::string(entry.name) + "</title>")
            != std::string::npos);

        if (entry.name == "blog" || entry.name == "full") {
            CHECK(read_all(dir / "out/sitemap.xml")
                      .find("https://example.test/blog/hello-world/")
                != std::string::npos);
            CHECK(
                read_all(dir / "out/rss.xml").find("<title>Hello World</title>")
                != std::string::npos);
            CHECK(read_all(dir / "out/blog/user-guide/index.html")
                      .find("class=\"wm-toc\"")
                != std::string::npos);
            CHECK(read_all(dir / "out/blog/user-guide/index.html")
                      .find("min read")
                != std::string::npos);
            CHECK(read_all(dir / "out/tags/guide/index.html")
                      .find("Complete Guide to wmake")
                != std::string::npos);
            CHECK(read_all(dir / "out/tags/index.html").find("/tags/guide/")
                != std::string::npos);
        }
    }
}

TEST_CASE("wm-fetch injects local files, HTTP URLs, and fallbacks")
{
    const TempDir root("wmake_test_fetch");
    write_file(root.path / "data/robots.txt", "User-agent: *\nAllow: /\n");
    write_file(root.path / "data/raw.txt", "<a & b>");

    httplib::Server srv;
    srv.Get("/remote.txt", [](const httplib::Request&, httplib::Response& res) {
        res.set_content("from-http", "text/plain");
    });
    const int port = srv.bind_to_any_port("127.0.0.1");
    REQUIRE(port > 0);
    std::jthread srv_thread([&] { srv.listen_after_bind(); });

    const std::vector<wm::MarkdownDoc> docs;
    const wm::ComponentMap comps;
    const wm::RenderContext ctx { docs, comps, ".", nullptr, nullptr,
        wm::ESCAPE_HTML, "src/pages/index.html", root.path };

    const auto local
        = wm::render_html_template("<wm-fetch src=\"data/robots.txt\" />", ctx);
    REQUIRE(local.has_value());
    CHECK(*local == "User-agent: *\nAllow: /\n");

    const auto escaped = wm::render_html_template(
        "<wm-fetch src=\"data/raw.txt\" escape=\"true\" />", ctx);
    REQUIRE(escaped.has_value());
    CHECK(*escaped == "&lt;a &amp; b&gt;");

    const auto http
        = wm::render_html_template("<wm-fetch src=\"http://127.0.0.1:"
                + std::to_string(port) + "/remote.txt\" />",
            ctx);
    REQUIRE(http.has_value());
    CHECK(*http == "from-http");

    const auto fallback = wm::render_html_template(
        "<wm-fetch src=\"data/missing.txt\" default=\"fallback\" />", ctx);
    REQUIRE(fallback.has_value());
    CHECK(*fallback == "fallback");

    const auto failed = wm::render_html_template(
        "\n<wm-fetch src=\"data/missing.txt\" />", ctx);
    REQUIRE_FALSE(failed.has_value());
    CHECK(
        failed.error().find("src/pages/index.html:2:1:") != std::string::npos);

    write_file(root.path / "secret.txt", "top-secret");
    const auto site_dir = root.path / "site";
    std::filesystem::create_directories(site_dir);
    const wm::RenderContext site_ctx { docs, comps, ".", nullptr, nullptr,
        wm::ESCAPE_HTML, "src/pages/index.html", site_dir };

    const auto traversal = wm::render_html_template(
        "<wm-fetch src=\"../secret.txt\" default=\"nope\" />", site_ctx);
    REQUIRE_FALSE(traversal.has_value());
    CHECK(traversal.error().find("escapes the site root") != std::string::npos);

    srv.stop();
    srv_thread.join();
}

TEST_CASE("serve_site serves pages, overlays errors, and rebuilds on edit")
{
    const TempDir root("wmake_test_serve");
    const auto site = root.path / "site";
    const auto out  = root.path / "out";

    write_file(site / "static/app.css", "body{color:black}");
    write_file(
        site / "src/pages/index.html", "<html><body><h1>V1</h1></body></html>");
    write_file(site / "src/pages/blog/[each].html",
        "<html><body><wm-md /></body></html>");
    write_file(
        site / "src/pages/blog/post.md", "---\ntitle: P\n---\nInitial\n");

    std::mutex ready_mu;
    std::condition_variable ready_cv;
    int bound_port = 0;

    wm::ServeOptions opts;
    opts.build.input_dir  = site;
    opts.build.output_dir = out;
    opts.host             = "127.0.0.1";
    opts.port             = 0;
    opts.poll_ms          = 50;
    opts.live_reload      = true;
    opts.quiet            = true;
    opts.on_listening     = [&](int port) {
        {
            std::scoped_lock lock(ready_mu);
            bound_port = port;
        }
        ready_cv.notify_all();
    };

    std::stop_source stop_src;
    std::expected<void, std::string> serve_result;
    std::jthread server_thread(
        [&] { serve_result = wm::serve_site(opts, stop_src.get_token()); });

    {
        std::unique_lock lock(ready_mu);
        REQUIRE(ready_cv.wait_for(
            lock, std::chrono::seconds(5), [&] { return bound_port > 0; }));
    }

    httplib::Client cli("127.0.0.1", bound_port);
    cli.set_connection_timeout(2, 0);
    cli.set_read_timeout(2, 0);

    auto r1 = cli.Get("/");
    REQUIRE(r1);
    CHECK(r1->status == 200);
    CHECK(r1->body.find("<h1>V1</h1>") != std::string::npos);
    CHECK(r1->body.find("/__wm_reload") != std::string::npos);
    CHECK(
        read_all(out / "index.html").find("/__wm_reload") == std::string::npos);

    auto r_css = cli.Get("/static/app.css");
    REQUIRE(r_css);
    CHECK(r_css->status == 200);
    CHECK(r_css->body == "body{color:black}");

    auto r_404 = cli.Get("/missing.html");
    REQUIRE(r_404);
    CHECK(r_404->status == 404);

    write_file(
        site / "src/pages/blog/post.md", "---\ntitle: P\n---\nUpdated!\n");

    CHECK(poll_until([&] {
        auto rp = cli.Get("/blog/post/");
        return rp && rp->status == 200
            && rp->body.find("Updated!") != std::string::npos;
    }));

    write_file(site / "src/pages/index.html",
        "<html><body><wm-meta key=\"missing_warn\" />"
        "<wm-comp src=\"/missing.html\" /></body></html>");

    CHECK(poll_until([&] {
        auto r_err = cli.Get("/");
        return r_err && r_err->status == 200
            && r_err->body.find("<h1>V1</h1>") != std::string::npos
            && r_err->body.find("Component not found") != std::string::npos
            && r_err->body.find("missing_warn") != std::string::npos;
    }));

    stop_src.request_stop();
    server_thread.join();
    CHECK(serve_result.has_value());
}

TEST_CASE("natural_compare, parse_dotenv, and frontmatter line offset")
{
    static_assert(wm::natural_compare("00", "02") < 0);
    static_assert(wm::natural_compare("02", "9") < 0);
    static_assert(wm::natural_compare("9", "10") < 0);
    static_assert(wm::natural_compare("v1.9", "v1.10") < 0);
    static_assert(wm::natural_compare("2026-01-02", "2026-01-15") < 0);
    static_assert(wm::natural_compare("02", "2") < 0);
    static_assert(wm::natural_compare("same", "same") == 0);

    const auto fm = wm::parse_frontmatter("---\n"
                                          "title: License\n"
                                          "slug: license\n"
                                          "---\n"
                                          "<h1>Hi</h1>\n");
    CHECK(fm.body_line_offset == 4);
    CHECK(fm.meta.at("title") == "License");

    const auto env = wm::parse_dotenv("# comment\n"
                                      "SITE_URL=https://imza.run # trailing\n"
                                      "export TITLE=\"My \\\"Site\\\"\"\n"
                                      "RAW='a # b'\n"
                                      "EMPTY=\n");
    CHECK(env.at("SITE_URL") == "https://imza.run");
    CHECK(env.at("TITLE") == "My \"Site\"");
    CHECK(env.at("RAW") == "a # b");
    CHECK(env.at("EMPTY").empty());
}

TEST_CASE("natural sort, missing sort key warning, and loop metadata")
{
    const std::vector<wm::MarkdownDoc> docs {
        make_doc("docs/c.md", { { "title", "Ten" }, { "order", "10" } }),
        make_doc("docs/a.md", { { "title", "Nine" }, { "order", "9" } }),
        make_doc("docs/d.md", { { "title", "NoOrder" } }),
        make_doc("docs/b.md", { { "title", "Two" }, { "order", "02" } }),
        make_doc("docs/e.md", { { "title", "Zero" }, { "order", "00" } }),
    };
    const wm::ComponentMap comps;
    std::vector<std::string> warnings;
    const wm::RenderContext ctx { docs, comps, "docs", nullptr, &warnings,
        wm::ESCAPE_HTML, "src/pages/docs/index.html" };

    const auto res = wm::render_html_template(
        "<wm-iter sort=\"order\">"
        "[<wm-meta key=\"index\" />/<wm-meta key=\"index1\" />/"
        "<wm-meta key=\"count\" />:"
        "<wm-if cond=\"eq\" key=\"first\" value=\"true\">F</wm-if>"
        "<wm-if cond=\"eq\" key=\"last\" value=\"true\">L</wm-if>:"
        "<wm-meta key=\"title\" />]"
        "</wm-iter>",
        ctx);
    REQUIRE(res.has_value());
    CHECK(*res
        == "[0/1/5:F:Zero][1/2/5::Two][2/3/5::Nine][3/4/5::Ten]"
           "[4/5/5:L:NoOrder]");
    REQUIRE(warnings.size() == 1);
    CHECK(warnings[0].find("sort key 'order' is missing on 1/5 matched items")
        != std::string::npos);

    warnings.clear();
    const auto missing_all = wm::render_html_template(
        "<wm-iter sort=\"date\"><wm-meta key=\"title\" />,</wm-iter>", ctx);
    REQUIRE(missing_all.has_value());
    REQUIRE(warnings.size() == 1);
    CHECK(warnings[0].find("sort key 'date' is missing on 5/5 matched items")
        != std::string::npos);
}

TEST_CASE("wm-if default type, slot checks, comparisons, nested attrs, and "
          "quote collision errors")
{
    const std::vector<wm::MarkdownDoc> docs {
        make_doc("docs/a.md",
            { { "title", "Alpha" }, { "order", "10" }, { "score", "-2" } }),
        make_doc("docs/b.md",
            { { "title", "Beta" }, { "order", "2" }, { "score", "-10" } }),
    };
    const wm::ComponentMap comps {
        { "box.html",
            "<div class=\"<wm-meta key='cls' />\">"
            "<wm-if cond=\"exist\" type=\"slot\" key=\"head\">"
            "<header><wm-comp-body name=\"head\" /></header>"
            "</wm-if>"
            "<wm-if cond=\"exist\" type=\"slot\">"
            "<main><wm-comp-body /></main>"
            "<wm-else><main>empty</main></wm-else>"
            "</wm-if></div>" },
        { "badge.html", "<span><wm-meta key=\"label\" /></span>" },
    };

    const wm::RenderContext ctx { docs, comps, "docs", &docs[0], nullptr,
        wm::ESCAPE_HTML, "src/pages/docs/index.html" };

    // Default type on <wm-if> (comp -> page) + numeric/natural gt/lt
    const auto cond_res = wm::render_html_template(
        "<wm-if cond=\"exist\" key=\"title\">T</wm-if>"
        "<wm-if cond=\"gt\" key=\"order\" value=\"9\">GT</wm-if>"
        "<wm-if cond=\"gt\" key=\"score\" value=\"-5\">NEG_GT</wm-if>"
        "<wm-if cond=\"lte\" key=\"order\" value=\"10\">LTE</wm-if>",
        ctx);
    REQUIRE(cond_res.has_value());
    CHECK(*cond_res == "TGTNEG_GTLTE");

    // Slot checks (default + named) and nested <wm-if> inside <wm-comp> prop
    const auto slot_res = wm::render_html_template(
        "<wm-comp src=\"/box.html\" cls=\"card <wm-if cond='gt' key='order' "
        "value='5'>hi</wm-if>\">"
        "<wm-slot name=\"head\">Top</wm-slot>"
        "Body"
        "</wm-comp>"
        "<wm-comp src=\"/box.html\" cls=\"empty\">   </wm-comp>",
        ctx);
    REQUIRE(slot_res.has_value());
    CHECK(*slot_res
        == "<div class=\"card hi\"><header>Top</header><main>Body</main></div>"
           "<div class=\"empty\"><main>empty</main></div>");

    // Deep nesting inside component attribute: iter > if > meta
    const auto deep_attr = wm::render_html_template(
        "<wm-comp src=\"/badge.html\" label=\""
        "<wm-iter sort='order'>"
        "<wm-if cond='eq' key='first' value='true'>*</wm-if>"
        "<wm-meta key='title' />"
        "<wm-if cond='neq' key='last' value='true'>,</wm-if>"
        "</wm-iter>\" />",
        ctx);
    REQUIRE(deep_attr.has_value());
    CHECK(*deep_attr == "<span>*Beta,Alpha</span>");

    // Colliding quotes in attribute inside <wm-iter> gives clear diagnostic
    const auto bad_quotes = wm::render_html_template(
        "<wm-iter>\n"
        "  <div class=\"n<wm-if cond=\"eq\" key=\"first\" "
        "value=\"true\">a</wm-if>\"></div>\n"
        "</wm-iter>\n",
        ctx);
    REQUIRE_FALSE(bad_quotes.has_value());
    CHECK(bad_quotes.error().find("quote collision") != std::string::npos);
    CHECK(bad_quotes.error().find("src/pages/docs/index.html:2:")
        != std::string::npos);
}

TEST_CASE("wm-iter type=\"json\" iterates local files, nested arrays, and "
          "HTTP URLs")
{
    const TempDir root("wmake_test_json_iter");
    const auto site = root.path / "site";
    write_file(site / "data/releases.json",
        R"({
  "releases": [
    {
      "tag": "v1.2.0",
      "order": 2,
      "author": { "login": "alice" },
      "assets": [
        { "name": "linux.tar.gz" },
        { "name": "macos.tar.gz" }
      ]
    },
    {
      "tag": "v1.10.0",
      "order": 10,
      "author": { "login": "bob" },
      "assets": []
    }
  ]
})");
    write_file(site / "data/modes.json", R"(["fast", "safe"])");

    httplib::Server srv;
    srv.Get("/api.json", [](const httplib::Request&, httplib::Response& res) {
        res.set_content(R"([{"name":"r1"},{"name":"r2"}])", "application/json");
    });
    const int port = srv.bind_to_any_port("127.0.0.1");
    REQUIRE(port > 0);
    std::jthread srv_thread([&] { srv.listen_after_bind(); });

    const std::vector<wm::MarkdownDoc> docs;
    const wm::ComponentMap comps;
    const wm::RenderContext ctx { docs, comps, ".", nullptr, nullptr,
        wm::ESCAPE_HTML, "src/pages/index.html", site };

    const auto nested = wm::render_html_template(
        "<wm-iter type=\"json\" src=\"data/releases.json\" key=\"releases\" "
        "sort=\"-order\">"
        "<div class=\"<wm-if cond='eq' key='first' value='true'>top</wm-if>\">"
        "<wm-meta key=\"tag\" />(<wm-meta key=\"author.login\" />):"
        "<wm-if cond=\"exist\" key=\"assets\">"
        "<wm-iter type=\"json\" key=\"assets\">"
        "<wm-meta key=\"name\" />;"
        "</wm-iter>"
        "<wm-else>none</wm-else>"
        "</wm-if>"
        "</div>"
        "</wm-iter>",
        ctx);
    REQUIRE(nested.has_value());
    CHECK(*nested
        == "<div class=\"top\">v1.10.0(bob):none</div>"
           "<div class=\"\">v1.2.0(alice):linux.tar.gz;macos.tar.gz;</div>");

    const auto prim = wm::render_html_template(
        "<wm-iter type=\"json\" src=\"data/modes.json\">"
        "<wm-meta key=\"index1\" />:<wm-meta key=\"value\" />;"
        "</wm-iter>",
        ctx);
    REQUIRE(prim.has_value());
    CHECK(*prim == "1:fast;2:safe;");

    const auto remote = wm::render_html_template(
        "<wm-iter type=\"json\" src=\"http://127.0.0.1:" + std::to_string(port)
            + "/api.json\" limit=\"1\">"
              "<wm-meta key=\"name\" /></wm-iter>",
        ctx);
    REQUIRE(remote.has_value());
    CHECK(*remote == "r1");

    const auto escape_err = wm::render_html_template(
        "<wm-iter type=\"json\" src=\"../secret.json\"></wm-iter>", ctx);
    REQUIRE_FALSE(escape_err.has_value());
    CHECK(
        escape_err.error().find("escapes the site root") != std::string::npos);

    srv.stop();
    srv_thread.join();
}

TEST_CASE("html frontmatter, slug override, url rejection, decoupled [each], "
          "smart pager, and .env autoload")
{
    const TempDir root("wmake_test_zero_config");
    const auto site = root.path / "site";
    const auto out  = root.path / "out";

    write_file(site / ".env",
        "SITE_ORIGIN=https://imza.run\n"
        "OVERRIDE_ME=from_dotenv\n");

    write_file(site / "src/comp/layout.html",
        "<title><wm-meta key=\"title\" /></title>"
        "<link href=\"<wm-getenv key='SITE_ORIGIN' /><wm-meta key='url' />\">"
        "<main><wm-comp-body /></main>");

    write_file(site / "src/pages/license.html",
        "---\n"
        "title: License\n"
        "slug: legal-license\n"
        "---\n"
        "<wm-comp src=\"/layout.html\"><p><wm-meta key=\"title\" /> "
        "<wm-getenv key=\"OVERRIDE_ME\" /></p></wm-comp>");

    write_file(site / "src/pages/docs/[each].html",
        "---\n"
        "src: content/docs\n"
        "---\n"
        "<h1><wm-meta key=\"title\" /></h1>"
        "<wm-if cond=\"exist\" key=\"prev_url\">"
        "<a class=\"prev\" href=\"<wm-meta key='prev_url' />\">"
        "<wm-meta key=\"prev_title\" /></a></wm-if>"
        "<wm-if cond=\"exist\" key=\"next_url\">"
        "<a class=\"next\" href=\"<wm-meta key='next_url' />\">"
        "<wm-meta key=\"next_title\" /></a></wm-if>"
        "<wm-md />");

    write_file(site / "content/docs/01_Installation.md",
        "---\n"
        "title: Installation\n"
        "slug: installation\n"
        "order: 2\n"
        "---\n"
        "Install steps.\n");
    write_file(site / "content/docs/02_Intro.md",
        "---\n"
        "title: Intro\n"
        "slug: intro\n"
        "order: 1\n"
        "---\n"
        "Welcome.\n");
    write_file(site / "content/docs/10_Advanced.md",
        "---\n"
        "title: Advanced\n"
        "slug: advanced\n"
        "order: 10\n"
        "---\n"
        "Deep dive.\n");

    write_file(site / "src/pages/sitemap[post].xml",
        "<wm-iter src=\"/\" depth=\"0\" accept=\"*.html\">"
        "[<wm-meta key=\"title\" default=\"\" />|<wm-meta key=\"url\" />]"
        "</wm-iter>");

    // Verify OS env overrides .env while .env supplies SITE_ORIGIN
    set_test_env("OVERRIDE_ME", "from_os");
    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;
    opts.run_npm    = false;

    const auto stats = wm::build_site(opts);
    unset_test_env("OVERRIDE_ME");
    REQUIRE(stats.has_value());

    // .html frontmatter + slug: drove URL and stripped ---
    REQUIRE(std::filesystem::exists(out / "legal-license/index.html"));
    CHECK_FALSE(std::filesystem::exists(out / "license/index.html"));
    const std::string lic = read_all(out / "legal-license/index.html");
    CHECK(lic.find("---") == std::string::npos);
    CHECK(lic.find("<title>License</title>") != std::string::npos);
    CHECK(lic.find("https://imza.run/legal-license/") != std::string::npos);
    CHECK(lic.find("from_os") != std::string::npos);

    // Decoupled content/docs + slug: override + smart order pager (1 -> 2 ->
    // 10)
    REQUIRE(std::filesystem::exists(out / "docs/intro/index.html"));
    REQUIRE(std::filesystem::exists(out / "docs/installation/index.html"));
    REQUIRE(std::filesystem::exists(out / "docs/advanced/index.html"));
    CHECK_FALSE(
        std::filesystem::exists(out / "docs/01_Installation/index.html"));

    const std::string install_html
        = read_all(out / "docs/installation/index.html");
    CHECK(install_html.find("href=\"/docs/intro/\"") != std::string::npos);
    CHECK(install_html.find("href=\"/docs/advanced/\"") != std::string::npos);

    // [post] sitemap sees titles from BOTH .html and decoupled .md pages
    const std::string sitemap = read_all(out / "sitemap.xml");
    CHECK(sitemap.find("[License|/legal-license/]") != std::string::npos);
    CHECK(sitemap.find("[Installation|/docs/installation/]")
        != std::string::npos);

    // [each].html pager_sort: -order reverses prev/next
    write_file(site / "src/pages/docs/[each].html",
        "---\n"
        "src: content/docs\n"
        "pager_sort: -order\n"
        "---\n"
        "<wm-if cond=\"exist\" key=\"prev_url\">"
        "P=<wm-meta key=\"prev_url\" /></wm-if>"
        "<wm-if cond=\"exist\" key=\"next_url\">"
        "N=<wm-meta key=\"next_url\" /></wm-if>");
    const auto rev_stats = wm::build_site(opts);
    REQUIRE(rev_stats.has_value());
    CHECK(read_all(out / "docs/installation/index.html")
        == "P=/docs/advanced/N=/docs/intro/");

    // Frontmatter url: override must fail the build
    write_file(site / "content/docs/bad.md",
        "---\n"
        "title: Bad\n"
        "url: /custom/\n"
        "---\n"
        "Nope.\n");
    const auto url_err = wm::build_site(opts);
    REQUIRE_FALSE(url_err.has_value());
    CHECK(url_err.error().message.find("cannot be overridden")
        != std::string::npos);
    std::filesystem::remove(site / "content/docs/bad.md");

    // Frontmatter line offset keeps error line numbers exact in .html pages
    write_file(site / "src/pages/bad_line.html",
        "---\n"
        "title: LineCheck\n"
        "---\n"
        "<div>ok</div>\n"
        "<wm-bogus />\n");
    const auto line_err = wm::build_site(opts);
    REQUIRE_FALSE(line_err.has_value());
    CHECK(line_err.error().message.find("src/pages/bad_line.html:5:1:")
        != std::string::npos);
}

TEST_CASE("serve_site refreshes snapshot after rebuild and watches .env and "
          "decoupled content")
{
    const TempDir root("wmake_test_serve_snapshot");
    const auto site = root.path / "site";
    const auto out  = root.path / "out";

    write_file(site / ".env", "BANNER=V1\n");
    write_file(site / "src/pages/index.html",
        "<html><body><wm-getenv key=\"BANNER\" /></body></html>");
    write_file(site / "src/pages/docs/[each].html",
        "---\nsrc: content/docs\n---\n<html><body><wm-md /></body></html>");
    write_file(site / "content/docs/guide.md", "---\ntitle: G\n---\nDocV1\n");

    std::atomic<int> build_count { 0 };
    std::mutex ready_mu;
    std::condition_variable ready_cv;
    int bound_port = 0;

    wm::ServeOptions opts;
    opts.build.input_dir  = site;
    opts.build.output_dir = out;
    opts.build.run_npm    = false;
    opts.host             = "127.0.0.1";
    opts.port             = 0;
    opts.poll_ms          = 40;
    opts.live_reload      = false;
    opts.quiet            = true;
    opts.on_listening     = [&](int port) {
        {
            std::scoped_lock lock(ready_mu);
            bound_port = port;
        }
        ready_cv.notify_all();
    };
    opts.on_build_done = [&](const wm::ServeBuildReport&) {
        build_count.fetch_add(1, std::memory_order_relaxed);
    };

    std::stop_source stop_src;
    std::expected<void, std::string> serve_result;
    std::jthread server_thread(
        [&] { serve_result = wm::serve_site(opts, stop_src.get_token()); });

    {
        std::unique_lock lock(ready_mu);
        REQUIRE(ready_cv.wait_for(
            lock, std::chrono::seconds(5), [&] { return bound_port > 0; }));
    }

    httplib::Client cli("127.0.0.1", bound_port);
    cli.set_connection_timeout(2, 0);
    cli.set_read_timeout(2, 0);

    // Wait a couple poll intervals to verify no spurious rebuilds
    std::this_thread::sleep_for(std::chrono::milliseconds(140));
    CHECK(build_count.load(std::memory_order_relaxed) == 1);

    auto r1 = cli.Get("/");
    REQUIRE(r1);
    CHECK(r1->body.find("V1") != std::string::npos);

    // Edit .env -> triggers rebuild
    write_file(site / ".env", "BANNER=V2\n");
    CHECK(poll_until([&] {
        auto r = cli.Get("/");
        return r && r->status == 200 && r->body.find("V2") != std::string::npos;
    }));

    // Edit decoupled content/docs/guide.md -> triggers rebuild
    write_file(site / "content/docs/guide.md", "---\ntitle: G\n---\nDocV2\n");
    CHECK(poll_until([&] {
        auto r = cli.Get("/docs/guide/");
        return r && r->status == 200
            && r->body.find("DocV2") != std::string::npos;
    }));

    stop_src.request_stop();
    server_thread.join();
    CHECK(serve_result.has_value());
}
