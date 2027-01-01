#include "test_helpers.h"
#include "wmake.h"

#include <doctest/doctest.h>
#include <httplib.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

using wm::test::make_doc;
using wm::test::set_test_env;
using wm::test::TempDir;
using wm::test::unset_test_env;
using wm::test::write_file;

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

        CHECK(rendered->contains("<title>Post Title</title>"));
        CHECK(rendered->contains("content=\"Post Desc\""));
        CHECK(rendered->contains("<link rel=\"stylesheet\" href=\"/a.css\">"));
        CHECK(rendered->contains("<nav>wmake</nav>"));
        CHECK(
            rendered->contains("<main><article><p>Body</p></article></main>"));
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
        CHECK(cycle_err.error().contains("a.html -> b.html -> a.html"));

        const auto err_in_page = wm::render_html_template(
            "<html>\n<body>\n  <wm-if cond=\"bad\" type=\"env\" "
            "key=\"X\">x</wm-if>\n</body>\n</html>",
            ctx);
        REQUIRE_FALSE(err_in_page.has_value());
        CHECK(err_in_page.error().contains("src/pages/index.html:3:3:"));
        CHECK(err_in_page.error().contains("> 3 |"));
        CHECK(err_in_page.error().contains("^^^"));
        CHECK(err_in_page.error().contains("hint:"));

        const auto err_in_comp
            = wm::render_html_template("<wm-comp src=\"/broken.html\" />", ctx);
        REQUIRE_FALSE(err_in_comp.has_value());
        CHECK(err_in_comp.error().contains("src/comp/broken.html:2:3:"));
        CHECK(err_in_comp.error().contains("expected src/comp/nope.html"));
        CHECK(err_in_comp.error().contains("> 2 |"));

        const auto warn_in_comp
            = wm::render_html_template("<wm-comp src=\"/warn.html\" />", ctx);
        REQUIRE(warn_in_comp.has_value());
        REQUIRE(warnings.size() == 1);
        CHECK(warnings[0].contains("src/comp/warn.html:2:3:"));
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
        CHECK(bad_iter_attr.error().contains("Unknown attribute 'types'"));
        CHECK(bad_iter_attr.error().contains("Did you mean 'type'?"));

        const auto bad_tag
            = wm::render_html_template("<wm-mets key=\"title\" />", ctx);
        REQUIRE_FALSE(bad_tag.has_value());
        CHECK(bad_tag.error().contains("Unknown tag <wm-mets>"));
        CHECK(bad_tag.error().contains("Did you mean <wm-meta>?"));

        const auto bad_iter_type = wm::render_html_template(
            "<wm-iter type=\"posts\">x</wm-iter>", ctx);
        REQUIRE_FALSE(bad_iter_type.has_value());
        CHECK(bad_iter_type.error().contains("Invalid type 'posts'"));

        const auto bad_group_sort = wm::render_html_template(
            "<wm-iter group=\"tags\" sort=\"-item_counts\">x</wm-iter>", ctx);
        REQUIRE_FALSE(bad_group_sort.has_value());
        CHECK(bad_group_sort.error().contains("Did you mean '-item_count'?"));

        const auto bad_split_sort = wm::render_html_template(
            "<wm-iter type=\"split\" key=\"tags\" sort=\"-values\">x</wm-iter>",
            ctx);
        REQUIRE_FALSE(bad_split_sort.has_value());
        CHECK(bad_split_sort.error().contains("Did you mean '-value'?"));

        const auto bad_depth = wm::render_html_template(
            "<wm-iter depth=\"abc\">x</wm-iter>", ctx);
        REQUIRE_FALSE(bad_depth.has_value());
        CHECK(bad_depth.error().contains("Invalid value 'abc' for 'depth'"));

        const auto bad_meta_type = wm::render_html_template(
            "<wm-meta key=\"title\" type=\"pages\" />", ctx);
        REQUIRE_FALSE(bad_meta_type.has_value());
        CHECK(bad_meta_type.error().contains("Invalid type 'pages'"));

        const auto bad_raw = wm::render_html_template(
            "<wm-meta key=\"title\" raw=\"yes\" />", ctx);
        REQUIRE_FALSE(bad_raw.has_value());
        CHECK(bad_raw.error().contains("Invalid value 'yes' for 'raw'"));

        const auto bad_toc
            = wm::render_html_template("<wm-toc min=\"4\" max=\"2\" />", ctx);
        REQUIRE_FALSE(bad_toc.has_value());
        CHECK(bad_toc.error().contains("greater than max"));

        const auto bad_else
            = wm::render_html_template("<wm-else>x</wm-else>", ctx);
        REQUIRE_FALSE(bad_else.has_value());
        CHECK(bad_else.error().contains("only be used inside <wm-if>"));

        const auto bad_slot
            = wm::render_html_template("<wm-slot name=\"a\">x</wm-slot>", ctx);
        REQUIRE_FALSE(bad_slot.has_value());
        CHECK(bad_slot.error().contains(
            "only be used directly inside <wm-comp>"));

        const auto missing_val = wm::render_html_template(
            "<wm-if cond=\"eq\" type=\"env\" key=\"X\">x</wm-if>", ctx);
        REQUIRE_FALSE(missing_val.has_value());
        CHECK(missing_val.error().contains("requires a 'value' attribute"));

        const auto warn_exist_val = wm::render_html_template(
            "<wm-if cond=\"exist\" type=\"env\" key=\"X\" value=\"1\">x"
            "</wm-if>",
            ctx);
        REQUIRE(warn_exist_val.has_value());
        REQUIRE(warnings.size() == 1);
        CHECK(warnings[0].contains("is ignored"));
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
    CHECK(failed.error().contains("src/pages/index.html:2:1:"));

    write_file(root.path / "secret.txt", "top-secret");
    const auto site_dir = root.path / "site";
    std::filesystem::create_directories(site_dir);
    const wm::RenderContext site_ctx { docs, comps, ".", nullptr, nullptr,
        wm::ESCAPE_HTML, "src/pages/index.html", site_dir };

    const auto traversal = wm::render_html_template(
        "<wm-fetch src=\"../secret.txt\" default=\"nope\" />", site_ctx);
    REQUIRE_FALSE(traversal.has_value());
    CHECK(traversal.error().contains("escapes the site root"));

    srv.stop();
    srv_thread.join();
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
    CHECK(warnings[0].contains(
        "sort key 'order' is missing on 1/5 matched items"));

    warnings.clear();
    const auto missing_all = wm::render_html_template(
        "<wm-iter sort=\"date\"><wm-meta key=\"title\" />,</wm-iter>", ctx);
    REQUIRE(missing_all.has_value());
    REQUIRE(warnings.size() == 1);
    CHECK(warnings[0].contains(
        "sort key 'date' is missing on 5/5 matched items"));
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

    const auto cond_res = wm::render_html_template(
        "<wm-if cond=\"exist\" key=\"title\">T</wm-if>"
        "<wm-if cond=\"gt\" key=\"order\" value=\"9\">GT</wm-if>"
        "<wm-if cond=\"gt\" key=\"score\" value=\"-5\">NEG_GT</wm-if>"
        "<wm-if cond=\"lte\" key=\"order\" value=\"10\">LTE</wm-if>",
        ctx);
    REQUIRE(cond_res.has_value());
    CHECK(*cond_res == "TGTNEG_GTLTE");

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

    const auto bad_quotes = wm::render_html_template(
        "<wm-iter>\n"
        "  <div class=\"n<wm-if cond=\"eq\" key=\"first\" "
        "value=\"true\">a</wm-if>\"></div>\n"
        "</wm-iter>\n",
        ctx);
    REQUIRE_FALSE(bad_quotes.has_value());
    CHECK(bad_quotes.error().contains("quote collision"));
    CHECK(bad_quotes.error().contains("src/pages/docs/index.html:2:"));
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
    CHECK(escape_err.error().contains("escapes the site root"));

    write_file(site / "data/edge.json",
        R"([
          {"txt": "a\"b\\c\n\u0041", "num": -12.5, "flag": true, "empty": null},
          {"txt": "plain", "num": 0, "flag": false}
        ])");
    const auto edge = wm::render_html_template(
        "<wm-iter type=\"json\" src=\"data/edge.json\">"
        "<wm-meta key=\"txt\" raw=\"true\" />|<wm-meta key=\"num\" />|"
        "<wm-meta key=\"flag\" />|<wm-meta key=\"empty\" default=\"nil\" />;"
        "</wm-iter>",
        ctx);
    REQUIRE(edge.has_value());
    CHECK(*edge == "a\"b\\c\nA|-12.5|true|nil;plain|0|false|nil;");

    write_file(site / "data/bad.json", "{ broken");
    CHECK_FALSE(wm::render_html_template(
        "<wm-iter type=\"json\" src=\"data/bad.json\">x</wm-iter>", ctx)
            .has_value());

    write_file(site / "data/obj.json", R"({"not_array": 123})");
    CHECK_FALSE(wm::render_html_template(
        "<wm-iter type=\"json\" src=\"data/obj.json\">x</wm-iter>", ctx)
            .has_value());
    CHECK_FALSE(wm::render_html_template(
        "<wm-iter type=\"json\" src=\"data/obj.json\" key=\"not_array\">x"
        "</wm-iter>",
        ctx)
            .has_value());

    srv.stop();
    srv_thread.join();
}

