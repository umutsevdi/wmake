#include "test_helpers.h"
#include "wmake.h"

#include <doctest/doctest.h>
#include <httplib.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

using wm::test::poll_until;
using wm::test::read_all;
using wm::test::set_test_env;
using wm::test::TempDir;
using wm::test::unset_test_env;
using wm::test::write_file;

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

    write_file(site / "src/pages/[pre]sources.txt",
        "<wm-iter src=\".\" depth=\"0\" accept=\"*\"><wm-meta key=\"url\" "
        "/>\n</wm-iter>");
    write_file(site / "src/pages/[post]sitemap.xml",
        "<urlset><wm-iter src=\".\" depth=\"0\" accept=\"*.html\">"
        "<loc>https://example.com<wm-meta key=\"url\" /></loc>"
        "</wm-iter></urlset>");
    write_file(site / "src/pages/blog/[post]rss.xml",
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

    CHECK(read_all(out / "css/main.css") == "body{}");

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
    CHECK(blog_list.contains("/blog/p1/"));
    CHECK_FALSE(blog_list.contains("/blog/draft-p2/"));
    CHECK_FALSE(blog_list.contains("/blog/sub/deep/"));

    const std::string pre_txt = read_all(out / "sources.txt");
    CHECK(pre_txt.contains('\n'));
    CHECK(pre_txt.contains("/blog/p1/"));
    CHECK_FALSE(pre_txt.contains("/css/main.css"));

    const std::string sitemap = read_all(out / "sitemap.xml");
    CHECK(sitemap.contains("https://example.com/blog/"));
    CHECK(sitemap.contains("https://example.com/blog/p1/"));
    CHECK_FALSE(sitemap.contains("sitemap.xml"));

    const std::string rss = read_all(out / "blog/rss.xml");
    CHECK(rss.contains("<title>First</title>"));
    CHECK(rss.contains("<desc>Post Summary</desc>"));

    write_file(site / "src/pages/[post]index.html", "<h1>Dup</h1>");
    CHECK_FALSE(wm::build_site(opts).has_value());
}

