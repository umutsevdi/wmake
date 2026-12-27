#include "webmake.h"

#include <doctest/doctest.h>
#include <httplib.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <mutex>
#include <sstream>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

std::string read_all(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void write_file(const std::filesystem::path& path, std::string_view text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

void set_test_env(const char* key, const char* value)
{
#ifdef _WIN32
    _putenv_s(key, value);
#else
    setenv(key, value, 1);
#endif
}

void unset_test_env(const char* key)
{
#ifdef _WIN32
    _putenv_s(key, "");
#else
    unsetenv(key);
#endif
}

} // namespace

TEST_CASE("constexpr glob_match handles wildcards and comma lists")
{
    static_assert(wm::glob_match("*.md", "post.md"));
    static_assert(!wm::glob_match("*.md", "post.html"));
    static_assert(wm::glob_match("draft-?.md", "draft-1.md"));
    static_assert(wm::glob_match_any("*.xml, draft-*.md", "draft-foo.md"));
    static_assert(!wm::glob_match_any("*.xml, draft-*.md", "post.md"));

    CHECK(wm::glob_match("blog/*.md", "blog/post.md"));
    CHECK_FALSE(wm::glob_match("blog/*.md", "notes/post.md"));
}

TEST_CASE("parse_frontmatter extracts arbitrary keys and body")
{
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
}

TEST_CASE("components support args, slots, nesting, and md context")
{
    std::vector<wm::MarkdownDoc> docs;
    wm::MarkdownDoc doc;
    doc.rel_path = "blog/post.md";
    doc.rel_dir  = "blog";
    doc.filename = "post.md";
    doc.slug     = "post";
    doc.url      = "/blog/post.html";
    doc.meta     = {
        { "title", "Post Title" },
        { "desc", "Post Desc" },
        { "url", "/blog/post.html" },
        { "slug", "post" },
    };
    doc.html = "<p>Body</p>";
    docs.push_back(doc);

    wm::ComponentMap comps = {
        { "nav.html", "<nav><wm-meta key=\"brand\" default=\"wm\" /></nav>" },
        { "layout/base.html",
            "<!DOCTYPE html><html><head>"
            "<title><wm-meta key=\"title\" /></title>"
            "<meta name=\"description\" content=\"<wm-meta "
            "key='desc' />\">"
            "</head><body>"
            "<wm-comp src=\"/nav.html\" brand=\"webmake\" />"
            "<main><wm-comp-body /></main>"
            "</body></html>" },
    };

    const std::string page = "<wm-comp src=\"/layout/base.html\" "
                             "title=\"<wm-meta key='title' />\" "
                             "desc=\"<wm-meta key='desc' />\">"
                             "<article><wm-md /></article>"
                             "</wm-comp>";

    const wm::RenderContext ctx { docs, comps, "blog", &docs[0] };
    const auto rendered = wm::render_html_template(page, ctx);
    REQUIRE(rendered.has_value());

    CHECK(rendered->find("<title>Post Title</title>") != std::string::npos);
    CHECK(rendered->find("content=\"Post Desc\"") != std::string::npos);
    CHECK(rendered->find("<nav>webmake</nav>") != std::string::npos);
    CHECK(rendered->find("<main><article><p>Body</p></article></main>")
        != std::string::npos);
}

TEST_CASE("slot content preserves caller component meta scope")
{
    const std::vector<wm::MarkdownDoc> docs;
    const wm::ComponentMap comps = {
        { "outer.html",
            "<wm-comp src=\"/inner.html\" label=\"inner\">"
            "<span class=\"from-outer\"><wm-meta key=\"label\" "
            "/></span>"
            "<wm-comp-body />"
            "</wm-comp>" },
        { "inner.html",
            "<div data-inner=\"<wm-meta key='label' "
            "/>\"><wm-comp-body /></div>" },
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

TEST_CASE("component errors report missing files and circular includes")
{
    const std::vector<wm::MarkdownDoc> docs;
    const wm::ComponentMap comps = {
        { "a.html", "<wm-comp src=\"/b.html\" />" },
        { "b.html", "<wm-comp src=\"/a.html\" />" },
    };

    const wm::RenderContext ctx { docs, comps, ".", nullptr };

    const auto missing = wm::render_html_template(
        "<wm-comp src=\"/does-not-exist.html\" />", ctx);
    CHECK_FALSE(missing.has_value());

    const auto cycle
        = wm::render_html_template("<wm-comp src=\"/a.html\" />", ctx);
    CHECK_FALSE(cycle.has_value());
}

TEST_CASE("build_site integrates static, comp, pages, [each], and [list]")
{
    const auto root
        = std::filesystem::temp_directory_path() / "webmake_test_site_comp";
    std::filesystem::remove_all(root);

    const auto site = root / "site";
    const auto out  = root / "out";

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
        "<wm-comp src=\"/base.html\" title=\"<wm-meta key='title' "
        "/>\">"
        "<wm-md />"
        "</wm-comp>");
    write_file(site / "src/pages/blog/[list].html",
        "<wm-comp src=\"/base.html\" title=\"Blog\">"
        "<wm-iter ignore=\"draft-*.md\">"
        "<wm-comp src=\"/card.html\" />"
        "</wm-iter>"
        "</wm-comp>");
    write_file(site / "src/pages/blog/p1.md",
        "---\ntitle: First\ndate: 2026-01-01\n---\nHello **1**\n");
    write_file(site / "src/pages/blog/draft-p2.md",
        "---\ntitle: Draft\ndate: 2026-01-02\n---\nSecret\n");
    write_file(site / "src/pages/blog/sub/[each].html", "<wm-md />");
    write_file(site / "src/pages/blog/sub/deep.md",
        "---\ntitle: Deep\ndate: 2026-01-03\n---\nDeep body\n");

    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;

    const auto stats = wm::build_site(opts);
    REQUIRE(stats.has_value());
    CHECK(stats->static_files == 1);
    CHECK(stats->components == 2);
    CHECK(stats->regular_pages == 1);
    CHECK(stats->each_pages == 3);
    CHECK(stats->list_pages == 1);

    CHECK(read_all(out / "static/css/main.css") == "body{}");

    const std::string home = read_all(out / "index.html");
    const auto pos_deep    = home.find("/blog/sub/deep.html");
    const auto pos_draft   = home.find("/blog/draft-p2.html");
    const auto pos_p1      = home.find("/blog/p1.html");
    REQUIRE(pos_deep != std::string::npos);
    REQUIRE(pos_draft != std::string::npos);
    REQUIRE(pos_p1 != std::string::npos);
    CHECK(pos_deep < pos_draft);
    CHECK(pos_draft < pos_p1);

    const std::string blog_list = read_all(out / "blog/index.html");
    CHECK(blog_list.find("/blog/p1.html") != std::string::npos);
    CHECK(blog_list.find("draft-p2.html") == std::string::npos);
    CHECK(blog_list.find("deep.html") == std::string::npos);

    const std::string post1 = read_all(out / "blog/p1.html");
    CHECK(post1.find("<title>First</title>") != std::string::npos);
    CHECK(post1.find("<strong>1</strong>") != std::string::npos);

    std::filesystem::remove_all(root);
}

TEST_CASE("build_site handles [pre] and [post] phase files")
{
    const auto root
        = std::filesystem::temp_directory_path() / "webmake_test_pre_post";
    std::filesystem::remove_all(root);

    const auto site = root / "site";
    const auto out  = root / "out";

    write_file(site / "static/app.css", "body{}");
    write_file(site / "src/pages/index.html", "<h1>Home</h1>");
    write_file(site / "src/pages/blog/[each].html", "<wm-md />");
    write_file(site / "src/pages/blog/[list].html", "<h1>Blog</h1>");
    write_file(site / "src/pages/blog/post.md",
        "---\ntitle: My Post\ndesc: Post Summary\ndate: 2026-12-27\n---\nHi\n");

    write_file(site / "src/pages/sources[pre].txt",
        "<wm-iter src=\".\" depth=\"0\" accept=\"*\">"
        "<wm-meta key=\"url\" />\n"
        "</wm-iter>");

    write_file(site / "src/pages/sitemap[post].xml",
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<urlset>\n"
        "<wm-iter src=\".\" depth=\"0\" accept=\"*.html\">"
        "  <url><loc>https://example.com<wm-meta key=\"url\" "
        "/></loc></url>\n"
        "</wm-iter>"
        "</urlset>\n");

    write_file(site / "src/pages/blog/rss[post].xml",
        "<rss><channel>\n"
        "<wm-iter src=\".\" depth=\"1\" accept=\"*.html\" "
        "ignore=\"index.html\">"
        "  <item><title><wm-meta key=\"title\" /></title>"
        "<link>https://example.com<wm-meta key=\"url\" /></link>"
        "<description><wm-meta key=\"desc\" /></description></item>\n"
        "</wm-iter>"
        "</channel></rss>\n");

    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;

    const auto stats = wm::build_site(opts);
    REQUIRE(stats.has_value());
    CHECK(stats->pre_pages == 1);
    CHECK(stats->post_pages == 2);

    const std::string pre_txt = read_all(out / "sources.txt");
    CHECK(pre_txt.find("/index.html") != std::string::npos);
    CHECK(pre_txt.find("/blog/post.html") != std::string::npos);
    CHECK(pre_txt.find("/static/app.css") == std::string::npos);

    const std::string sitemap = read_all(out / "sitemap.xml");
    CHECK(sitemap.find("https://example.com/index.html") != std::string::npos);
    CHECK(sitemap.find("https://example.com/blog/index.html")
        != std::string::npos);
    CHECK(sitemap.find("https://example.com/blog/post.html")
        != std::string::npos);
    CHECK(sitemap.find("sitemap.xml") == std::string::npos);

    const std::string rss = read_all(out / "blog/rss.xml");
    CHECK(rss.find("<title>My Post</title>") != std::string::npos);
    CHECK(rss.find("<link>https://example.com/blog/post.html</link>")
        != std::string::npos);
    CHECK(rss.find("<description>Post Summary</description>")
        != std::string::npos);
    CHECK(rss.find("index.html") == std::string::npos);

    std::filesystem::remove_all(root);
}

TEST_CASE("build_site rejects duplicate output paths across phases")
{
    const auto root
        = std::filesystem::temp_directory_path() / "webmake_test_dup_out";
    std::filesystem::remove_all(root);

    const auto site = root / "site";
    const auto out  = root / "out";

    write_file(site / "src/pages/index.html", "<h1>Regular</h1>");
    write_file(site / "src/pages/index[post].html", "<h1>Post</h1>");

    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;

    const auto stats = wm::build_site(opts);
    CHECK_FALSE(stats.has_value());

    std::filesystem::remove_all(root);
}

TEST_CASE("init_project scaffolds valid minimal and blog projects")
{
    const auto root
        = std::filesystem::temp_directory_path() / "webmake_test_init";
    std::filesystem::remove_all(root);

    SUBCASE("blog template builds cleanly with sitemap and rss")
    {
        const auto dir = root / "my-blog";
        wm::InitOptions init_opts;
        init_opts.target_dir = dir;
        init_opts.site_title = "Dev Notes";
        init_opts.base_url   = "https://devnotes.test/";
        init_opts.tmpl       = "blog";

        const auto init_res = wm::init_project(init_opts);
        REQUIRE(init_res.has_value());
        CHECK(init_res->files_created > 0);
        CHECK(std::filesystem::exists(dir / "package.json"));
        CHECK(std::filesystem::exists(dir / ".gitignore"));

        const auto again = wm::init_project(init_opts);
        CHECK_FALSE(again.has_value());

        init_opts.force = true;
        CHECK(wm::init_project(init_opts).has_value());

        wm::BuildOptions build_opts;
        build_opts.input_dir  = dir;
        build_opts.output_dir = dir / "out";

        const auto build_res = wm::build_site(build_opts);
        REQUIRE(build_res.has_value());
        CHECK(build_res->post_pages == 2);

        const std::string sitemap = read_all(dir / "out/sitemap.xml");
        CHECK(sitemap.find("https://devnotes.test/index.html")
            != std::string::npos);
        CHECK(sitemap.find("https://devnotes.test/blog/hello-world.html")
            != std::string::npos);

        const std::string rss = read_all(dir / "out/rss.xml");
        CHECK(rss.find("<title>Hello World</title>") != std::string::npos);
        CHECK(rss.find("https://devnotes.test/blog/hello-world.html")
            != std::string::npos);
    }

    SUBCASE("minimal template builds cleanly")
    {
        const auto dir = root / "my-minimal";
        wm::InitOptions init_opts;
        init_opts.target_dir = dir;
        init_opts.site_title = "Minimal";
        init_opts.tmpl       = "minimal";

        const auto init_res = wm::init_project(init_opts);
        REQUIRE(init_res.has_value());
        CHECK(std::filesystem::exists(dir / "package.json"));

        wm::BuildOptions build_opts;
        build_opts.input_dir  = dir;
        build_opts.output_dir = dir / "out";

        const auto build_res = wm::build_site(build_opts);
        REQUIRE(build_res.has_value());
        CHECK(read_all(dir / "out/index.html").find("<title>Minimal</title>")
            != std::string::npos);
    }

    SUBCASE("full template scaffolds and builds cleanly")
    {
        const auto dir = root / "my-full";
        wm::InitOptions init_opts;
        init_opts.target_dir = dir;
        init_opts.site_title = "Modern Site";
        init_opts.base_url   = "https://modern.test";
        init_opts.tmpl       = "full";

        const auto init_res = wm::init_project(init_opts);
        REQUIRE(init_res.has_value());
        CHECK(std::filesystem::exists(dir / "tsconfig.json"));
        CHECK(std::filesystem::exists(dir / "src/main.ts"));
        CHECK(std::filesystem::exists(dir / "src/styles.css"));
        CHECK(std::filesystem::exists(dir / "scripts/build-assets.mjs"));

        wm::BuildOptions build_opts;
        build_opts.input_dir  = dir;
        build_opts.output_dir = dir / "out";
        build_opts.run_npm    = false;

        const auto build_res = wm::build_site(build_opts);
        REQUIRE(build_res.has_value());
        CHECK(build_res->warnings.empty());
        CHECK(
            read_all(dir / "out/index.html").find("<title>Modern Site</title>")
            != std::string::npos);
        CHECK(read_all(dir / "out/sitemap.xml")
                  .find("https://modern.test/blog/hello-world.html")
            != std::string::npos);
    }

    std::filesystem::remove_all(root);
}

TEST_CASE("wm-getenv and wm-if handle page, comp, and env conditions")
{
    set_test_env("WM_TEST_ENV", "Release");
    unset_test_env("WM_TEST_MISSING");

    std::vector<wm::MarkdownDoc> docs;
    wm::MarkdownDoc doc;
    doc.rel_path = "blog/post.md";
    doc.rel_dir  = "blog";
    doc.filename = "post.md";
    doc.slug     = "post";
    doc.url      = "/blog/post.html";
    doc.meta     = {
        { "title", "C++ Guide" },
        { "tags", "cpp, webmake" },
        { "url", "/blog/post.html" },
        { "slug", "post" },
    };
    docs.push_back(doc);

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
    const wm::RenderContext ctx { docs, comps, "blog", &docs[0], &warnings };

    const auto with_sub = wm::render_html_template(
        "<wm-comp src=\"/banner.html\" subtitle=\"Hello\" />", ctx);
    REQUIRE(with_sub.has_value());
    CHECK(*with_sub
        == "<em>Hello</em><b>prod:Release</b><i>not-debug</i><u>cpp-tag</u>");
    CHECK(warnings.empty());

    const auto without_sub
        = wm::render_html_template("<wm-comp src=\"/banner.html\" />", ctx);
    REQUIRE(without_sub.has_value());
    CHECK(*without_sub
        == "<em>none</em><b>prod:Release</b><i>not-debug</i><u>cpp-tag</u>");
    CHECK(warnings.empty());

    const auto env_default
        = wm::render_html_template("<a href=\"<wm-getenv key='WM_TEST_MISSING' "
                                   "default='https://fallback.test' />\">x</a>",
            ctx);
    REQUIRE(env_default.has_value());
    CHECK(*env_default == "<a href=\"https://fallback.test\">x</a>");
    CHECK(warnings.empty());

    const auto bad_if
        = wm::render_html_template("<wm-if cond=\"bogus\" type=\"env\" "
                                   "key=\"WM_TEST_ENV\">x</wm-if>",
            ctx);
    CHECK_FALSE(bad_if.has_value());

    unset_test_env("WM_TEST_ENV");
}

TEST_CASE("missing substitutions emit warnings without failing the build")
{
    const auto root
        = std::filesystem::temp_directory_path() / "webmake_test_warnings";
    std::filesystem::remove_all(root);

    const auto site = root / "site";
    const auto out  = root / "out";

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

    bool saw_comp = false;
    bool saw_env  = false;
    bool saw_md   = false;
    for (const std::string& w : stats->warnings) {
        if (w.find("missing_prop") != std::string::npos) {
            saw_comp = true;
        }
        if (w.find("WM_TEST_UNSET_VAR") != std::string::npos) {
            saw_env = true;
        }
        if (w.find("missing_frontmatter") != std::string::npos) {
            saw_md = true;
        }
    }
    CHECK(saw_comp);
    CHECK(saw_env);
    CHECK(saw_md);

    CHECK(read_all(out / "index.html") == "<p></p><p>ok</p><span></span>");
    CHECK(read_all(out / "blog/p.html") == "<h1>Post</h1><p></p>");

    std::filesystem::remove_all(root);
}

TEST_CASE(
    "html escaping avoids double-escaping across components and supports raw")
{
    std::vector<wm::MarkdownDoc> docs;
    wm::MarkdownDoc doc;
    doc.rel_path = "blog/p.md";
    doc.rel_dir  = "blog";
    doc.filename = "p.md";
    doc.slug     = "p";
    doc.url      = "/blog/p.html";
    doc.meta     = {
        { "title", "R&D \"Notes\" <v1>" },
        { "badge", "<b>OK</b>" },
    };
    docs.push_back(doc);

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

TEST_CASE("wm-iter limit applies after sorting")
{
    std::vector<wm::MarkdownDoc> docs;
    for (const auto& [slug, date] :
        std::vector<std::pair<std::string, std::string>> {
            { "a", "2026-01-01" },
            { "b", "2026-01-03" },
            { "c", "2026-01-02" },
        }) {
        wm::MarkdownDoc d;
        d.rel_path = "blog/" + slug + ".md";
        d.rel_dir  = "blog";
        d.filename = slug + ".md";
        d.slug     = slug;
        d.url      = "/blog/" + slug + ".html";
        d.meta     = { { "slug", slug }, { "date", date } };
        docs.push_back(std::move(d));
    }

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

TEST_CASE(
    "build_site prunes stale outputs and runs npm hooks from package.json")
{
    const auto root
        = std::filesystem::temp_directory_path() / "webmake_test_prune_npm";
    std::filesystem::remove_all(root);

    const auto site = root / "site";
    const auto out  = root / "out";

    write_file(site / "src/pages/index.html", "<h1>Home</h1>");
    write_file(site / "src/pages/old.html", "<h1>Old</h1>");
    write_file(site / "static/keep.txt", "keep");

    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;

    const auto first = wm::build_site(opts);
    REQUIRE(first.has_value());
    CHECK(std::filesystem::exists(out / "old.html"));

    std::filesystem::remove(site / "src/pages/old.html");
    write_file(out / "ghost/stale.html", "stale");

    const auto second = wm::build_site(opts);
    REQUIRE(second.has_value());
    CHECK(second->pruned_files == 2);
    CHECK_FALSE(std::filesystem::exists(out / "old.html"));
    CHECK_FALSE(std::filesystem::exists(out / "ghost/stale.html"));
    CHECK_FALSE(std::filesystem::exists(out / "ghost"));
    CHECK(std::filesystem::exists(out / "index.html"));
    CHECK(std::filesystem::exists(out / "static/keep.txt"));

    write_file(site / "package.json",
        R"({
  "name": "hook-test",
  "version": "0.1.0",
  "scripts": {
    "webmake:pre": "node -e \"const fs=require('fs');fs.mkdirSync('static',{recursive:true});fs.writeFileSync('static/from-pre.txt','pre')\"",
    "webmake:post": "node -e \"const fs=require('fs'),p=require('path');fs.writeFileSync(p.join(process.env.WEBMAKE_OUT,'from-post.txt'),'post')\""
  }
})");

    const auto third = wm::build_site(opts);
    REQUIRE(third.has_value());
    CHECK(read_all(out / "static/from-pre.txt") == "pre");
    CHECK(read_all(out / "from-post.txt") == "post");

    std::filesystem::remove_all(root);
}

TEST_CASE("serve_site serves pages, injects live reload, and rebuilds on edit")
{
    const auto root
        = std::filesystem::temp_directory_path() / "webmake_test_serve";
    std::filesystem::remove_all(root);

    const auto site = root / "site";
    const auto out  = root / "out";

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

    bool updated = false;
    for (int attempt = 0; attempt < 40; ++attempt) {
        auto rp = cli.Get("/blog/post.html");
        if (rp && rp->status == 200
            && rp->body.find("Updated!") != std::string::npos) {
            updated = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK(updated);

    write_file(site / "src/pages/index.html",
        "<html><body><wm-comp src=\"/missing.html\" /></body></html>");

    bool overlaid = false;
    for (int attempt = 0; attempt < 40; ++attempt) {
        auto r_err = cli.Get("/");
        if (r_err && r_err->status == 200
            && r_err->body.find("<h1>V1</h1>") != std::string::npos
            && r_err->body.find("Component not found") != std::string::npos) {
            overlaid = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK(overlaid);

    stop_src.request_stop();
    server_thread.join();
    CHECK(serve_result.has_value());

    std::filesystem::remove_all(root);
}

TEST_CASE("template errors and warnings include file:line:col locations")
{
    const std::vector<wm::MarkdownDoc> docs;
    const wm::ComponentMap comps = {
        { "broken.html", "<div>\n  <wm-comp src=\"/nope.html\" />\n</div>\n" },
        { "warn.html", "<p>\n  <wm-meta key=\"missing_k\" />\n</p>\n" },
    };

    std::vector<std::string> warnings;
    const wm::RenderContext ctx { docs, comps, ".", nullptr, &warnings,
        wm::ESCAPE_HTML, "pages/index.html" };

    const auto err_in_page = wm::render_html_template(
        "<html>\n<body>\n  <wm-if cond=\"bad\" type=\"env\" "
        "key=\"X\">x</wm-if>\n</body>\n</html>",
        ctx);
    REQUIRE_FALSE(err_in_page.has_value());
    CHECK(
        err_in_page.error().find("pages/index.html:3:3:") != std::string::npos);

    const auto err_in_comp
        = wm::render_html_template("<wm-comp src=\"/broken.html\" />", ctx);
    REQUIRE_FALSE(err_in_comp.has_value());
    CHECK(err_in_comp.error().find("src/comp/broken.html:2:3:")
        != std::string::npos);

    const auto warn_in_comp
        = wm::render_html_template("<wm-comp src=\"/warn.html\" />", ctx);
    REQUIRE(warn_in_comp.has_value());
    REQUIRE(warnings.size() == 1);
    CHECK(warnings[0].find("src/comp/warn.html:2:3:") != std::string::npos);
}

TEST_CASE("wm-fetch injects local files, HTTP URLs, and fallbacks")
{
    const auto root
        = std::filesystem::temp_directory_path() / "webmake_test_fetch";
    std::filesystem::remove_all(root);

    write_file(root / "data/robots.txt", "User-agent: *\nAllow: /\n");
    write_file(root / "data/raw.txt", "<a & b>");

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
        wm::ESCAPE_HTML, "pages/index.html", root };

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
    CHECK(failed.error().find("pages/index.html:2:1:") != std::string::npos);

    srv.stop();
    srv_thread.join();
    std::filesystem::remove_all(root);
}

TEST_CASE("heading anchors and wm-toc generate unique ids and nav links")
{
    const auto root
        = std::filesystem::temp_directory_path() / "webmake_test_toc";
    std::filesystem::remove_all(root);

    const auto site = root / "site";
    const auto out  = root / "out";

    write_file(site / "src/pages/docs/[each].html",
        "<wm-toc min=\"2\" max=\"3\" /><main><wm-md /></main>");
    write_file(site / "src/pages/docs/guide.md",
        "---\ntitle: Guide\n---\n"
        "# Top Title\n\n"
        "## Getting Started\n\n"
        "### Setup\n\n"
        "## Getting Started\n\n"
        "#### Ignored H4\n");

    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;

    const auto res = wm::build_site(opts);
    REQUIRE(res.has_value());

    const std::string html = read_all(out / "docs/guide.html");
    CHECK(
        html.find("<h1 id=\"top-title\">Top Title</h1>") != std::string::npos);
    CHECK(html.find("<h2 id=\"getting-started\">Getting Started</h2>")
        != std::string::npos);
    CHECK(html.find("<h3 id=\"setup\">Setup</h3>") != std::string::npos);
    CHECK(html.find("<h2 id=\"getting-started-2\">Getting Started</h2>")
        != std::string::npos);
    CHECK(html.find("href=\"#getting-started\"") != std::string::npos);
    CHECK(html.find("href=\"#getting-started-2\"") != std::string::npos);
    CHECK(html.find("href=\"#setup\"") != std::string::npos);
    CHECK(html.find("href=\"#top-title\"") == std::string::npos);
    CHECK(html.find("href=\"#ignored-h4\"") == std::string::npos);

    std::filesystem::remove_all(root);
}

TEST_CASE("named slots inject separate regions while keeping caller scope")
{
    const std::vector<wm::MarkdownDoc> docs;
    const wm::ComponentMap comps = {
        { "base.html",
            "<head><wm-comp-body name=\"head\" /></head>"
            "<main><wm-comp-body /></main>"
            "<footer><wm-comp-body name=\"foot\" /></footer>" },
    };

    const wm::RenderContext ctx { docs, comps, ".", nullptr };
    const auto rendered = wm::render_html_template(
        "<wm-comp src=\"/base.html\">"
        "<wm-slot name=\"head\"><link rel=\"stylesheet\" "
        "href=\"/a.css\"></wm-slot>"
        "<h1>Body</h1>"
        "<wm-slot name=\"foot\"><p>End</p></wm-slot>"
        "</wm-comp>",
        ctx);
    REQUIRE(rendered.has_value());
    CHECK(*rendered
        == "<head><link rel=\"stylesheet\" href=\"/a.css\"></head>"
           "<main><h1>Body</h1></main>"
           "<footer><p>End</p></footer>");
}

TEST_CASE("drafts, prev/next, list pagination, and [tag].html work end-to-end")
{
    const auto root
        = std::filesystem::temp_directory_path() / "webmake_test_blog_extras";
    std::filesystem::remove_all(root);

    const auto site = root / "site";
    const auto out  = root / "out";

    write_file(site / "src/pages/blog/[each].html",
        "<h1><wm-meta key=\"title\" /></h1>"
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
        "---\ntitle: One\ndate: 2026-01-01\ntags: cpp, web\n---\nA\n");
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
    CHECK_FALSE(std::filesystem::exists(out / "blog/wip.html"));
    CHECK_FALSE(std::filesystem::exists(out / "tags/secret.html"));

    const std::string p2_html = read_all(out / "blog/p2.html");
    CHECK(p2_html.find("href=\"/blog/p1.html\"") != std::string::npos);
    CHECK(p2_html.find("href=\"/blog/p3.html\"") != std::string::npos);

    const std::string page1 = read_all(out / "blog/index.html");
    CHECK(page1.find("<p>1/2</p>") != std::string::npos);
    CHECK(page1.find("<li>p3</li>") != std::string::npos);
    CHECK(page1.find("<li>p2</li>") != std::string::npos);
    CHECK(page1.find("<li>p1</li>") == std::string::npos);
    CHECK(page1.find("href=\"/blog/2.html\"") != std::string::npos);

    const std::string page2 = read_all(out / "blog/2.html");
    CHECK(page2.find("<p>2/2</p>") != std::string::npos);
    CHECK(page2.find("<li>p1</li>") != std::string::npos);
    CHECK(page2.find("href=\"/blog/index.html\"") != std::string::npos);

    const std::string tag_cpp = read_all(out / "tags/cpp.html");
    CHECK(tag_cpp.find("#cpp (2)") != std::string::npos);
    CHECK(tag_cpp.find("<li>p2</li>") != std::string::npos);
    CHECK(tag_cpp.find("<li>p1</li>") != std::string::npos);
    CHECK(tag_cpp.find("<li>p3</li>") == std::string::npos);

    const std::string sitemap = read_all(out / "sitemap.xml");
    CHECK(sitemap.find("/blog/2.html") != std::string::npos);
    CHECK(sitemap.find("/tags/cpp.html") != std::string::npos);

    opts.include_drafts = true;
    const auto dev      = wm::build_site(opts);
    REQUIRE(dev.has_value());
    CHECK(dev->each_pages == 4);
    CHECK(std::filesystem::exists(out / "blog/wip.html"));
    CHECK(std::filesystem::exists(out / "tags/secret.html"));

    std::filesystem::remove_all(root);
}