TEST_CASE("date format, negated conds, missing warnings, escaped quotes, "
          "strip frontmatter, and fetch caching")
{
    const TempDir root("wmake_test_report_features");
    const auto site = root.path / "site";

    write_file(site / "content/resume.md",
        "---\ntitle: Resume\ndate: 2024-01-30\n---\n# Jane Doe\nBody text.\n");

    std::atomic<int> hits { 0 };
    httplib::Server srv;
    srv.Get("/feed.txt", [&](const httplib::Request&, httplib::Response& res) {
        const int n = ++hits;
        res.set_content("payload-" + std::to_string(n), "text/plain");
    });
    srv.Get("/items.json", [&](const httplib::Request&, httplib::Response& res) {
        const int n = ++hits;
        res.set_content(
            R"([{"name":"a","rank":2},{"name":"b"},{"name":"c","rank":1,"hits":)"
                + std::to_string(n) + "}]",
            "application/json");
    });
    const int port = srv.bind_to_any_port("127.0.0.1");
    REQUIRE(port > 0);
    std::jthread srv_thread([&] { srv.listen_after_bind(); });

    const std::vector<wm::MarkdownDoc> docs {
        make_doc("blog/a.md",
            { { "title", "Alpha" }, { "date", "2024-01-30T00:00:00+03:00" },
                { "tags", "cpp, web" } }),
        make_doc("blog/b.md", { { "title", "Beta" }, { "tags", "rust" } }),
    };
    const wm::ComponentMap comps {
        { "wrap.html",
            "<h1 title=\"<wm-meta key='t' />\"><wm-meta key=\"t\" /></h1>" },
    };

    SUBCASE("wm-meta format and invalid date errors")
    {
        const wm::RenderContext ctx { docs, comps, "blog", &docs[0], nullptr,
            wm::ESCAPE_HTML, "src/pages/blog/[each].html", site };
        const auto ok = wm::render_html_template(
            "<time datetime=\"<wm-meta key='date' format='iso' />\">"
            "<wm-meta key=\"date\" format=\"%b %-d, %Y\" /></time>"
            "<pubDate><wm-meta key=\"date\" format=\"rfc822\" /></pubDate>"
            "<wm-meta key=\"missing\" default=\"\" format=\"%Y\" />",
            ctx);
        REQUIRE(ok.has_value());
        CHECK(*ok
            == "<time datetime=\"2024-01-29T21:00:00Z\">Jan 30, 2024</time>"
               "<pubDate>Mon, 29 Jan 2024 21:00:00 GMT</pubDate>");

        const auto bad = wm::render_html_template(
            "<wm-meta key=\"title\" format=\"rfc822\" />", ctx);
        REQUIRE_FALSE(bad.has_value());
        CHECK(bad.error().contains("Invalid date"));
    }

    SUBCASE("nmatch, ncontains, and missing-key warning on negated wm-if")
    {
        std::vector<std::string> warnings;
        const wm::RenderContext ctx { docs, comps, "blog", &docs[0], &warnings,
            wm::ESCAPE_HTML, "src/pages/blog/[each].html", site };

        const auto res = wm::render_html_template(
            "<wm-if cond=\"nmatch\" key=\"url\" value=\"/, /blog/, /uses/\">"
            "H1</wm-if>"
            "<wm-if cond=\"nmatch\" key=\"url\" value=\"/blog/*\">NO</wm-if>"
            "<wm-if cond=\"ncontains\" key=\"tags\" value=\"rust\">NR</wm-if>"
            "<wm-if cond=\"ncontains\" key=\"tags\" value=\"cpp\">NC</wm-if>"
            "<wm-if cond=\"eq\" key=\"draft\" value=\"true\">D</wm-if>"
            "<wm-if cond=\"neq\" key=\"nonexistent\" value=\"/\">W</wm-if>",
            ctx);
        REQUIRE(res.has_value());
        CHECK(*res == "H1NRW");
        REQUIRE(warnings.size() == 1);
        CHECK(warnings[0].contains("key 'nonexistent' is not set"));
    }

    SUBCASE("escaped quotes inside attribute wm tags")
    {
        const wm::RenderContext ctx { docs, comps, "blog", &docs[0], nullptr,
            wm::ESCAPE_HTML, "src/pages/blog/[each].html", site };

        const auto escaped = wm::render_html_template(
            "<wm-comp src=\"/wrap.html\" "
            "t=\"<wm-if cond=\\\"exist\\\" key=\\\"title\\\">"
            "<wm-meta key=\\\"title\\\" /></wm-if>\" />"
            "<a href=\"<wm-meta key=\\\"url\\\" />\">go</a>"
            "<b data-x='<wm-meta key=\\'slug\\' />'>s</b>",
            ctx);
        REQUIRE(escaped.has_value());
        CHECK(*escaped
            == "<h1 title=\"Alpha\">Alpha</h1>"
               "<a href=\"/blog/a.html\">go</a>"
               "<b data-x='a'>s</b>");
    }

    SUBCASE("wm-iter sort missing modes, zero-match warning, and post default")
    {
        std::vector<std::string> warnings;
        const wm::RenderContext ctx { docs, comps, "blog", nullptr, &warnings,
            wm::ESCAPE_HTML, "src/pages/blog/index.html", site };

        const auto last_quiet = wm::render_html_template(
            "<wm-iter sort=\"-date\" missing=\"last\">"
            "<wm-meta key=\"title\" />,</wm-iter>",
            ctx);
        REQUIRE(last_quiet.has_value());
        CHECK(*last_quiet == "Alpha,Beta,");
        CHECK(warnings.empty());

        const auto first_quiet = wm::render_html_template(
            "<wm-iter sort=\"-date\" missing=\"first\">"
            "<wm-meta key=\"title\" />,</wm-iter>",
            ctx);
        REQUIRE(first_quiet.has_value());
        CHECK(*first_quiet == "Beta,Alpha,");
        CHECK(warnings.empty());

        const auto skip_quiet = wm::render_html_template(
            "<wm-iter sort=\"-date\" missing=\"skip\">"
            "<wm-meta key=\"title\" />,</wm-iter>",
            ctx);
        REQUIRE(skip_quiet.has_value());
        CHECK(*skip_quiet == "Alpha,");
        CHECK(warnings.empty());

        const auto empty_res = wm::render_html_template(
            "<wm-iter src=\"nope\"><wm-meta key=\"title\" /></wm-iter>", ctx);
        REQUIRE(empty_res.has_value());
        CHECK(empty_res->empty());
        REQUIRE(warnings.size() == 1);
        CHECK(warnings[0].contains("matched 0 items"));
        CHECK(warnings[0].contains("relative to src/pages/"));

        warnings.clear();
        const std::vector<wm::MarkdownDoc> post_docs {
            make_doc("blog/a.html", { { "title", "A" } }),
        };
        wm::RenderContext post_ctx { post_docs, comps, "blog", nullptr,
            &warnings, wm::ESCAPE_HTML, "src/pages/blog/[post]rss.xml", site };
        post_ctx.phase      = wm::RENDER_POST;
        const auto post_res = wm::render_html_template(
            "<wm-iter><wm-meta key=\"title\" /></wm-iter>", post_ctx);
        REQUIRE(post_res.has_value());
        CHECK(*post_res == "A");
        CHECK(warnings.empty());
    }

    SUBCASE("wm-fetch strip frontmatter, resolved path errors, cached, offline")
    {
        wm::RenderContext ctx { docs, comps, ".", nullptr, nullptr,
            wm::ESCAPE_NONE, "src/pages/llms.txt", site };

        const auto stripped = wm::render_html_template(
            "<wm-fetch src=\"/content/resume.md\" strip=\"frontmatter\" />",
            ctx);
        REQUIRE(stripped.has_value());
        CHECK(*stripped == "# Jane Doe\nBody text.\n");

        const auto missing_file = wm::render_html_template(
            "<wm-fetch src=\"content/missing.md\" />", ctx);
        REQUIRE_FALSE(missing_file.has_value());
        CHECK(missing_file.error().contains("relative to project root"));

        const std::string feed_url
            = "http://127.0.0.1:" + std::to_string(port) + "/feed.txt";
        const std::string tpl
            = "<wm-fetch src=\"" + feed_url + "\" cached=\"3600\" />";

        const auto first = wm::render_html_template(tpl, ctx);
        REQUIRE(first.has_value());
        CHECK(*first == "payload-1");
        CHECK(hits.load() == 1);

        const auto second = wm::render_html_template(tpl, ctx);
        REQUIRE(second.has_value());
        CHECK(*second == "payload-1");
        CHECK(hits.load() == 1);

        const std::string json_url
            = "http://127.0.0.1:" + std::to_string(port) + "/items.json";
        const std::string json_tpl = "<wm-iter type=\"json\" src=\"" + json_url
            + "\" cached=\"3600\" sort=\"rank\" missing=\"last\">"
              "<wm-meta key=\"name\" />,</wm-iter>";
        const auto j1 = wm::render_html_template(json_tpl, ctx);
        REQUIRE(j1.has_value());
        CHECK(*j1 == "c,a,b,");
        CHECK(hits.load() == 2);

        const auto j2 = wm::render_html_template(json_tpl, ctx);
        REQUIRE(j2.has_value());
        CHECK(*j2 == "c,a,b,");
        CHECK(hits.load() == 2);

        srv.stop();
        srv_thread.join();

        ctx.offline       = true;
        const auto off_ok = wm::render_html_template(tpl, ctx);
        REQUIRE(off_ok.has_value());
        CHECK(*off_ok == "payload-1");

        const auto off_miss = wm::render_html_template(
            "<wm-fetch src=\"http://127.0.0.1:1/uncached.txt\" "
            "default=\"fallback\" />",
            ctx);
        REQUIRE(off_miss.has_value());
        CHECK(*off_miss == "fallback");

        const auto off_err = wm::render_html_template(
            "<wm-fetch src=\"http://127.0.0.1:1/uncached.txt\" />", ctx);
        REQUIRE_FALSE(off_err.has_value());
        CHECK(off_err.error().contains("Offline mode"));
        return;
    }

    SUBCASE("plain script warns on TypeScript syntax or invalid JS")
    {
        std::vector<std::string> warnings;
        const wm::RenderContext ctx { docs, comps, ".", nullptr, &warnings,
            wm::ESCAPE_HTML, "src/pages/index.html", site };

        const auto ts_bare = wm::render_html_template(
            "<html><body>\n"
            "<script>\n"
            "function randomChar(): string { return 'x'; }\n"
            "</script>\n"
            "</body></html>",
            ctx);
        REQUIRE(ts_bare.has_value());
        REQUIRE(warnings.size() == 1);
        CHECK(warnings[0].contains("src/pages/index.html:3:"));
        CHECK(warnings[0].contains("lang=\"ts\""));

        warnings.clear();
        const auto ts_ok = wm::render_html_template(
            "<html><body>\n"
            "<script lang=\"ts\">\n"
            "function randomChar(): string { return 'x'; }\n"
            "</script>\n"
            "<script type=\"application/ld+json\">{\"@type\":\"WebSite\"}</"
            "script>\n"
            "</body></html>",
            ctx);
        REQUIRE(ts_ok.has_value());
        CHECK(warnings.empty());

        const auto js_bad = wm::render_html_template(
            "<html><body><script>const broken = (((;</script></body></html>",
            ctx);
        REQUIRE(js_bad.has_value());
        REQUIRE(warnings.size() == 1);
        CHECK(warnings[0].contains("JavaScript syntax error"));
    }

    SUBCASE("style inline, svg style, module script, and emit path bounds")
    {
        wm::EmittedCollector emitted;
        wm::RenderContext ctx { docs, comps, "blog", nullptr, nullptr,
            wm::ESCAPE_HTML, "src/pages/blog/index.html", site };
        ctx.emitted = &emitted;

        const auto asset_res = wm::render_html_template(
            "<html><head></head><body>"
            "<style inline>.in { color: red; }</style>"
            "<svg><style>.s { fill: blue; }</style></svg>"
            "<script type=\"module\">import { x } from './m.js'; "
            "console.log(x);</script>"
            "<wm-emit path=\"/abs/out.txt\">ok</wm-emit>"
            "</body></html>",
            ctx);
        REQUIRE(asset_res.has_value());
        CHECK(asset_res->contains("<style>.in { color: red; }</style>"));
        CHECK(asset_res->contains(
            "<svg><style>.s { fill: blue; }</style></svg>"));
        CHECK(asset_res->contains(
            "<script type=\"module\">import { x } from './m.js';"));
        CHECK_FALSE(asset_res->contains("(() => {"));
        REQUIRE(emitted.files.size() == 1);
        CHECK(emitted.files[0].out_rel.generic_string() == "abs/out.txt");
        CHECK(emitted.files[0].content == "ok");

        CHECK_FALSE(wm::render_html_template(
            "<wm-emit path=\"../escape.txt\">nope</wm-emit>", ctx)
                .has_value());
    }

    srv.stop();
    srv_thread.join();
}