TEST_CASE("legacy phase suffix <name>[post] is rejected with a rename hint")
{
    const TempDir root("wmake_test_site_legacy_suffix");
    const auto site = root.path / "site";
    const auto out  = root.path / "out";

    write_file(site / "src/pages/index.html", "<h1>Home</h1>");
    write_file(site / "src/pages/sitemap[post].xml", "<urlset />");

    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;

    const auto result = wm::build_site(opts);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().message.contains("src/pages/sitemap[post].xml"));
    CHECK(result.error().message.contains("[post]sitemap.xml"));

    std::filesystem::remove(site / "src/pages/sitemap[post].xml");
    write_file(site / "src/pages/[post]sitemap.xml", "<urlset />");
    REQUIRE(wm::build_site(opts).has_value());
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
    CHECK(failed.error().message.contains("Component not found"));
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

    write_file(site / "src/pages/[post]sitemap.xml",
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
    CHECK(p1_html.contains("1 min read (5)"));
    CHECK(p1_html.contains("<a href=\"/tags/cpp/\">#cpp</a>"));
    CHECK(p1_html.contains("<a href=\"/tags/web/\">#web</a>"));
    CHECK(p1_html.contains("<h1 id=\"h1\">H1</h1>"));
    CHECK(p1_html.contains("<h2 id=\"intro\">Intro</h2>"));
    CHECK(p1_html.contains("<h2 id=\"intro-2\">Intro</h2>"));
    CHECK(p1_html.contains("href=\"#intro\""));
    CHECK(p1_html.contains("href=\"#intro-2\""));
    CHECK(p1_html.contains("href=\"#sub\""));
    CHECK_FALSE(p1_html.contains("href=\"#h1\""));
    CHECK_FALSE(p1_html.contains("href=\"#deep\""));

    const std::string p2_html = read_all(out / "blog/p2/index.html");
    CHECK(p2_html.contains("href=\"/blog/p1/\""));
    CHECK(p2_html.contains("href=\"/blog/p3/\""));

    const std::string page1 = read_all(out / "blog/index.html");
    CHECK(page1.contains("<p>1/2</p>"));
    CHECK(page1.contains("<li>p3</li>"));
    CHECK(page1.contains("<li>p2</li>"));
    CHECK_FALSE(page1.contains("<li>p1</li>"));
    CHECK(page1.contains("href=\"/blog/2/\""));

    const std::string page2 = read_all(out / "blog/2/index.html");
    CHECK(page2.contains("<p>2/2</p>"));
    CHECK(page2.contains("<li>p1</li>"));
    CHECK(page2.contains("href=\"/blog/\""));

    const std::string tags_index = read_all(out / "tags/index.html");
    CHECK(tags_index.contains("cpp:2"));
    CHECK(tags_index.contains("web:2"));

    const std::string tag_cpp = read_all(out / "tags/cpp/index.html");
    CHECK(tag_cpp.contains("#cpp (2)"));
    CHECK(tag_cpp.contains("<li>p2</li>"));
    CHECK(tag_cpp.contains("<li>p1</li>"));
    CHECK_FALSE(tag_cpp.contains("<li>p3</li>"));

    const std::string sitemap = read_all(out / "sitemap.xml");
    CHECK(sitemap.contains("href=\"/blog/2/\""));
    CHECK(sitemap.contains("href=\"/tags/cpp/\""));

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
    CHECK(read_all(out / "from-pre.txt") == "pre");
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
    CHECK(wm::embedded_skill().starts_with("---\n"));
    CHECK_FALSE(wm::embedded_skill().contains('\r'));
    CHECK(wm::embedded_skill().contains("name: wmake"));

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

        const std::string dotenv = read_all(dir / ".env");
        CHECK(dotenv.contains("SITE_URL=https://example.test"));

        const std::string index_html = read_all(dir / "out/index.html");
        CHECK(index_html.contains(
            "<title>Site " + std::string(entry.name) + "</title>"));
        CHECK(index_html.contains("rel=\"canonical\""));
        CHECK(index_html.contains("https://example.test/"));
        CHECK(index_html.contains("property=\"og:title\""));
        CHECK(index_html.contains("name=\"twitter:card\""));

        if (std::filesystem::exists(dir / "src/pages/[post]sitemap.xml")) {
            CHECK(read_all(dir / "out/sitemap.xml")
                    .contains("<loc>https://example.test/"));
        }
        if (std::filesystem::exists(dir / "src/pages/[post]rss.xml")) {
            const std::string rss = read_all(dir / "out/rss.xml");
            CHECK(rss.contains("<item>"));
            CHECK(rss.contains("<pubDate>"));
            CHECK(rss.contains("GMT</pubDate>"));
        }
    }
}

