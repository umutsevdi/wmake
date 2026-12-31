#include "wmake.h"

#include <doctest/doctest.h>
#include <httplib.h>

#include <algorithm>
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
            "<wm-iter types=\"split\" key=\"tags\">x</wm-iter>", ctx);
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

        const auto bad_group_sort = wm::render_html_template(
            "<wm-iter group=\"tags\" sort=\"-item_counts\">x</wm-iter>", ctx);
        REQUIRE_FALSE(bad_group_sort.has_value());
        CHECK(bad_group_sort.error().find("Did you mean '-item_count'?")
            != std::string::npos);

        const auto bad_split_sort = wm::render_html_template(
            "<wm-iter type=\"split\" key=\"tags\" sort=\"-values\">x</wm-iter>",
            ctx);
        REQUIRE_FALSE(bad_split_sort.has_value());
        CHECK(bad_split_sort.error().find("Did you mean '-value'?")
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

    SUBCASE("wm-iter type=split and group across untagged and tagged docs")
    {
        const std::vector<wm::MarkdownDoc> docs {
            make_doc("blog/a.md", { { "tags", "alpha, beta" } }),
            make_doc("blog/b.md"),
        };
        const wm::ComponentMap comps;
        const wm::RenderContext ctx { docs, comps, "blog", &docs[1] };

        const auto untagged_split = wm::render_html_template(
            "<wm-iter type=\"split\" key=\"tags\"><wm-meta key=\"value\" "
            "/></wm-iter>",
            ctx);
        REQUIRE(untagged_split.has_value());
        CHECK(untagged_split->empty());

        const auto site_grouped = wm::render_html_template(
            "<wm-iter src=\"/\" depth=\"0\" group=\"tags\">[<wm-meta "
            "key=\"value\" />]</wm-iter>",
            ctx);
        REQUIRE(site_grouped.has_value());
        CHECK(*site_grouped == "[alpha][beta]");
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
        "<div class=\"tags\"><wm-iter type=\"split\" key=\"tags\">"
        "<a href=\"/tags/<wm-meta key='slug' />/\">#<wm-meta key=\"value\" "
        "/></a>"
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
        "<ul><wm-iter src=\"/\" depth=\"0\" group=\"tags\" "
        "sort=\"-item_count\">"
        "<li><a href=\"/tags/<wm-meta key='slug' />/\"><wm-meta key=\"value\" "
        "/>:<wm-meta key=\"item_count\" /></a></li>"
        "<wm-emit slug=\"<wm-meta key='slug' />\">"
        "<h1>#<wm-meta key=\"value\" /> (<wm-meta key=\"item_count\" />)</h1>"
        "<ul><wm-iter src=\"/\" depth=\"0\" where=\"tags\" cond=\"contains\" "
        "value=\"<wm-meta key='value' />\" sort=\"-date\">"
        "<li><wm-meta key=\"slug\" /></li>"
        "</wm-iter></ul>"
        "</wm-emit>"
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
    CHECK(prod->emitted_pages == 2);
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

TEST_CASE("syntax highlighting supports baked languages and token classes")
{
    const auto langs = wm::syntax_supported_languages();
    REQUIRE_FALSE(langs.empty());
    CHECK(wm::syntax_language_supported("html"));

    for (const std::string_view lang : langs) {
        CAPTURE(lang);
        CHECK(wm::syntax_language_supported(lang));
        const auto res = wm::highlight_code_html("x = 1\n", lang);
        REQUIRE(res.has_value());
        if (res.has_value()) {
            CHECK(res->lang == lang);
        }
    }

    CHECK_FALSE(wm::syntax_language_supported("nonexistent_lang_xyz"));
    CHECK_FALSE(
        wm::highlight_code_html("hello", "nonexistent_lang_xyz").has_value());

    if (wm::syntax_language_supported("cpp")) {
        CHECK(wm::syntax_language_supported("C++"));
        const auto cpp_opt = wm::highlight_code_html(
            "// greet\nint main() { return printf(\"a < b & c\"), 42; }\n",
            "cpp");
        REQUIRE(cpp_opt.has_value());
        if (cpp_opt.has_value()) {
            const wm::HighlightResult& cpp = *cpp_opt;
            CHECK(cpp.lang == "cpp");
            CHECK(cpp.html.find("wm-hl-comment") != std::string::npos);
            CHECK(cpp.html.find("wm-hl-class") != std::string::npos);
            CHECK(cpp.html.find("wm-hl-function") != std::string::npos);
            CHECK(cpp.html.find("wm-hl-keyword") != std::string::npos);
            CHECK(cpp.html.find("wm-hl-string") != std::string::npos);
            CHECK(cpp.html.find("wm-hl-number") != std::string::npos);
            CHECK(cpp.html.find("a &lt; b &amp; c") != std::string::npos);
        }
    }

    if (wm::syntax_language_supported("javascript")) {
        CHECK(wm::syntax_language_supported("js title=\"app.js\""));
    }

    if (wm::syntax_language_supported("json")) {
        const auto json_opt = wm::highlight_code_html(
            "{\"title\": \"wmake\", \"count\": 3}\n", "json");
        REQUIRE(json_opt.has_value());
        if (json_opt.has_value()) {
            const wm::HighlightResult& json = *json_opt;
            CHECK(json.html.find(
                      "<span class=\"wm-hl-function\">&quot;title&quot;"
                      "</span>")
                != std::string::npos);
            CHECK(
                json.html.find("<span class=\"wm-hl-string\">&quot;wmake&quot;"
                               "</span>")
                != std::string::npos);
            CHECK(json.html.find("<span class=\"wm-hl-number\">3</span>")
                != std::string::npos);
        }
    }

    const std::string_view css = wm::syntax_default_stylesheet();
    CHECK(css.find("--wm-code-bg") != std::string_view::npos);
    CHECK(css.find("--wm-code-fg") != std::string_view::npos);
    CHECK(css.find("--wm-code-font") != std::string_view::npos);
    CHECK(css.find("--wm-color-keyword") != std::string_view::npos);
    CHECK(css.find("--wm-color-class") != std::string_view::npos);
    CHECK(css.find("--wm-color-function") != std::string_view::npos);
    CHECK(css.find("--wm-color-string") != std::string_view::npos);
    CHECK(css.find("--wm-color-number") != std::string_view::npos);
    CHECK(css.find("--wm-color-comment") != std::string_view::npos);
}

TEST_CASE(
    "markdown syntax highlighting hoists default stylesheet only on code pages")
{
    TempDir tmp("wmake_test_syntax_hoist");
    const auto site = tmp.path / "site";
    const auto out  = tmp.path / "out";

    write_file(site / "src/comp/base.html",
        "<!DOCTYPE html><html><head><title><wm-meta key=\"title\" "
        "default=\"Site\" /></title></head><body><wm-comp-body /></body>"
        "</html>\n");
    write_file(site / "src/pages/index.html",
        "<wm-comp src=\"/base.html\" title=\"Home\"><h1>Home</h1></wm-comp>\n");
    write_file(site / "src/pages/blog/[each].html",
        "<wm-comp src=\"/base.html\" title=\"<wm-meta key='title' />\">"
        "<article><wm-md /></article></wm-comp>\n");
    write_file(site / "src/pages/blog/with-code.md",
        "---\ntitle: Code Post\n---\n\n"
        "```cpp\nint main() { return 0; }\n```\n\n"
        "```text\nplain block\n```\n");
    write_file(site / "src/pages/blog/no-code.md",
        "---\ntitle: Prose Post\n---\n\nJust plain text.\n");

    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;
    opts.run_npm    = false;

    const auto built = wm::build_site(opts);
    REQUIRE(built.has_value());

    const std::string with_code = read_all(out / "blog/with-code/index.html");
    const std::size_t style_pos = with_code.find("<style data-wm-syntax>");
    const std::size_t head_pos  = with_code.find("</head>");
    REQUIRE(style_pos != std::string::npos);
    REQUIRE(head_pos != std::string::npos);
    CHECK(style_pos < head_pos);
    CHECK(with_code.find("<pre class=\"wm-code\" data-lang=\"cpp\">"
                         "<code class=\"language-cpp\">")
        != std::string::npos);
    CHECK(with_code.find("wm-hl-keyword") != std::string::npos);
    CHECK(with_code.find("<pre><code class=\"language-text\">plain block\n"
                         "</code></pre>")
        != std::string::npos);

    const std::string no_code = read_all(out / "blog/no-code/index.html");
    CHECK(no_code.find("<style data-wm-syntax>") == std::string::npos);

    const std::string home = read_all(out / "index.html");
    CHECK(home.find("<style data-wm-syntax>") == std::string::npos);
}

TEST_CASE("scope_css rewrites selectors, pseudo-elements, :global, and "
          "@keyframes")
{
    const std::string scoped = wm::scope_css(
        ".card h2, .card > p + span { color: red; }\n"
        "a.btn:hover::before { content: ''; }\n"
        ":root[data-theme=\"dark\"] .card { background: #111; }\n"
        "html, body { margin: 0; }\n"
        ".prose :global(h2) { margin-top: 2rem; }\n"
        ":global(.dark) .card { border-color: #333; }\n"
        "@media (min-width: 768px) { .card { padding: 2rem; } }\n"
        "@keyframes fade { from { opacity: 0; } to { opacity: 1; } }\n"
        ".card { animation: fade 0.2s ease; }\n",
        "abc123");

    CHECK(scoped.find(".card[data-wm-abc123] h2[data-wm-abc123]")
        != std::string::npos);
    CHECK(scoped.find(".card[data-wm-abc123] > p[data-wm-abc123] + "
                      "span[data-wm-abc123]")
        != std::string::npos);
    CHECK(scoped.find("a.btn[data-wm-abc123]:hover::before")
        != std::string::npos);
    CHECK(scoped.find(":root[data-theme=\"dark\"] .card[data-wm-abc123]")
        != std::string::npos);
    CHECK(scoped.find("html, body { margin: 0; }") != std::string::npos);
    CHECK(scoped.find(".prose[data-wm-abc123] h2 { margin-top: 2rem; }")
        != std::string::npos);
    CHECK(scoped.find(".dark .card[data-wm-abc123] { border-color: #333; }")
        != std::string::npos);
    CHECK(scoped.find("@media (min-width: 768px) { .card[data-wm-abc123] { "
                      "padding: 2rem; } }")
        != std::string::npos);
    CHECK(scoped.find("@keyframes fade-abc123") != std::string::npos);
    CHECK(
        scoped.find("animation: fade-abc123 0.2s ease;") != std::string::npos);
}

TEST_CASE("strip_typescript removes types and rejects runtime TS constructs")
{
    const std::string src
        = "import type { Foo } from './foo';\n"
          "import { type Bar, baz } from './bar';\n"
          "interface User { name: string; }\n"
          "export type Id = number | string;\n"
          "const btn = document.querySelector<HTMLButtonElement>('#go')!;\n"
          "function greet(name: string, excited?: boolean): string {\n"
          "  const msg = (name as string) satisfies string;\n"
          "  return excited ? msg + '!' : msg;\n"
          "}\n"
          "console.log(baz, btn, greet('wmake'));\n";

    const auto res = wm::strip_typescript(src);
    REQUIRE(res.has_value());
    const std::string& js = *res;
    CHECK(js.find("interface") == std::string::npos);
    CHECK(js.find("import type") == std::string::npos);
    CHECK(js.find("export type") == std::string::npos);
    CHECK(js.find("type Bar") == std::string::npos);
    CHECK(js.find("<HTMLButtonElement>") == std::string::npos);
    CHECK(js.find("as string") == std::string::npos);
    CHECK(js.find("satisfies") == std::string::npos);
    CHECK(js.find(": string") == std::string::npos);
    CHECK(js.find("?: boolean") == std::string::npos);
    CHECK(js.find("document.querySelector") != std::string::npos);
    CHECK(js.find("('#go')") != std::string::npos);
    CHECK(js.find("('#go')!") == std::string::npos);
    CHECK(js.find("import {") != std::string::npos);
    CHECK(js.find("baz } from './bar';") != std::string::npos);
    CHECK(
        js.find("console.log(baz, btn, greet('wmake'));") != std::string::npos);
    CHECK(std::ranges::count(js, '\n') == std::ranges::count(src, '\n'));

    const auto bad_enum = wm::strip_typescript("enum Dir { Up, Down }\n");
    CHECK_FALSE(bad_enum.has_value());

    const auto bad_ns
        = wm::strip_typescript("namespace N { export const x = 1; }\n");
    CHECK_FALSE(bad_ns.has_value());

    const auto bad_ctor = wm::strip_typescript(
        "class Box { constructor(public value: number) {} }\n");
    CHECK_FALSE(bad_ctor.has_value());
}

TEST_CASE("components and pages hoist, deduplicate, and isolate style and "
          "script tags")
{
    TempDir tmp("wmake_test_asset_hoist");
    const auto site = tmp.path / "site";
    const auto out  = tmp.path / "out";

    write_file(site / "src/comp/base.html",
        "<!DOCTYPE html><html><head>\n"
        "<title><wm-meta key=\"title\" default=\"Site\" /></title>\n"
        "<script>window.__HEAD_INIT = 1;</script>\n"
        "</head><body><wm-comp-body /></body></html>\n");

    write_file(site / "src/comp/card.html",
        "<div class=\"card\"><h2><wm-meta key=\"title\" /></h2>"
        "<wm-comp-body /></div>\n"
        "<style>.card h2 { color: teal; } .card :global(em) { font-style: "
        "normal; }</style>\n"
        "<style global>.shared-reset { margin: 0; }</style>\n"
        "<script scoped lang=\"ts\">\n"
        "const h = root.querySelector<HTMLElement>('h2')!;\n"
        "const label: string = h.textContent ?? '';\n"
        "root.dataset.label = label;\n"
        "</script>\n"
        "<script src=\"/static/widget.js\"></script>\n");

    write_file(site / "src/pages/index.html",
        "<wm-comp src=\"/base.html\" title=\"Home\">\n"
        "<p class=\"lead\">Intro</p>\n"
        "<wm-comp src=\"/card.html\" title=\"One\"><p>Slotted "
        "<em>A</em></p></wm-comp>\n"
        "<wm-comp src=\"/card.html\" title=\"Two\"><p>Slotted "
        "<em>B</em></p></wm-comp>\n"
        "<wm-comp src=\"/card.html\" title=\"Three\"><p>Slotted "
        "<em>C</em></p></wm-comp>\n"
        "<style>.lead { color: navy; }</style>\n"
        "<script lang=\"ts\">const n: number = 42; console.log(n);</script>\n"
        "<script type=\"application/ld+json\">{\"@type\":\"WebSite\"}"
        "</script>\n"
        "<script inline>window.__EARLY = true;</script>\n"
        "</wm-comp>\n");

    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;
    opts.run_npm    = false;

    const auto built = wm::build_site(opts);
    REQUIRE(built.has_value());

    const std::string html    = read_all(out / "index.html");
    const std::string card_id = wm::make_scope_id("src/comp/card.html");
    const std::string page_id = wm::make_scope_id("src/pages/index.html");

    const std::size_t head_end = html.find("</head>");
    const std::size_t body_end = html.rfind("</body>");
    REQUIRE(head_end != std::string::npos);
    REQUIRE(body_end != std::string::npos);

    auto count_occurrences = [](std::string_view hay, std::string_view needle) {
        std::size_t count = 0;
        std::size_t pos   = 0;
        while ((pos = hay.find(needle, pos)) != std::string_view::npos) {
            ++count;
            pos += needle.size();
        }
        return count;
    };

    // Styles hoisted before </head> and deduplicated across 3 card instances.
    const std::string card_style_marker
        = "<style data-wm-scope=\"" + card_id + "\">";
    const std::string page_style_marker
        = "<style data-wm-scope=\"" + page_id + "\">";
    CHECK(count_occurrences(html, card_style_marker) == 1);
    CHECK(html.find(card_style_marker) < head_end);
    CHECK(count_occurrences(html, "<style>.shared-reset { margin: 0; }</style>")
        == 1);
    CHECK(html.find("<style>.shared-reset { margin: 0; }</style>") < head_end);
    CHECK(count_occurrences(html, page_style_marker) == 1);
    CHECK(html.find(page_style_marker) < head_end);
    CHECK(html.find(".card[data-wm-" + card_id + "] em { font-style: normal; }")
        != std::string::npos);

    // Element stamping + slot isolation.
    CHECK(html.find("<div class=\"card\" data-wm-" + card_id + " data-wm-"
              + card_id + "-root>")
        != std::string::npos);
    CHECK(html.find("<h2 data-wm-" + card_id + ">") != std::string::npos);
    CHECK(html.find("<h2 data-wm-" + card_id + " data-wm-" + card_id + "-root>")
        == std::string::npos);
    CHECK(html.find("<p class=\"lead\" data-wm-" + page_id + ">")
        != std::string::npos);
    CHECK(html.find("<p data-wm-" + page_id + ">Slotted <em data-wm-" + page_id
              + ">A</em></p>")
        != std::string::npos);
    CHECK(html.find("<p data-wm-" + card_id + ">") == std::string::npos);

    // Scripts: head script stays in <head>; body scripts hoisted before </body>
    // and deduplicated; TS stripped; JSON-LD & inline scripts stay untouched.
    CHECK(html.find("<script>window.__HEAD_INIT = 1;</script>") < head_end);
    const std::string scoped_wrap = "document.querySelectorAll('[data-wm-"
        + card_id + "-root]').forEach((root) => {";
    CHECK(count_occurrences(html, scoped_wrap) == 1);
    CHECK(html.find(scoped_wrap) > head_end);
    CHECK(html.find(scoped_wrap) < body_end);
    CHECK(html.find("<HTMLElement>") == std::string::npos);
    CHECK(html.find(": string") == std::string::npos);
    CHECK(html.find(": number") == std::string::npos);
    CHECK(html.find("lang=\"ts\"") == std::string::npos);
    CHECK(count_occurrences(html, "<script src=\"/static/widget.js\"></script>")
        == 1);
    CHECK(html.find("(() => {\nconst n") != std::string::npos);
    CHECK(html.find("<script type=\"application/ld+json\">"
                    "{\"@type\":\"WebSite\"}</script>")
        != std::string::npos);
    CHECK(html.find("<script>window.__EARLY = true;</script>")
        != std::string::npos);

    // Unsupported TS construct fails the build with a clear error.
    write_file(site / "src/pages/bad.html",
        "<wm-comp src=\"/base.html\" title=\"Bad\">"
        "<script lang=\"ts\">enum Mode { A, B }</script></wm-comp>\n");
    const auto bad_build = wm::build_site(opts);
    CHECK_FALSE(bad_build.has_value());
    if (!bad_build.has_value()) {
        CHECK(bad_build.error().message.find("enum") != std::string::npos);
    }
}

TEST_CASE("wm-iter where/cond/value, group, split, and wm-emit work uniformly "
          "across files, json, and phases")
{
    TempDir tmp("wmake_test_general_iter_emit");
    const auto site = tmp.path / "site";
    const auto out  = tmp.path / "out";

    write_file(site / "src/comp/base.html",
        "<!DOCTYPE html><html><head>"
        "<title><wm-meta key=\"title\" default=\"Site\" /></title>"
        "<link rel=\"canonical\" href=\"https://example.com<wm-meta key='url' "
        "/>\">"
        "</head><body><wm-comp-body /></body></html>\n");

    write_file(site / "src/pages/blog/[each].html",
        "<wm-comp src=\"/base.html\" title=\"<wm-meta key='title' />\">"
        "<h1><wm-meta key=\"title\" /></h1>"
        "<wm-if cond=\"contains\" type=\"page\" key=\"tags\" value=\"c\">"
        "<span class=\"is-c\">C</span>"
        "</wm-if>"
        "<wm-md />"
        "</wm-comp>\n");

    write_file(site / "src/pages/blog/[list].html",
        "<p><wm-meta key=\"page_num\" />/<wm-meta key=\"page_count\" /></p>"
        "<ul><wm-iter where=\"featured\" value=\"true\" sort=\"order\" "
        "paginate=\"1\">"
        "<li><wm-meta key=\"slug\" /></li>"
        "</wm-iter></ul>\n");

    write_file(site / "src/pages/blog/a.md",
        "---\ntitle: Alpha\norder: 1\nauthor: Ada, PhD\nfeatured: true\n"
        "tags: c, rust\n---\nA\n");
    write_file(site / "src/pages/blog/b.md",
        "---\ntitle: Beta\norder: 2\nauthor: Bob\nfeatured: false\n"
        "tags: cpp, css\n---\nB\n");
    write_file(site / "src/pages/blog/c.md",
        "---\ntitle: Gamma\norder: 3\nauthor: Ada, PhD\nfeatured: true\n"
        "tags: cpp\n---\nC\n");

    write_file(site / "data/products.json",
        R"([
          {"id": "kb", "name": "Keyboard", "price": 120, "tags": ["hw", "desk"]},
          {"id": "ms", "name": "Mouse", "price": 45, "tags": ["hw"]},
          {"id": "ebook", "name": "Guide", "price": 15, "tags": ["docs"]}
        ])");

    // Non-tag grouping with sep="" (preserves comma inside author name)
    write_file(site / "src/pages/authors/index.html",
        "<wm-comp src=\"/base.html\" title=\"Authors\">"
        "<ul><wm-iter src=\"/blog\" depth=\"1\" group=\"author\" sep=\"\" "
        "sort=\"-item_count\">"
        "<li><wm-meta key=\"value\" /> (<wm-meta key=\"item_count\" />)</li>"
        "</wm-iter></ul></wm-comp>\n");

    // JSON filtering + <wm-emit slug> with isolated <style> hoisting
    write_file(site / "src/pages/products/index.html",
        "<wm-comp src=\"/base.html\" title=\"Products\">"
        "<ul><wm-iter type=\"json\" src=\"data/products.json\" where=\"tags\" "
        "cond=\"contains\" value=\"hw\" sort=\"-price\">"
        "<li><a href=\"/products/<wm-meta key='id' />/\"><wm-meta key=\"name\" "
        "/></a></li>"
        "<wm-emit slug=\"<wm-meta key='id' />\">"
        "<wm-comp src=\"/base.html\" title=\"<wm-meta key='name' />\">"
        "<h1 class=\"prod\"><wm-meta key=\"name\" /></h1>"
        "<style>.prod { color: green; }</style>"
        "</wm-comp>"
        "</wm-emit>"
        "</wm-iter></ul></wm-comp>\n");

    // [post] emitting per-tag XML feeds via <wm-emit path>
    write_file(site / "src/pages/feeds[post].xml",
        "<feeds><wm-iter src=\"/blog\" depth=\"1\" accept=\"*.html\" "
        "ignore=\"index.html\" group=\"tags\">"
        "<feed name=\"<wm-meta key='slug' />\" />"
        "<wm-emit path=\"feeds/<wm-meta key='slug' />.xml\">"
        "<tag><wm-meta key=\"value\" /></tag>"
        "</wm-emit>"
        "</wm-iter></feeds>\n");

    write_file(site / "src/pages/sitemap[post].xml",
        "<urls><wm-iter src=\".\" depth=\"0\" accept=\"*.html\">"
        "<u href=\"<wm-meta key='url' />\" />"
        "</wm-iter></urls>\n");

    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;
    opts.run_npm    = false;

    const auto built = wm::build_site(opts);
    REQUIRE(built.has_value());

    // <wm-if cond="contains"> matches exact item "c", not "cpp"/"css"
    CHECK(read_all(out / "blog/a/index.html").find("class=\"is-c\"")
        != std::string::npos);
    CHECK(read_all(out / "blog/b/index.html").find("class=\"is-c\"")
        == std::string::npos);

    // Filtered pagination: 2 featured posts (a, c) with paginate=1 -> 2 pages
    CHECK(built->list_pages == 2);
    CHECK(read_all(out / "blog/index.html").find("<p>1/2</p>")
        != std::string::npos);
    CHECK(read_all(out / "blog/index.html").find("<li>a</li>")
        != std::string::npos);
    CHECK(read_all(out / "blog/2/index.html").find("<li>c</li>")
        != std::string::npos);

    // Non-tag grouping with sep="" keeps "Ada, PhD" intact
    const std::string authors = read_all(out / "authors/index.html");
    CHECK(authors.find("<li>Ada, PhD (2)</li>") != std::string::npos);
    CHECK(authors.find("<li>Bob (1)</li>") != std::string::npos);

    // JSON where+contains+sort + <wm-emit slug> with isolated <style> & url
    const std::string prod_idx = read_all(out / "products/index.html");
    CHECK(prod_idx.find("Keyboard") != std::string::npos);
    CHECK(prod_idx.find("Mouse") != std::string::npos);
    CHECK(prod_idx.find("Guide") == std::string::npos);
    CHECK(prod_idx.find(".prod") == std::string::npos);

    const std::string kb = read_all(out / "products/kb/index.html");
    CHECK(kb.find("https://example.com/products/kb/") != std::string::npos);
    CHECK(kb.find("<style data-wm-scope=") != std::string::npos);
    CHECK(kb.find("<h1 class=\"prod\" data-wm-") != std::string::npos);
    CHECK(std::filesystem::exists(out / "products/ms/index.html"));
    CHECK_FALSE(std::filesystem::exists(out / "products/ebook/index.html"));

    // Emitted pages appear in sitemap[post].xml and [post] <wm-emit path> works
    const std::string sitemap = read_all(out / "sitemap.xml");
    CHECK(sitemap.find("href=\"/products/kb/\"") != std::string::npos);
    CHECK(sitemap.find("href=\"/products/ms/\"") != std::string::npos);
    CHECK(read_all(out / "feeds/cpp.xml") == "<tag>cpp</tag>");
    CHECK(read_all(out / "feeds/c.xml") == "<tag>c</tag>");

    // Pruning removes stale emitted files when source JSON shrinks
    write_file(site / "data/products.json",
        R"([{"id": "kb", "name": "Keyboard", "price": 120, "tags": ["hw"]}])");
    const auto rebuilt = wm::build_site(opts);
    REQUIRE(rebuilt.has_value());
    CHECK_FALSE(std::filesystem::exists(out / "products/ms/index.html"));
    CHECK(rebuilt->pruned_files >= 1);

    // Duplicate emitted output path fails the build
    write_file(site / "data/products.json",
        R"([
          {"id": "kb", "name": "K1", "price": 10, "tags": ["hw"]},
          {"id": "kb", "name": "K2", "price": 20, "tags": ["hw"]}
        ])");
    const auto dup = wm::build_site(opts);
    CHECK_FALSE(dup.has_value());
    if (!dup.has_value()) {
        CHECK(dup.error().message.find("Duplicate output path")
            != std::string::npos);
    }

    // Nested <wm-emit> fails the build cleanly
    write_file(site / "data/products.json",
        R"([{"id": "kb", "name": "Keyboard", "price": 120, "tags": ["hw"]}])");
    write_file(site / "src/pages/nested.html",
        "<wm-emit slug=\"outer\"><wm-emit slug=\"inner\">x</wm-emit>"
        "</wm-emit>\n");
    const auto nested = wm::build_site(opts);
    CHECK_FALSE(nested.has_value());
    if (!nested.has_value()) {
        CHECK(nested.error().message.find("Nested <wm-emit>")
            != std::string::npos);
    }
}