TEST_CASE("fetch_url_cached handles TTL expiry, offline stale hits, and "
          "concurrent deduplication")
{
    const TempDir root("wmake_test_fetch_cache");
    const auto cache_dir = root.path / ".wmake-cache";

    std::atomic<int> hits { 0 };
    std::atomic<int> slow_hits { 0 };
    httplib::Server srv;
    srv.Get("/ttl.txt", [&](const httplib::Request&, httplib::Response& res) {
        const int n = ++hits;
        res.set_content("v" + std::to_string(n), "text/plain");
    });
    srv.Get("/slow.txt", [&](const httplib::Request&, httplib::Response& res) {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        const int n = ++slow_hits;
        res.set_content("shared-" + std::to_string(n), "text/plain");
    });
    const int port = srv.bind_to_any_port("127.0.0.1");
    REQUIRE(port > 0);
    std::jthread srv_thread([&] { srv.listen_after_bind(); });

    const std::string ttl_url
        = "http://127.0.0.1:" + std::to_string(port) + "/ttl.txt";
    const auto r1 = wm::fetch_url_cached(ttl_url, cache_dir, 60, false);
    REQUIRE(r1.has_value());
    CHECK(*r1 == "v1");
    CHECK(hits.load() == 1);

    const auto r2 = wm::fetch_url_cached(ttl_url, cache_dir, 60, false);
    REQUIRE(r2.has_value());
    CHECK(*r2 == "v1");
    CHECK(hits.load() == 1);

    for (const auto& entry : std::filesystem::directory_iterator(cache_dir)) {
        if (entry.path().extension() == ".cache") {
            const auto old_time = std::filesystem::last_write_time(entry.path())
                - std::chrono::seconds(120);
            std::filesystem::last_write_time(entry.path(), old_time);
        }
    }

    const auto offline_stale
        = wm::fetch_url_cached(ttl_url, cache_dir, 60, true);
    REQUIRE(offline_stale.has_value());
    CHECK(*offline_stale == "v1");
    CHECK(hits.load() == 1);

    const auto refreshed = wm::fetch_url_cached(ttl_url, cache_dir, 60, false);
    REQUIRE(refreshed.has_value());
    CHECK(*refreshed == "v2");
    CHECK(hits.load() == 2);

    const std::string slow_url
        = "http://127.0.0.1:" + std::to_string(port) + "/slow.txt";
    std::vector<std::string> results(4);
    {
        std::vector<std::jthread> workers;
        for (std::size_t i = 0; i < results.size(); ++i) {
            workers.emplace_back([&, i] {
                auto r = wm::fetch_url_cached(slow_url, cache_dir, 60, false);
                if (r.has_value()) {
                    results[i] = *r;
                }
            });
        }
    }
    CHECK(slow_hits.load() == 1);
    for (const std::string& val : results) {
        CHECK(val == "shared-1");
    }

    srv.stop();
    srv_thread.join();
}