TEST_CASE("serve_site serves pages, overlays errors, and rebuilds on edit")
{
    const TempDir root("wmake_test_serve");
    const auto site = root.path / "site";
    const auto out  = root.path / "out";

    write_file(site / "static/app.css", "body{color:black}");
    write_file(
        site / "src/pages/index.html", "<html><body><h1>V1</h1></body></html>");
    write_file(site / "src/pages/404.html",
        "<html><body><h1>Custom Not Found</h1></body></html>");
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
    CHECK(r1->body.contains("<h1>V1</h1>"));
    CHECK(r1->body.contains("/__wm_reload"));
    CHECK_FALSE(read_all(out / "index.html").contains("/__wm_reload"));

    auto r_css = cli.Get("/app.css");
    REQUIRE(r_css);
    CHECK(r_css->status == 200);
    CHECK(r_css->body == "body{color:black}");

    auto r_404 = cli.Get("/missing.html");
    REQUIRE(r_404);
    CHECK(r_404->status == 404);
    CHECK(r_404->body.contains("Custom Not Found"));
    CHECK(std::filesystem::exists(out / "404.html"));
    CHECK_FALSE(std::filesystem::exists(out / "404/index.html"));

    write_file(
        site / "src/pages/blog/post.md", "---\ntitle: P\n---\nUpdated!\n");

    CHECK(poll_until([&] {
        auto rp = cli.Get("/blog/post/");
        return rp && rp->status == 200 && rp->body.contains("Updated!");
    }));

    write_file(site / "src/pages/index.html",
        "<html><body><wm-meta key=\"missing_warn\" />"
        "<wm-comp src=\"/missing.html\" /></body></html>");

    CHECK(poll_until([&] {
        auto r_err = cli.Get("/");
        return r_err && r_err->status == 200
            && r_err->body.contains("<h1>V1</h1>")
            && r_err->body.contains("Component not found")
            && r_err->body.contains("missing_warn");
    }));

    stop_src.request_stop();
    server_thread.join();
    CHECK(serve_result.has_value());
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

    write_file(site / "src/pages/[post]sitemap.xml",
        "<wm-iter src=\"/\" depth=\"0\" accept=\"*.html\">"
        "[<wm-meta key=\"title\" default=\"\" />|<wm-meta key=\"url\" />]"
        "</wm-iter>");

    set_test_env("OVERRIDE_ME", "from_os");
    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;
    opts.run_npm    = false;

    const auto stats = wm::build_site(opts);
    unset_test_env("OVERRIDE_ME");
    REQUIRE(stats.has_value());

    REQUIRE(std::filesystem::exists(out / "legal-license/index.html"));
    CHECK_FALSE(std::filesystem::exists(out / "license/index.html"));
    const std::string lic = read_all(out / "legal-license/index.html");
    CHECK_FALSE(lic.contains("---"));
    CHECK(lic.contains("<title>License</title>"));
    CHECK(lic.contains("https://imza.run/legal-license/"));
    CHECK(lic.contains("from_os"));

    REQUIRE(std::filesystem::exists(out / "docs/intro/index.html"));
    REQUIRE(std::filesystem::exists(out / "docs/installation/index.html"));
    REQUIRE(std::filesystem::exists(out / "docs/advanced/index.html"));
    CHECK_FALSE(
        std::filesystem::exists(out / "docs/01_Installation/index.html"));

    const std::string install_html
        = read_all(out / "docs/installation/index.html");
    CHECK(install_html.contains("href=\"/docs/intro/\""));
    CHECK(install_html.contains("href=\"/docs/advanced/\""));

    const std::string sitemap = read_all(out / "sitemap.xml");
    CHECK(sitemap.contains("[License|/legal-license/]"));
    CHECK(sitemap.contains("[Installation|/docs/installation/]"));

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

    write_file(site / "content/docs/bad.md",
        "---\n"
        "title: Bad\n"
        "url: /custom/\n"
        "---\n"
        "Nope.\n");
    const auto url_err = wm::build_site(opts);
    REQUIRE_FALSE(url_err.has_value());
    CHECK(url_err.error().message.contains("cannot be overridden"));
    std::filesystem::remove(site / "content/docs/bad.md");

    write_file(site / "src/pages/bad_line.html",
        "---\n"
        "title: LineCheck\n"
        "---\n"
        "<div>ok</div>\n"
        "<wm-bogus />\n");
    const auto line_err = wm::build_site(opts);
    REQUIRE_FALSE(line_err.has_value());
    CHECK(line_err.error().message.contains("src/pages/bad_line.html:5:1:"));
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

    std::this_thread::sleep_for(std::chrono::milliseconds(140));
    CHECK(build_count.load(std::memory_order_relaxed) == 1);

    auto r1 = cli.Get("/");
    REQUIRE(r1);
    CHECK(r1->body.contains("V1"));

    write_file(site / ".env", "BANNER=V2\n");
    CHECK(poll_until([&] {
        auto r = cli.Get("/");
        return r && r->status == 200 && r->body.contains("V2");
    }));

    write_file(site / "content/docs/guide.md", "---\ntitle: G\n---\nDocV2\n");
    CHECK(poll_until([&] {
        auto r = cli.Get("/docs/guide/");
        return r && r->status == 200 && r->body.contains("DocV2");
    }));

    stop_src.request_stop();
    server_thread.join();
    CHECK(serve_result.has_value());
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
    CHECK(with_code.contains("<pre class=\"wm-code\" data-lang=\"cpp\">"
                             "<code class=\"language-cpp\">"));
    CHECK(with_code.contains("wm-hl-keyword"));
    CHECK(with_code.contains("<pre><code class=\"language-text\">plain block\n"
                             "</code></pre>"));

    CHECK_FALSE(read_all(out / "blog/no-code/index.html")
            .contains("<style data-wm-syntax>"));
    CHECK_FALSE(
        read_all(out / "index.html").contains("<style data-wm-syntax>"));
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
    CHECK(html.contains(
        ".card[data-wm-" + card_id + "] em { font-style: normal; }"));

    CHECK(html.contains("<div class=\"card\" data-wm-" + card_id + " data-wm-"
        + card_id + "-root>"));
    CHECK(html.contains("<h2 data-wm-" + card_id + ">"));
    CHECK_FALSE(html.contains(
        "<h2 data-wm-" + card_id + " data-wm-" + card_id + "-root>"));
    CHECK(html.contains("<p class=\"lead\" data-wm-" + page_id + ">"));
    CHECK(html.contains("<p data-wm-" + page_id + ">Slotted <em data-wm-"
        + page_id + ">A</em></p>"));
    CHECK_FALSE(html.contains("<p data-wm-" + card_id + ">"));

    CHECK(html.find("<script>window.__HEAD_INIT = 1;</script>") < head_end);
    const std::string scoped_wrap = "document.querySelectorAll('[data-wm-"
        + card_id + "-root]').forEach((root) => {";
    CHECK(count_occurrences(html, scoped_wrap) == 1);
    CHECK(html.find(scoped_wrap) > head_end);
    CHECK(html.find(scoped_wrap) < body_end);
    CHECK_FALSE(html.contains("<HTMLElement>"));
    CHECK_FALSE(html.contains(": string"));
    CHECK_FALSE(html.contains(": number"));
    CHECK_FALSE(html.contains("lang=\"ts\""));
    CHECK(count_occurrences(html, "<script src=\"/static/widget.js\"></script>")
        == 1);
    CHECK(html.contains("(() => {\nconst n"));
    CHECK(html.contains("<script type=\"application/ld+json\">"
                        "{\"@type\":\"WebSite\"}</script>"));
    CHECK(html.contains("<script>window.__EARLY = true;</script>"));

    write_file(site / "src/pages/bad.html",
        "<wm-comp src=\"/base.html\" title=\"Bad\">"
        "<script lang=\"ts\">enum Mode { A, B }</script></wm-comp>\n");
    const auto bad_build = wm::build_site(opts);
    CHECK_FALSE(bad_build.has_value());
    if (!bad_build.has_value()) {
        CHECK(bad_build.error().message.contains("enum"));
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

    write_file(site / "src/pages/authors/index.html",
        "<wm-comp src=\"/base.html\" title=\"Authors\">"
        "<ul><wm-iter src=\"/blog\" depth=\"1\" group=\"author\" sep=\"\" "
        "sort=\"-item_count\">"
        "<li><wm-meta key=\"value\" /> (<wm-meta key=\"item_count\" />)</li>"
        "</wm-iter></ul></wm-comp>\n");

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

    write_file(site / "src/pages/[post]feeds.xml",
        "<feeds><wm-iter src=\"/blog\" depth=\"1\" accept=\"*.html\" "
        "ignore=\"index.html\" group=\"tags\">"
        "<feed name=\"<wm-meta key='slug' />\" />"
        "<wm-emit path=\"feeds/<wm-meta key='slug' />.xml\">"
        "<tag><wm-meta key=\"value\" /></tag>"
        "</wm-emit>"
        "</wm-iter></feeds>\n");

    write_file(site / "src/pages/[post]sitemap.xml",
        "<urls><wm-iter src=\".\" depth=\"0\" accept=\"*.html\">"
        "<u href=\"<wm-meta key='url' />\" />"
        "</wm-iter></urls>\n");

    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;
    opts.run_npm    = false;

    const auto built = wm::build_site(opts);
    REQUIRE(built.has_value());

    CHECK(read_all(out / "blog/a/index.html").contains("class=\"is-c\""));
    CHECK_FALSE(read_all(out / "blog/b/index.html").contains("class=\"is-c\""));

    CHECK(built->list_pages == 2);
    CHECK(read_all(out / "blog/index.html").contains("<p>1/2</p>"));
    CHECK(read_all(out / "blog/index.html").contains("<li>a</li>"));
    CHECK(read_all(out / "blog/2/index.html").contains("<li>c</li>"));

    const std::string authors = read_all(out / "authors/index.html");
    CHECK(authors.contains("<li>Ada, PhD (2)</li>"));
    CHECK(authors.contains("<li>Bob (1)</li>"));

    const std::string prod_idx = read_all(out / "products/index.html");
    CHECK(prod_idx.contains("Keyboard"));
    CHECK(prod_idx.contains("Mouse"));
    CHECK_FALSE(prod_idx.contains("Guide"));
    CHECK_FALSE(prod_idx.contains(".prod"));

    const std::string kb = read_all(out / "products/kb/index.html");
    CHECK(kb.contains("https://example.com/products/kb/"));
    CHECK(kb.contains("<style data-wm-scope="));
    CHECK(kb.contains("<h1 class=\"prod\" data-wm-"));
    CHECK(std::filesystem::exists(out / "products/ms/index.html"));
    CHECK_FALSE(std::filesystem::exists(out / "products/ebook/index.html"));

    const std::string sitemap = read_all(out / "sitemap.xml");
    CHECK(sitemap.contains("href=\"/products/kb/\""));
    CHECK(sitemap.contains("href=\"/products/ms/\""));
    CHECK(read_all(out / "feeds/cpp.xml") == "<tag>cpp</tag>");
    CHECK(read_all(out / "feeds/c.xml") == "<tag>c</tag>");

    write_file(site / "data/products.json",
        R"([{"id": "kb", "name": "Keyboard", "price": 120, "tags": ["hw"]}])");
    const auto rebuilt = wm::build_site(opts);
    REQUIRE(rebuilt.has_value());
    CHECK_FALSE(std::filesystem::exists(out / "products/ms/index.html"));
    CHECK(rebuilt->pruned_files >= 1);

    write_file(site / "data/products.json",
        R"([
          {"id": "kb", "name": "K1", "price": 10, "tags": ["hw"]},
          {"id": "kb", "name": "K2", "price": 20, "tags": ["hw"]}
        ])");
    const auto dup = wm::build_site(opts);
    CHECK_FALSE(dup.has_value());
    if (!dup.has_value()) {
        CHECK(dup.error().message.contains("Duplicate output path"));
    }

    write_file(site / "data/products.json",
        R"([{"id": "kb", "name": "Keyboard", "price": 120, "tags": ["hw"]}])");
    write_file(site / "src/pages/nested.html",
        "<wm-emit slug=\"outer\"><wm-emit slug=\"inner\">x</wm-emit>"
        "</wm-emit>\n");
    const auto nested = wm::build_site(opts);
    CHECK_FALSE(nested.has_value());
    if (!nested.has_value()) {
        CHECK(nested.error().message.contains("Nested <wm-emit>"));
    }
}

