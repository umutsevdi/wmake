#include "wmake.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <string_view>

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
            CHECK(cpp.html.contains("wm-hl-comment"));
            CHECK(cpp.html.contains("wm-hl-class"));
            CHECK(cpp.html.contains("wm-hl-function"));
            CHECK(cpp.html.contains("wm-hl-keyword"));
            CHECK(cpp.html.contains("wm-hl-string"));
            CHECK(cpp.html.contains("wm-hl-number"));
            CHECK(cpp.html.contains("a &lt; b &amp; c"));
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
            CHECK(json.html.contains("&quot;title&quot;"));
            CHECK(json.html.contains("wm-hl-"));
            CHECK(json.html.contains(
                "<span class=\"wm-hl-string\">&quot;wmake&quot;</span>"));
            CHECK(json.html.contains("<span class=\"wm-hl-number\">3</span>"));
        }
    }

    const std::string_view css = wm::syntax_default_stylesheet();
    CHECK(css.contains("--wm-code-bg"));
    CHECK(css.contains("--wm-code-fg"));
    CHECK(css.contains("--wm-code-font"));
    CHECK(css.contains("--wm-color-keyword"));
    CHECK(css.contains("--wm-color-class"));
    CHECK(css.contains("--wm-color-function"));
    CHECK(css.contains("--wm-color-string"));
    CHECK(css.contains("--wm-color-number"));
    CHECK(css.contains("--wm-color-comment"));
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
        ".card { animation: fade 0.2s ease; &:hover { opacity: 0.9; } }\n",
        "abc123");

    CHECK(scoped.contains(".card[data-wm-abc123] h2[data-wm-abc123]"));
    CHECK(scoped.contains(
        ".card[data-wm-abc123] > p[data-wm-abc123] + span[data-wm-abc123]"));
    CHECK(scoped.contains("a.btn[data-wm-abc123]:hover::before"));
    CHECK(scoped.contains(":root[data-theme=\"dark\"] .card[data-wm-abc123]"));
    CHECK(scoped.contains("html, body { margin: 0; }"));
    CHECK(scoped.contains(".prose[data-wm-abc123] h2 { margin-top: 2rem; }"));
    CHECK(
        scoped.contains(".dark .card[data-wm-abc123] { border-color: #333; }"));
    CHECK(scoped.contains("@media (min-width: 768px) { .card[data-wm-abc123] { "
                          "padding: 2rem; } }"));
    CHECK(scoped.contains("@keyframes fade-abc123"));
    CHECK(scoped.contains("animation: fade-abc123 0.2s ease;"));
    CHECK(scoped.contains("&:hover { opacity: 0.9; }"));
}

TEST_CASE("strip_typescript removes types and rejects runtime TS constructs")
{
    const std::string src
        = "import type { Foo } from './foo';\n"
          "import { type Bar, baz } from './bar';\n"
          "export type { Foo };\n"
          "declare const VERSION: string;\n"
          "interface User { name: string; }\n"
          "export type Id = number | string;\n"
          "abstract class Base {\n"
          "  protected readonly label: string = 'ok';\n"
          "  abstract run(): void;\n"
          "}\n"
          "class Impl extends Base {\n"
          "  private count!: number;\n"
          "  override run(this: Impl): void { this.count = 1; }\n"
          "}\n"
          "const btn = document.querySelector<HTMLButtonElement>('#go')!;\n"
          "const raw = <string>btn.id;\n"
          "function greet(name: string, excited?: boolean): string {\n"
          "  const msg = (name as string) satisfies string;\n"
          "  return excited ? msg + '!' : msg;\n"
          "}\n"
          "console.log(baz, raw, new Impl(), greet('wmake'));\n";

    const auto res = wm::strip_typescript(src);
    REQUIRE(res.has_value());
    const std::string& js = *res;
    CHECK_FALSE(js.contains("interface"));
    CHECK_FALSE(js.contains("import type"));
    CHECK_FALSE(js.contains("export type"));
    CHECK_FALSE(js.contains("declare const"));
    CHECK_FALSE(js.contains("abstract "));
    CHECK_FALSE(js.contains("protected "));
    CHECK_FALSE(js.contains("readonly "));
    CHECK_FALSE(js.contains("private "));
    CHECK_FALSE(js.contains("override "));
    CHECK_FALSE(js.contains("this: Impl"));
    CHECK_FALSE(js.contains("type Bar"));
    CHECK_FALSE(js.contains("<HTMLButtonElement>"));
    CHECK_FALSE(js.contains("<string>"));
    CHECK_FALSE(js.contains("as string"));
    CHECK_FALSE(js.contains("satisfies"));
    CHECK_FALSE(js.contains(": string"));
    CHECK_FALSE(js.contains("?: boolean"));
    CHECK(js.contains("document.querySelector"));
    CHECK(js.contains("('#go')"));
    CHECK_FALSE(js.contains("('#go')!"));
    CHECK(js.contains("import {"));
    CHECK(js.contains("baz } from './bar';"));
    CHECK(js.contains("console.log(baz, raw, new Impl(), greet('wmake'));"));
    CHECK(std::ranges::count(js, '\n') == std::ranges::count(src, '\n'));
    CHECK_FALSE(wm::check_script_js(js).has_value());

    CHECK_FALSE(wm::strip_typescript("enum Dir { Up, Down }\n").has_value());
    CHECK_FALSE(wm::strip_typescript("namespace N { export const x = 1; }\n")
            .has_value());
    CHECK_FALSE(wm::strip_typescript(
        "class Box { constructor(public value: number) {} }\n")
            .has_value());
}