TEST_CASE("wm-exec, HTTP headers on fetch/json, and wm-iter require")
{
    const TempDir root("wmake_test_exec_headers_require");
    const auto site = root.path / "site";
    std::filesystem::create_directories(site);

    httplib::Server srv;
    srv.Get("/headers.txt",
        [](const httplib::Request& req, httplib::Response& res) {
            res.set_content(req.get_header_value("Accept") + "|"
                    + req.get_header_value("Authorization"),
                "text/plain");
        });
    srv.Get("/releases.json",
        [](const httplib::Request& req, httplib::Response& res) {
            if (req.get_header_value("X-Api-Key") != "secret-key") {
                res.status = 403;
                return;
            }
            res.set_content(R"({"assets":[{"name":"linux"},{"name":"macos"}]})",
                "application/json");
        });
    const int port = srv.bind_to_any_port("127.0.0.1");
    REQUIRE(port > 0);
    std::jthread srv_thread([&] { srv.listen_after_bind(); });
    struct ServerGuard {
        httplib::Server& s;
        ~ServerGuard() { s.stop(); }
    } srv_guard { srv };

    const std::vector<wm::MarkdownDoc> docs {
        make_doc("blog/a.md", { { "title", "A" }, { "tags", "cpp, rust" } }),
        make_doc("blog/b.md", { { "title", "B" }, { "tags", "cpp" } }),
    };
    const wm::ComponentMap comps;
    const wm::EnvMap dotenv { { "API_KEY", "secret-key" } };

    SUBCASE("custom HTTP headers on wm-fetch and wm-iter type=json")
    {
        wm::RenderContext ctx { docs, comps, ".", nullptr, nullptr,
            wm::ESCAPE_NONE, "src/pages/index.html", site };
        ctx.dotenv = &dotenv;

        const std::string h_url
            = "http://127.0.0.1:" + std::to_string(port) + "/headers.txt";
        const auto fetched = wm::render_html_template("<wm-fetch src=\"" + h_url
                + "\" headers=\"Accept: text/plain; Authorization: Bearer "
                  "<wm-getenv key='API_KEY' />\" />",
            ctx);
        REQUIRE(fetched.has_value());
        CHECK(*fetched == "text/plain|Bearer secret-key");

        const std::string j_url
            = "http://127.0.0.1:" + std::to_string(port) + "/releases.json";
        const auto j_ok
            = wm::render_html_template("<wm-iter type=\"json\" src=\"" + j_url
                    + "\" key=\"assets\" require=\"2\" "
                      "headers=\"X-Api-Key: <wm-getenv key='API_KEY' />\">"
                      "<wm-meta key=\"name\" />,</wm-iter>",
                ctx);
        REQUIRE(j_ok.has_value());
        CHECK(*j_ok == "linux,macos,");

        const auto bad_hdr = wm::render_html_template(
            "<wm-fetch src=\"" + h_url + "\" headers=\"InvalidHeader\" />",
            ctx);
        REQUIRE_FALSE(bad_hdr.has_value());
    }

    SUBCASE("wm-iter require fails loudly across files, split, group, and json")
    {
        const wm::RenderContext ctx { docs, comps, "blog", &docs[0], nullptr,
            wm::ESCAPE_HTML, "src/pages/blog/index.html", site };

        CHECK(wm::render_html_template(
            "<wm-iter require=\"2\"><wm-meta key=\"title\" /></wm-iter>", ctx)
                .has_value());
        CHECK_FALSE(wm::render_html_template(
            "<wm-iter require=\"3\"><wm-meta key=\"title\" /></wm-iter>", ctx)
                .has_value());

        CHECK(wm::render_html_template("<wm-iter group=\"tags\" require=\"2\">"
                                       "<wm-meta key=\"value\" /></wm-iter>",
            ctx)
                .has_value());
        CHECK_FALSE(
            wm::render_html_template("<wm-iter group=\"tags\" require=\"3\">"
                                     "<wm-meta key=\"value\" /></wm-iter>",
                ctx)
                .has_value());

        CHECK(wm::render_html_template(
            "<wm-iter type=\"split\" key=\"tags\" require=\"2\">"
            "<wm-meta key=\"value\" /></wm-iter>",
            ctx)
                .has_value());
        CHECK_FALSE(wm::render_html_template(
            "<wm-iter type=\"split\" key=\"tags\" require=\"3\">"
            "<wm-meta key=\"value\" /></wm-iter>",
            ctx)
                .has_value());

        write_file(site / "data/items.json", R"({"items":[{"k":1}]})");
        CHECK_FALSE(wm::render_html_template(
            "<wm-iter type=\"json\" src=\"data/items.json\" key=\"items\" "
            "require=\"2\"><wm-meta key=\"k\" /></wm-iter>",
            ctx)
                .has_value());
        CHECK_FALSE(wm::render_html_template(
            "<wm-iter type=\"json\" src=\"data/items.json\" key=\"missing\" "
            "require=\"1\"><wm-meta key=\"k\" /></wm-iter>",
            ctx)
                .has_value());
    }

    SUBCASE("wm-exec captures stdout cleanly, trims, caches, and respects "
            "--no-exec")
    {
        wm::RenderContext ctx { docs, comps, "blog", &docs[0], nullptr,
            wm::ESCAPE_HTML, "src/pages/blog/[each].html", site };
        ctx.dotenv = &dotenv;

#ifdef _WIN32
        const std::string ok_cmd  = "echo hello-exec";
        const std::string err_cmd = "echo boom 1>&2 && exit 1";
        const std::string sep_cmd = "echo out-only& echo err-noise 1>&2";
        const std::string env_cmd = "echo %WMAKE_SLUG%-%API_KEY%";
        const std::string esc_cmd = "echo ^<tag^>";
#else
        const std::string ok_cmd  = "echo hello-exec";
        const std::string err_cmd = "echo boom >&2; exit 1";
        const std::string sep_cmd
            = "printf 'out-only\\n'; printf 'err-noise\\n' >&2";
        const std::string env_cmd
            = "printf \"%s-%s\" \"$WMAKE_SLUG\" \"$API_KEY\"";
        const std::string esc_cmd = "printf '<tag>'";
#endif

        const auto trimmed
            = wm::render_html_template("<span data-v=\"<wm-exec cmd='" + ok_cmd
                    + "' />\">"
                      "<wm-exec cmd=\""
                    + sep_cmd + "\" /></span>",
                ctx);
        REQUIRE(trimmed.has_value());
        CHECK(*trimmed == "<span data-v=\"hello-exec\">out-only</span>");

        const auto untrimmed = wm::render_html_template(
            "<wm-exec cmd=\"" + ok_cmd + "\" trim=\"false\" />", ctx);
        REQUIRE(untrimmed.has_value());
        CHECK(untrimmed->ends_with('\n'));

        const auto with_env = wm::render_html_template(
            "<wm-exec cmd='" + env_cmd + "' />", ctx);
        REQUIRE(with_env.has_value());
        CHECK(*with_env == "a-secret-key");

        const auto escaped = wm::render_html_template(
            "<wm-exec cmd=\"" + esc_cmd + "\" escape=\"true\" />", ctx);
        REQUIRE(escaped.has_value());
        CHECK(*escaped == "&lt;tag&gt;");

        const auto fallback = wm::render_html_template(
            "<wm-exec cmd=\"" + err_cmd + "\" default=\"safe\" />", ctx);
        REQUIRE(fallback.has_value());
        CHECK(*fallback == "safe");

        const auto failed = wm::render_html_template(
            "<wm-exec cmd=\"" + err_cmd + "\" />", ctx);
        REQUIRE_FALSE(failed.has_value());
        CHECK(failed.error().contains("boom"));

        const auto cached1 = wm::render_html_template(
            "<wm-exec cmd=\"" + ok_cmd + "\" cached=\"3600\" />", ctx);
        REQUIRE(cached1.has_value());
        CHECK(*cached1 == "hello-exec");

        ctx.offline        = true;
        const auto cached2 = wm::render_html_template(
            "<wm-exec cmd=\"" + ok_cmd + "\" cached=\"3600\" />", ctx);
        REQUIRE(cached2.has_value());
        CHECK(*cached2 == "hello-exec");
        ctx.offline = false;

        ctx.allow_exec    = false;
        const auto denied = wm::render_html_template(
            "<wm-exec cmd=\"" + ok_cmd + "\" />", ctx);
        REQUIRE_FALSE(denied.has_value());
        CHECK(denied.error().contains("--no-exec"));
    }

    srv.stop();
    srv_thread.join();
}