TEST_CASE(
    "post iter defaults to *.html and each src error prints resolved path")
{
    const TempDir root("wmake_test_post_default_and_paths");
    const auto site = root.path / "site";
    const auto out  = root.path / "out";

    write_file(site / "src/pages/blog/[each].html",
        "<h1><wm-meta key=\"title\" /></h1><wm-md />");
    write_file(site / "src/pages/blog/post.md",
        "---\ntitle: Hello\ndate: 2024-01-30\n---\nBody\n");
    write_file(site / "src/pages/[post]rss.xml",
        "<rss><wm-iter src=\"blog\" depth=\"1\">"
        "<item><title><wm-meta key=\"title\" /></title>"
        "<pubDate><wm-meta key=\"date\" format=\"rfc822\" /></pubDate></item>"
        "</wm-iter></rss>");

    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;

    const auto built = wm::build_site(opts);
    REQUIRE(built.has_value());
    CHECK(built->warnings.empty());
    const std::string rss = read_all(out / "rss.xml");
    CHECK(rss.contains("<title>Hello</title>"));
    CHECK(rss.contains("<pubDate>Tue, 30 Jan 2024 00:00:00 GMT</pubDate>"));

    write_file(site / "src/pages/docs/[each].html",
        "---\nsrc: content/missing-docs\n---\n<wm-md />");
    const auto missing = wm::build_site(opts);
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error().message.contains("relative to project root"));
    CHECK(missing.error().message.contains("content"));
}