TEST_CASE("format_date parses ISO-8601 dates, offsets, presets, and tokens")
{
    const auto d1 = wm::format_date("2024-01-30", "%b %-d, %Y");
    REQUIRE(d1.has_value());
    CHECK(*d1 == "Jan 30, 2024");

    const auto d2 = wm::format_date("2024-01-05", "%A, %B %-d, %Y (%-m/%d/%y)");
    REQUIRE(d2.has_value());
    CHECK(*d2 == "Friday, January 5, 2024 (1/05/24)");

    const auto rfc1 = wm::format_date("2024-01-30", "rfc822");
    REQUIRE(rfc1.has_value());
    CHECK(*rfc1 == "Tue, 30 Jan 2024 00:00:00 GMT");

    const auto rfc2 = wm::format_date("2024-01-30T00:00:00+03:00", "rfc822");
    REQUIRE(rfc2.has_value());
    CHECK(*rfc2 == "Mon, 29 Jan 2024 21:00:00 GMT");

    const auto civil = wm::format_date(
        "2024-01-30T15:04:05+03:00", "%b %-d, %Y %I:%M %p %:z");
    REQUIRE(civil.has_value());
    CHECK(*civil == "Jan 30, 2024 03:04 PM +03:00");

    const auto iso = wm::format_date("2024-01-29T21:00:00.000Z", "iso");
    REQUIRE(iso.has_value());
    CHECK(*iso == "2024-01-29T21:00:00Z");

    const auto date_only = wm::format_date("2024-01-29T21:00:00Z", "date");
    REQUIRE(date_only.has_value());
    CHECK(*date_only == "2024-01-29");

    const auto neg_tz = wm::format_date("2024-01-30T22:15:00-05:00", "rfc822");
    REQUIRE(neg_tz.has_value());
    CHECK(*neg_tz == "Wed, 31 Jan 2024 03:15:00 GMT");

    const auto space_sep
        = wm::format_date("2024-02-29 09:05-0500", "%Y-%m-%d %H:%M %z %%");
    REQUIRE(space_sep.has_value());
    CHECK(*space_sep == "2024-02-29 09:05 -0500 %");

    CHECK_FALSE(wm::format_date("2023-02-29", "%Y").has_value());
    CHECK_FALSE(wm::format_date("2024-02-30", "%Y").has_value());
    CHECK_FALSE(wm::format_date("not-a-date", "rfc822").has_value());
    CHECK_FALSE(wm::format_date("2024-01-30", "%Q").has_value());
}

TEST_CASE("check_script_js detects TypeScript in plain scripts and JS syntax "
          "errors")
{
    CHECK_FALSE(wm::check_script_js("").has_value());
    CHECK_FALSE(
        wm::check_script_js("const x = 1; console.log(x + 2);").has_value());
    CHECK_FALSE(
        wm::check_script_js("import { foo } from './a.js'; export default foo;")
            .has_value());

    const auto ts_fn = wm::check_script_js(
        "function randomChar(): string {\n  return 'a';\n}\n");
    REQUIRE(ts_fn.has_value());
    if (ts_fn.has_value()) {
        CHECK(ts_fn->kind == wm::SCRIPT_DIAG_TS_WITHOUT_LANG);
        CHECK(ts_fn->line == 0);
        CHECK(ts_fn->message.contains("lang=\"ts\""));
    }

    const auto ts_as = wm::check_script_js(
        "const el = document.querySelector('table') as HTMLTableElement;\n");
    REQUIRE(ts_as.has_value());
    if (ts_as.has_value()) {
        CHECK(ts_as->kind == wm::SCRIPT_DIAG_TS_WITHOUT_LANG);
    }

    const auto ts_non_null
        = wm::check_script_js("const btn = document.querySelector('#go')!;\n");
    REQUIRE(ts_non_null.has_value());
    if (ts_non_null.has_value()) {
        CHECK(ts_non_null->kind == wm::SCRIPT_DIAG_TS_WITHOUT_LANG);
    }

    const auto ts_iface = wm::check_script_js("interface User { id: number; }");
    REQUIRE(ts_iface.has_value());
    if (ts_iface.has_value()) {
        CHECK(ts_iface->kind == wm::SCRIPT_DIAG_TS_WITHOUT_LANG);
    }

    const auto ts_map
        = wm::check_script_js("const m = new Map<string, number>();");
    REQUIRE(ts_map.has_value());
    if (ts_map.has_value()) {
        CHECK(ts_map->kind == wm::SCRIPT_DIAG_TS_WITHOUT_LANG);
    }

    const auto bad_js = wm::check_script_js("const x = (((;\n");
    REQUIRE(bad_js.has_value());
    if (bad_js.has_value()) {
        CHECK(bad_js->kind == wm::SCRIPT_DIAG_SYNTAX_ERROR);
        CHECK(bad_js->message.contains("JavaScript syntax error"));
    }
}

TEST_CASE("parse_http_headers parses semicolon and newline header pairs")
{
    const auto parsed = wm::parse_http_headers(
        "Accept: application/vnd.github+json; Authorization: Bearer tok123\n"
        "X-Custom: a:b:c");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->size() == 3);
    CHECK((*parsed)[0].first == "Accept");
    CHECK((*parsed)[0].second == "application/vnd.github+json");
    CHECK((*parsed)[1].first == "Authorization");
    CHECK((*parsed)[1].second == "Bearer tok123");
    CHECK((*parsed)[2].first == "X-Custom");
    CHECK((*parsed)[2].second == "a:b:c");

    CHECK_FALSE(wm::parse_http_headers("MissingColon").has_value());
    CHECK_FALSE(wm::parse_http_headers(": empty-name").has_value());
    CHECK_FALSE(wm::parse_http_headers("Bad Name: val").has_value());
}