TEST_CASE("route conflicts, missing [each].html, invalid slugs, and 404.html")
{
    SUBCASE("404.html stays at root and duplicate slugs fail")
    {
        const TempDir root("wmake_test_routes_404_slug");
        const auto site = root.path / "site";
        const auto out  = root.path / "out";

        write_file(site / "src/pages/index.html", "<h1>Home</h1>");
        write_file(site / "src/pages/404.html",
            "<h1>404 <wm-meta key=\"url\" /></h1>");
        write_file(site / "src/pages/a.html", "---\nslug: shared\n---\nA");
        write_file(site / "src/pages/b.html", "---\nslug: shared\n---\nB");

        wm::BuildOptions opts;
        opts.input_dir  = site;
        opts.output_dir = out;
        opts.run_npm    = false;

        CHECK_FALSE(wm::build_site(opts).has_value());

        std::filesystem::remove(site / "src/pages/b.html");
        REQUIRE(wm::build_site(opts).has_value());
        CHECK(std::filesystem::exists(out / "404.html"));
        CHECK_FALSE(std::filesystem::exists(out / "404/index.html"));
        CHECK(read_all(out / "404.html").contains("/404.html"));

        write_file(site / "src/pages/bad.html", "---\nslug: a/b\n---\nX");
        CHECK_FALSE(wm::build_site(opts).has_value());

        write_file(site / "src/pages/bad.html", "---\nslug: ..\n---\nX");
        CHECK_FALSE(wm::build_site(opts).has_value());

        write_file(site / "src/pages/bad.html", "---\nslug: \n---\nX");
        CHECK_FALSE(wm::build_site(opts).has_value());
    }

    SUBCASE("index.html and [list].html cannot coexist")
    {
        const TempDir root("wmake_test_index_list_conflict");
        const auto site = root.path / "site";
        const auto out  = root.path / "out";

        write_file(site / "src/pages/blog/index.html", "<h1>Idx</h1>");
        write_file(site / "src/pages/blog/[list].html", "<h1>List</h1>");

        wm::BuildOptions opts;
        opts.input_dir  = site;
        opts.output_dir = out;
        opts.run_npm    = false;

        CHECK_FALSE(wm::build_site(opts).has_value());
    }

    SUBCASE("markdown file without [each].html fails the build")
    {
        const TempDir root("wmake_test_missing_each");
        const auto site = root.path / "site";
        const auto out  = root.path / "out";

        write_file(site / "src/pages/index.html", "<h1>Home</h1>");
        write_file(
            site / "src/pages/notes/orphan.md", "---\ntitle: Hi\n---\nBody\n");

        wm::BuildOptions opts;
        opts.input_dir  = site;
        opts.output_dir = out;
        opts.run_npm    = false;

        CHECK_FALSE(wm::build_site(opts).has_value());
    }
}

TEST_CASE("wmake CLI subcommands: skill, init, build -i default -o, --drafts")
{
    const TempDir root("wmake_test_cli");
    const auto cwd  = root.path / "cwd";
    const auto site = root.path / "site";
    const auto alt  = root.path / "alt-out";
    std::filesystem::create_directories(cwd);

    const std::string bin = WMAKE_BIN_PATH;

    const auto skill_out = wm::run_command_capture(cwd, { bin, "skill" });
    REQUIRE(skill_out.has_value());
    CHECK(*skill_out == wm::embedded_skill());

    const auto init_res = wm::run_command(cwd,
        { bin, "init", site.string(), "-y", "-t", "minimal", "--title",
            "CLI Test", "--url", "https://cli.test" });
    REQUIRE(init_res.has_value());

    write_file(site / "src/pages/blog/[each].html", "<wm-md />");
    write_file(site / "src/pages/blog/pub.md", "---\ntitle: P\n---\nPub\n");
    write_file(site / "src/pages/blog/wip.md",
        "---\ntitle: W\ndraft: true\n---\nDraft\n");

    const auto default_out_res = wm::run_command(
        cwd, { bin, "build", "-i", site.string(), "--no-npm" });
    REQUIRE(default_out_res.has_value());
    CHECK(std::filesystem::exists(site / "out/index.html"));
    CHECK(std::filesystem::exists(site / "out/blog/pub/index.html"));
    CHECK_FALSE(std::filesystem::exists(site / "out/blog/wip/index.html"));
    CHECK_FALSE(std::filesystem::exists(cwd / "out"));

    const auto drafts_res = wm::run_command(cwd,
        { bin, "-i", site.string(), "-o", alt.string(), "--drafts",
            "--no-npm" });
    REQUIRE(drafts_res.has_value());
    CHECK(std::filesystem::exists(alt / "index.html"));
    CHECK(std::filesystem::exists(alt / "blog/wip/index.html"));
}

TEST_CASE("static/ root copy, H1/HTML title fallback, smart typography, "
          "strip_prefix, and --allow-root")
{
    const TempDir root("wmake_test_monorepo_static_docs");
    const auto docs_dir = root.path / "docs";
    const auto site     = root.path / "www";
    const auto out      = root.path / "www/out";

    write_file(root.path / "CHANGELOG.txt", "v0.2.0 notes\n");
    write_file(docs_dir / "02_Sessions.md",
        "# Managing Sessions\n\nUse \"smart\" quotes --- and ellipses...\n");
    write_file(
        docs_dir / "01_Install.md", "# Installation Guide\n\nPlain body.\n");
    write_file(docs_dir / "03_Custom.md",
        "---\ntitle: Explicit Title\nslug: custom-slug\nsmart: false\n---\n"
        "# Ignored H1\n\nKeep \"straight\" quotes.\n");

    write_file(site / "static/CNAME", "example.test\n");
    write_file(site / "static/.nojekyll", "");
    write_file(site / "src/comp/base.html",
        "<html><head><title><wm-meta key=\"title\" /></title></head>"
        "<body><wm-comp-body /></body></html>");
    write_file(site / "src/pages/index.html",
        "<wm-comp src=\"/base.html\" title=\"Home Page\">"
        "<pre><wm-fetch src=\"../CHANGELOG.txt\" /></pre>"
        "</wm-comp>");
    write_file(site / "src/pages/docs/[each].html",
        "---\n"
        "src: ../docs\n"
        "strip_prefix: true\n"
        "smart: true\n"
        "---\n"
        "<h1><wm-meta key=\"title\" /></h1>"
        "<wm-if cond=\"exist\" key=\"prev_url\">"
        "P:<wm-meta key=\"prev_url\" />|<wm-meta key=\"prev_title\" /></wm-if>"
        "<wm-if cond=\"exist\" key=\"next_url\">"
        "N:<wm-meta key=\"next_url\" />|<wm-meta key=\"next_title\" /></wm-if>"
        "<wm-md />");
    write_file(site / "src/pages/[post]sitemap.xml",
        "<map><wm-iter src=\".\" depth=\"0\">"
        "[<wm-meta key=\"url\" />=<wm-meta key=\"title\" default=\"\" />]"
        "</wm-iter></map>");

    wm::BuildOptions opts;
    opts.input_dir  = site;
    opts.output_dir = out;
    opts.run_npm    = false;

    // Without --allow-root, reading ../docs and ../CHANGELOG.txt must fail.
    CHECK_FALSE(wm::build_site(opts).has_value());

    opts.extra_roots = { ".." };
    const auto built = wm::build_site(opts);
    REQUIRE(built.has_value());
    CHECK(built->warnings.empty());

    CHECK(read_all(out / "CNAME") == "example.test\n");
    CHECK(std::filesystem::exists(out / ".nojekyll"));
    CHECK(read_all(out / "index.html").contains("v0.2.0 notes"));

    REQUIRE(std::filesystem::exists(out / "docs/install/index.html"));
    REQUIRE(std::filesystem::exists(out / "docs/sessions/index.html"));
    REQUIRE(std::filesystem::exists(out / "docs/custom-slug/index.html"));

    const std::string sessions = read_all(out / "docs/sessions/index.html");
    CHECK(sessions.contains("<h1>Managing Sessions</h1>"));
    CHECK(sessions.contains("P:/docs/install/|Installation Guide"));
    CHECK(sessions.contains("N:/docs/custom-slug/|Explicit Title"));
    CHECK(sessions.contains("\xE2\x80\x9Csmart\xE2\x80\x9D"));
    CHECK(sessions.contains("\xE2\x80\x94"));
    CHECK(sessions.contains("\xE2\x80\xA6"));

    const std::string custom = read_all(out / "docs/custom-slug/index.html");
    CHECK(custom.contains("<h1>Explicit Title</h1>"));
    CHECK(custom.contains("&quot;straight&quot;"));

    const std::string sitemap = read_all(out / "sitemap.xml");
    CHECK(sitemap.contains("[/=Home Page]"));
    CHECK(sitemap.contains("[/docs/sessions/=Managing Sessions]"));

    // static/ collision with a page route must fail loudly.
    write_file(site / "static/index.html", "conflict");
    const auto conflict = wm::build_site(opts);
    REQUIRE_FALSE(conflict.has_value());
    CHECK(conflict.error().message.contains("Duplicate output path"));
}
