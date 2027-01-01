---
name: wmake
description: >-
  Build, scaffold, and edit static websites with the wmake static site
  generator using <wm-*> HTML template tags, Markdown collections, build
  phases, and npm hooks. Use when working in a wmake site (src/comp/,
  src/pages/, [each].html, [list].html, or <wm-*> tags) or when
  the user asks to build, scaffold, or debug a wmake project.
disable-model-invocation: true
---

# wmake

`wmake` is a single-binary static site generator that compiles plain HTML, reusable HTML components (`<wm-*>` tags), and GitHub Flavored Markdown into `out/`. Folder structure defines all routes; external JS/CSS toolchains run via `package.json` hooks.

## CLI Reference

Run `wmake` non-interactively in agent workflows:

```bash
# Scaffold without launching the interactive TUI (always pass -y)
wmake init my-site -y -t blog --title "My Site" --url "https://example.com"
# Templates: minimal | blog | full (Tailwind v4 + TypeScript + esbuild)
# Optional flags: --git, --npm, -f/--force

# Production build (default subcommand; skips draft: true posts; -o defaults to <input>/out)
wmake build [-i .] [-o <input>/out] [-j 0] [--drafts] [--no-npm] [--no-exec] [--offline] [--allow-root <dir> ...]

# Dev server (auto-headless when non-TTY; watches src/, static/, package.json,
# .env, and every [each].html src: directory)
wmake serve [-i .] [-o <input>/out] [--host 127.0.0.1] [-p 8080] [--poll 200] [--no-reload] [--no-npm] [--no-exec] [--offline] [--allow-root <dir> ...]

# Print the bundled agent skill (SKILL.md) to stdout
wmake skill > ~/.config/agent/wmake/SKILL.md
```

## Starting or Migrating an Existing Site

Before writing templates from scratch—even when migrating an existing Astro, Hugo, Eleventy, or HTML site—scaffold a temporary reference project with `wmake init` and read its files to see idiomatic `wmake` structure (`.env`, `base.html`, `[each].html`, `[list].html`, `tags/index.html`, `[post]rss.xml`, `[post]sitemap.xml`):

```bash
wmake init /tmp/wmake-ref -y -t blog --title "Ref" --url "https://example.com"
```

Use `-t full` instead of `-t blog` if the site uses Tailwind CSS or an npm asset pipeline (`wmake:post`). Delete `/tmp/wmake-ref` once you have inspected the idioms.

Migration checklist:

- **Site constants -> `.env`**: Put `SITE_TITLE`, `SITE_URL`, etc. in a committed root `.env` and read them with `<wm-getenv key="SITE_URL" />` instead of repeating `default="..."` across templates.
- **Colocate Markdown in `src/pages/` by default**: Place `.md` files directly next to their `[each].html` (e.g. `src/pages/blog/post.md` alongside `src/pages/blog/[each].html`, or `src/pages/about.md` alongside `src/pages/[each].html`). Only use `[each].html`'s `src:` frontmatter when Markdown must stay outside `src/pages/` (e.g. `src: ../docs` with `--allow-root ..` in a monorepo, or an existing directory you cannot move). Add `strip_prefix: true` for ordered filenames like `01_Intro.md`, and `smart: true` for smart typography.
- **Static & root files -> `static/`**: Place assets (`css/`, `logo.svg`) and root files (`CNAME`, `.nojekyll`, `robots.txt`, `favicon.ico`) in `static/` (copied verbatim to `out/` root).
- **Keep one ISO `date` key**: Use `<wm-meta key="date" format="%b %-d, %Y" />`, `format="iso"`, and `format="rfc822"` instead of helper components or duplicated formatted date keys in frontmatter.
- **Replace JS/TS feed endpoints with `[post]` templates**: Port `rss.xml`, `sitemap.xml`, `robots.txt`, and `llms.txt` to declarative `[post]` files using `<wm-iter>` (which defaults to `accept="*.html"` in `[post]`), `<wm-fetch strip="frontmatter" cached="86400">`, and `<wm-exec>` for one-off CLI transforms (`jq`, `sed`, `git`, `pandoc`).
- **Add `lang="ts"` on TypeScript `<script>` blocks**: Unlike Astro, `wmake` does not strip types from bare `<script>` tags (it emits a build warning if TS syntax is found without `lang="ts"`).
- **Verify output beyond exit code 0**: Confirm `wmake build` produces zero `warning:` lines, test `wmake build --offline` if using remote `<wm-fetch cached="...">`, validate XML feeds, and diff rendered HTML/styles against the original site.

## Project Layout, Routing, and Path Bases

```text
site/
├── .env                      # Site-level build variables (SITE_TITLE, SITE_URL, ...)
├── .wmake-cache/             # Auto-created remote/exec cache (gitignored)
├── static/                   # Copied verbatim to out/ root (css/, logo.svg, CNAME, .nojekyll, robots.txt, ...)
├── package.json              # Optional npm dependencies and wmake:pre / wmake:post hooks
├── data/                     # Optional JSON/text files for <wm-iter type="json"> / <wm-fetch>
└── src/
    ├── comp/                 # Reusable HTML layouts & components (never emitted as pages)
    └── pages/                # Routes, colocated .md collections, and [pre]/[post] templates
        ├── index.html
        └── blog/
            ├── [each].html   # Template for colocated *.md in this folder
            ├── [list].html   # Index page for /blog/
            └── post.md       # -> /blog/post/
```

Other files inside `src/` (e.g. `src/main.ts`, `src/styles.css`) are ignored by `wmake` and can be compiled by npm hooks.

### Routing Rules

| Source | Output (`out/`) | URL | Rules |
| --- | --- | --- | --- |
| `static/css/app.css` | `out/css/app.css` | `/css/app.css` | Copied verbatim to `out/` root |
| `static/CNAME` | `out/CNAME` | `/CNAME` | Root files (`CNAME`, `.nojekyll`, `robots.txt`) work directly; collisions with pages fail the build |
| `src/pages/index.html` | `out/index.html` | `/` | Root page |
| `src/pages/about.html` | `out/about/index.html` | `/about/` | Clean URLs for all `.html` except `index.html` and `404.html` |
| `src/pages/about.html` (`slug: company`) | `out/company/index.html` | `/company/` | `slug:` frontmatter renames the output path and URL |
| `src/pages/404.html` | `out/404.html` | `/404.html` | Kept at root (no folder wrapper) |
| `src/pages/blog/[each].html` + `post.md` | `out/blog/post/index.html` | `/blog/post/` | Renders every `.md` in the same folder, or in the `[each].html` `src:` directory |
| `src/pages/blog/[list].html` | `out/blog/index.html` | `/blog/` | Cannot coexist with `index.html` in the same folder; `paginate="N"` emits `/blog/2/`, `/blog/3/`, ... |
| `src/pages/[post]sitemap.xml` | `out/sitemap.xml` | `/sitemap.xml` | `[pre]`/`[post]` prefix stripped from output filename |
| `<wm-emit slug="cpp">` (in `src/pages/tags/`) | `out/tags/cpp/index.html` | `/tags/cpp/` | Standalone emitted file; `path="..."` writes an exact path under `out/` |

Stale files in `out/` not produced by the current build are pruned automatically (along with empty directories). Two sources resolving to the same output path fail the build with `Duplicate output path`.

### Path Resolution Bases

Path resolution depends on the tag (errors print the resolved absolute path and base):

| Construct | Base Directory | Leading `/` Behavior |
| --- | --- | --- |
| `[each].html` `src:` | Project root | Optional (still project root) |
| `<wm-fetch src="...">` | Project root (or `http(s)://`) | Optional (still project root) |
| `<wm-iter type="json" src="...">` | Project root (or `http(s)://`) | Optional (still project root) |
| `<wm-comp src="...">` | `src/comp/` | Optional; `.html` extension optional |
| `<wm-iter>` file mode `src="..."` | Current page folder in `src/pages/` (`[pre]`/main) or `out/` (`[post]`) | Starts from `src/pages/` (`[pre]`/main) or `out/` (`[post]`) |
| `<wm-emit path="...">` | Current page folder in `out/` | Starts from `out/` root |

### External `[each].html` Collections (`src:`)

By default, `[each].html` renders `.md` files colocated in the same folder under `src/pages/`. When Markdown must live outside `src/pages/` (such as shared monorepo docs with `--allow-root <dir>`), set `src:` in `[each].html` frontmatter:

```html
---
src: ../docs
strip_prefix: true
smart: true
pager_sort: order
---
<h1><wm-meta key="title" /></h1>
<wm-md />
```

- `src`: directory relative to the project root (must stay inside the project root or an `--allow-root` directory). Only `.md` files directly inside it are loaded; subdirectories are skipped.
- `strip_prefix: true`: strips leading numeric prefixes (`04_Sessions.md`, `02-getting-started.md`) into clean slugified routes (`sessions`, `getting-started`) and populates `order` from the numeric prefix when not set in frontmatter.
- `smart: true`: enables `cmark-gfm` smart typography (curly quotes, en/em dashes, ellipses) for the collection (overridable per `.md` file with `smart: true|false`).
- `pager_sort`: frontmatter key for `prev_*`/`next_*` ordering (`-` prefix for descending).
- `wmake serve` watches external `src:` directories automatically.

## Site Configuration (`.env`)

`wmake` loads `.env` from the project root on every build (and `wmake init` scaffolds one with `SITE_TITLE` and `SITE_URL`):

```dotenv
SITE_TITLE=My Site
SITE_URL=https://example.com
export CACHE_BUST=v2
```

- **Format**: `KEY=value` per line; `#` comments; optional `export ` prefix; double-quoted `\n`, `\t`, `\"`, `\\` escapes; single quotes literal; unquoted values stop at ` #`.
- **Lookup**: `<wm-getenv>` and `<wm-if type="env">` read OS environment variables first, then `.env` (OS wins).
- **Hooks & Serve**: `wmake:pre` and `wmake:post` inherit `.env` keys not already set in the OS environment. `wmake serve` rebuilds when `.env` changes.
- **Public values**: Anything read into templates ends up in `out/`. Treat `.env` as public site config, not secrets.

## Frontmatter, Markdown, and Computed Keys

Frontmatter is flat `key: value` pairs between `---` fences (outer single/double quotes stripped; no nested YAML). Both `.md` and `.html` pages support it (stripped from `.html` output with exact source line numbers preserved).

```markdown
---
title: Hello World
slug: hello
desc: Short summary
date: 2026-01-15
order: 2
tags: web, notes
draft: true
---
```

### Computed Keys by Context

| Context | Computed Keys |
| --- | --- |
| Markdown (`[each].html`) | `url`, `slug`, `title` (falls back to first `<h1>` when omitted in frontmatter), `order` (from `NN_` filename when `strip_prefix: true`), `word_count`, `reading_time` (`"N min read"`), `prev_url`, `prev_title`, `next_url`, `next_title` (ordered naturally by `pager_sort:`, else `order` if any doc sets it, else `date`, else path) |
| Regular `.html` page | `url`, `slug`, `title` (falls back to rendered `<title>` for `[post]` when omitted in frontmatter), plus all HTML frontmatter keys |
| `[list].html` page | `url`, `slug`, `page_num`, `page_count`, `prev_page_url`, `next_page_url`, plus `[list].html` frontmatter |
| `<wm-emit>` page | `url`, `slug`, plus inherited active-doc metadata |
| `<wm-iter>` loop (every mode) | `index` (0-based), `index1` (1-based), `first` (`true`/`false`), `last` (`true`/`false`), `count` |
| `<wm-iter group="...">` | `value`, `slug`, `item_count` (+ loop metadata) |
| `<wm-iter type="split">` | `value`, `slug` (+ loop metadata) |
| `[post]` artifacts in `<wm-iter>` | Markdown `.html`: all frontmatter + computed keys above; regular `.html` / `[list].html`: `url`, `slug`, frontmatter (+ pagination keys); `<wm-emit>`, `[pre]`, `static/`: `url`, `slug` |

- Setting `url:` in frontmatter fails the build; set `slug:` instead (single URL segment without `/`, `\`, `..`, or control chars).
- **GFM extensions**: tables, strikethrough, autolink, tagfilter, tasklist (raw HTML allowed).
- **Heading anchors & TOC**: Headings get unique `id="..."` attributes; `<wm-toc min="2" max="4" />` renders `<nav class="wm-toc">`.
- **Syntax highlighting**: Fenced blocks with a recognized language (`c`, `cpp`, `html`, `css`, `javascript`/`js`, `typescript`/`ts`, `tsx`, `go`, `rust`/`rs`, `swift`, `dockerfile`, `java`, `cmake`, `dart`, `make`, `json`, `lua`, `markdown`/`md`, `toml`, `xml`, `yaml`/`yml`, `csharp`/`cs`, `python`/`py`, `php`, `bash`/`sh`, `powershell`/`ps1`) are highlighted at build time into `<pre class="wm-code" data-lang="..."><code class="language-...">` with zero client JS. Pages with highlighted code auto-hoist a zero-specificity `:where(...)` `<style data-wm-syntax>` block before `</head>` (light + dark defaults for `prefers-color-scheme: dark`, `[data-theme="dark"]`, `.dark`) driven by 9 `:root` variables: `--wm-code-bg`, `--wm-code-fg`, `--wm-code-font`, `--wm-color-keyword`, `--wm-color-class`, `--wm-color-function`, `--wm-color-string`, `--wm-color-number`, `--wm-color-comment`.
- **Drafts**: `draft: true` (or `yes`/`1`) hides the doc from `wmake build` (including `[list]`, RSS, sitemaps) while keeping it visible in `wmake serve` and `wmake build --drafts`.

## Template Tags (`<wm-*>`)

All 13 tags (unknown `<wm-*>` tags or unknown attributes fail the build with `file:line:col`):

| Tag | Attributes | Purpose |
| --- | --- | --- |
| `<wm-comp>` | `src` (required) + arbitrary props | Includes `src/comp/<src>`. Self-closing or wraps default body and `<wm-slot>` children. Detects include cycles. |
| `<wm-comp-body />` | `name` (optional) | Inserts caller's default body or named slot inside a component (evaluates in caller's scope). |
| `<wm-slot>` | `name` (required) | Direct child of `<wm-comp>` filling `<wm-comp-body name="..." />`. Must have `</wm-slot>`. |
| `<wm-meta />` | `key` (required), `type` (`comp`\|`page`), `default`, `raw` (`true`\|`false`), `format` | Inserts component prop, loop variable, or page meta (`comp` then `page` by default). Escaped in `.html`/`.xml`/`.svg` unless `raw="true"`. Optional ISO-8601 date `format`. |
| `<wm-md />` | *(none)* | Inserts rendered GFM HTML for the active Markdown document. |
| `<wm-toc />` | `min` (`1`–`6`, default `2`), `max` (`1`–`6`, default `4`) | Emits `<nav class="wm-toc"><ul><li class="wm-toc-hN"><a href="#id">...</a></li></ul></nav>`. |
| `<wm-iter>` | Files: `type`, `src`, `depth`, `accept`, `ignore`, `where`, `cond`, `value`, `group`, `sep`, `sort`, `missing`, `limit`, `paginate`, `require`<br>Split: `type="split"`, `key`, `sep`, `sort`, `limit`, `require`<br>JSON: `type="json"`, `src`, `key`, `where`, `cond`, `value`, `sep`, `sort`, `missing`, `limit`, `cached`, `headers`, `require` | Repeats body per matched file, grouped frontmatter value, delimited string item, or JSON array item. Must have `</wm-iter>`. Each mode rejects other modes' attributes. |
| `<wm-emit>` | `slug` or `path` (exactly one required) | Emits rendered body as a standalone file in `out/` while outputting nothing into the enclosing page. Works in any phase; nested `<wm-emit>` fails the build. |
| `<wm-if>` | `cond` (`exist`\|`eq`\|`neq`\|`match`\|`nmatch`\|`contains`\|`ncontains`\|`gt`\|`gte`\|`lt`\|`lte`), `type` (`page`\|`comp`\|`env`\|`slot`), `key` (optional for `slot`), `value` (required unless `exist`) | Conditional block. Must have `</wm-if>`. |
| `<wm-else>` | *(none)* | Optional fallback directly inside `<wm-if>...</wm-if>`. |
| `<wm-getenv />` | `key` (required), `default`, `raw` (`true`\|`false`) | Reads OS env var, falling back to `.env`. Escaped like `<wm-meta>` unless `raw="true"`. |
| `<wm-fetch />` | `src` (required), `default`, `escape` (`true`\|`false`), `strip` (`frontmatter`), `cached` (seconds), `headers` | Injects local file (project-root or `--allow-root` relative) or `http(s)://` URL at build time. |
| `<wm-exec />` | `cmd` (required), `default`, `escape` (`true`\|`false`), `strip` (`frontmatter`), `trim` (`true`\|`false`), `cached` (seconds) | Runs a shell command in the project root at build time and injects its stdout (disabled by `--no-exec`). |

### Inline Tags Inside Attributes

`<wm-meta>`, `<wm-getenv>`, `<wm-if>`, `<wm-iter>`, and `<wm-exec>` expand inside quoted HTML attributes, `<wm-comp>` props, `<wm-fetch src/headers>`, and `<wm-exec cmd>`. Either alternate quote styles (`'` inside `"`) or escape inner quotes (`\"` inside `"`, `\'` inside `'`). Unescaped colliding quotes fail with a `quote collision` error.

```html
<wm-comp src="/base.html"
  title="<wm-if cond='exist' key='title'><wm-meta key='title' /><wm-else><wm-getenv key='SITE_TITLE' /></wm-else></wm-if>">
  <wm-slot name="head">
    <link rel="canonical" href="<wm-getenv key='SITE_URL' /><wm-meta key='url' />">
  </wm-slot>
  <article><wm-md /></article>
</wm-comp>
```

### Date Formatting (`<wm-meta format="...">`)

Parses ISO-8601 inputs (`YYYY-MM-DD`, `YYYY-MM-DD[T ]HH:MM[:SS][.fff][Z|±HH:MM]`). Invalid dates or unknown specifiers fail the build with `file:line:col`; empty values (e.g. `default=""`) emit empty without error.

- **Presets**: `rfc822` (UTC `Mon, 29 Jan 2024 21:00:00 GMT`), `iso` (UTC `2024-01-29T21:00:00Z`), `date` (civil `2024-01-30`).
- **Tokens** (formatted on civil date/time): `%Y`, `%y`, `%m`, `%-m`, `%d`, `%-d`, `%b`, `%B`, `%a`, `%A`, `%H`, `%-H`, `%I`, `%-I`, `%p`, `%M`, `%-M`, `%S`, `%-S`, `%z`, `%:z`, `%%`.

```html
<time datetime="<wm-meta key='date' format='iso' />"><wm-meta key="date" format="%b %-d, %Y" /></time>
<pubDate><wm-meta key="date" format="rfc822" /></pubDate>
```

### `<wm-if>` Details

- **`type` omitted**: checks `comp` then `page`, matching `<wm-meta>`. Use `page`, `comp`, `env`, or `slot` to scope explicitly (`type="slot"` without `key` tests the default `<wm-comp-body />`).
- **`match` / `nmatch`**: comma-separated globs (`*`, `?`). `nmatch` passes when none match.
- **`contains` / `ncontains`**: exact comma-separated item or slugified match (or its negation).
- **`gt` / `gte` / `lt` / `lte`**: integer compare when both sides are integers, otherwise natural string compare; false when missing/empty.
- **Negated missing-key warnings**: `neq`, `nmatch`, and `ncontains` emit a warning when the key is missing (since they evaluate to `true` and can hide typos like `key="path"` instead of `key="url"`). Guard optional keys with `<wm-if cond="exist">`.
- **JSON arrays**: inside `<wm-iter type="json">`, `cond="exist"` is true for non-empty nested arrays.

### `<wm-iter>` and `<wm-emit>` Details

**File mode (default)**:
- `depth`: `1` = current folder (default), `2` = one level deep, `0` = unlimited.
- `accept` / `ignore`: comma-separated globs. `accept` defaults to `*.md` in `[pre]`/main and `*.html` in `[post]`. Zero-match loops warn with the resolved directory and phase root.
- `where` / `cond` / `value` / `sep`: pre-loop filter using `<wm-if>` operators (`cond` defaults to `eq` with `value`, `exist` without). Runs before `group`, `sort`, `limit`, and `paginate`.
- `group` / `sep`: deduplicates frontmatter values (split by `sep`, default `,`; pass `sep=""` for unsplit strings). Exposes `value`, `slug`, `item_count`; `sort` accepts `value`, `-value`, `slug`, `-slug`, `item_count`, `-item_count`.
- `sort` / `missing`: natural ascending (`order`, `date`) or descending (`-date`). `missing` handles items without the sort key: `warn` (default: sort last + warn), `last` (sort last silently), `first` (sort first silently), `skip` (drop them).
- `require`: minimum number of matched items required (fails the build with `file:line:col` if fewer match; available on `files`, `split`, and `json` modes).

**Split mode (`type="split"`)**:
- `key` (required, `comp` then `page`), `sep` (default `,`), `sort` (`value`/`-value`/`slug`/`-slug`), `limit`, `require`. Exposes `value` and `slug`.

**JSON mode (`type="json"`)**:
- `src`: local file (project-root or `--allow-root` relative) or `http(s)://` URL; optional when nested inside an outer JSON loop.
- `headers`: semicolon- or newline-separated `Name: Value` HTTP headers for remote URLs (supports `<wm-getenv>` inline expansion).
- `cached`: optional cache TTL in seconds (`cached="3600"`) for remote URLs under `.wmake-cache/`.
- `key`: dotted path to an array (default: root array).
- `where`, `cond`, `value`, `sep`, `sort`, `missing`, `limit`, `require`: same semantics as file mode; scalar arrays work with `contains`/`ncontains`.
- Scalars expose `value`; objects expose fields by name and nested objects by dotted path (`author.login`); scalar arrays join with `, `; object arrays are iterated via nested `<wm-iter type="json" key="...">`.

**`<wm-emit>`**:
- `slug="..."` emits a clean HTML route under the current folder; `path="..."` emits an exact path relative to current folder (or `out/` root with leading `/`).
- Each emitted file gets isolated `<style>`/`<script>`/syntax-CSS hoisting, its own `url`/`slug`, manifest pruning, duplicate-path checking, and `[post]` visibility (when emitted in `[pre]` or main).

```html
<!-- src/pages/tags/index.html emits /tags/ AND every /tags/<slug>/ -->
<wm-iter src="/" depth="0" group="tags" sort="-item_count">
  <a href="/tags/<wm-meta key='slug' />/">#<wm-meta key="value" /> (<wm-meta key="item_count" />)</a>
  <wm-emit slug="<wm-meta key='slug' />">
    <wm-comp src="/base.html" title="#<wm-meta key='value' />">
      <h1>#<wm-meta key="value" /></h1>
      <wm-iter src="/" depth="0" where="tags" cond="contains" value="<wm-meta key='value' />" sort="-date">
        <wm-comp src="/blog/card.html" />
      </wm-iter>
    </wm-comp>
  </wm-emit>
</wm-iter>
```

### `<wm-fetch>` and `<wm-exec>` Details

**`<wm-fetch>`**:
- Local paths resolve relative to the project root (or an explicit `--allow-root <dir>`; escaping fails the build). Remote `http://`/`https://` URLs are fetched at build time.
- `headers="..."`: semicolon- or newline-separated `Name: Value` HTTP headers for remote URLs (supports `<wm-getenv>`).
- `strip="frontmatter"`: strips leading `---` YAML frontmatter before insertion.
- `escape="true"`: HTML/XML-escapes the fetched text.
- `cached="<seconds>"`: caches remote responses in `.wmake-cache/` for `N` seconds (e.g. `cached="86400"`).
- `--offline`: serves cached responses regardless of age without network requests; uncached URLs use `default="..."` or fail the build.

**`<wm-exec>`**:
- Runs `cmd` in the project root (`sh -c` on POSIX, `cmd.exe /c` on Windows) and injects **stdout** only (stderr is reported on non-zero exit without polluting HTML on exit 0).
- Child environment inherits `.env`, `WMAKE_INPUT`, `WMAKE_OUT`, `WMAKE_MODE`, plus `WMAKE_URL` and `WMAKE_SLUG` when an active doc exists.
- Trailing `\r`/`\n` is trimmed by default (pass `trim="false"` to keep raw newlines).
- Supports `cached="<seconds>"` (shared `.wmake-cache/` + `--offline`), `default="..."` (fallback on non-zero exit), `escape="true"`, and `strip="frontmatter"`. Disabled with `--no-exec`.

```html
<wm-fetch src="src/pages/resume.md" strip="frontmatter" />
<wm-fetch src="https://api.github.com/repos/org/repo/releases/latest"
  headers="Accept: application/vnd.github+json; Authorization: Bearer <wm-getenv key='GITHUB_TOKEN' default='' />"
  cached="3600" />
<wm-exec cmd="git rev-parse --short HEAD" />
<wm-exec cmd="jq -r '.version' package.json" cached="3600" default="dev" />
```

## Scoped Styles and Scripts (`<style>` and `<script>`)

Both `src/comp/` components and `src/pages/` pages can co-locate `<style>` and `<script>` tags with zero bundler:

### `<style>`

| Tag | Behavior |
| --- | --- |
| `<style>` *(default)* | Scoped via `data-wm-<id>` on this file's visual elements, deduplicated, hoisted before `</head>` (after `<style data-wm-syntax>`). |
| `<style global>` | Hoisted and deduplicated before `</head>` without scoping. |
| `<style inline>` | Emitted verbatim in place (`inline` stripped). |

- **Slot isolation**: Elements passed via `<wm-comp-body />` keep the caller's scope and never inherit the wrapper's `data-wm-<id>`.
- **Selectors & `@keyframes`**: `:root`, `html`, `body`, and CSS nesting `&` stay unscoped; pseudo-classes/elements (`a.btn:hover::before`) get `[data-wm-<id>]` before the pseudo suffix. Local `@keyframes` and matching `animation`/`animation-name` declarations are suffixed with `-<id>`.
- **`:global(...)`**: Unwraps without scoping to target `<wm-md />` or slotted content (e.g. `.prose :global(h2)`, `:global(.dark) .card`).
- **Inline SVG**: `<style>` inside `<svg>` is left untouched.

### `<script>` and `<script lang="ts">`

| Tag | Behavior |
| --- | --- |
| `<script>` *(in body)* | Deduplicated per file, wrapped in `(() => { ... })();`, hoisted before `</body>`. |
| `<script type="module">` | Deduplicated and hoisted before `</body>` without extra wrapping. |
| `<script scoped>` | Stamps `data-wm-<id>-root` on top-level elements; deduplicated and hoisted wrapped in `document.querySelectorAll('[data-wm-<id>-root]').forEach((root) => { ... });`. |
| `<script src="...">` *(in body)* | Deduplicated by `src` and hoisted before `</body>`. |
| `<script>` in `<head>` or `<script inline>` | Left in place (e.g. early theme initialization). |
| Non-JS `type` (`application/ld+json`, `importmap`, ...) | Left untouched in place. |
| `<script lang="ts">` | Strips TypeScript annotations natively at build time (`interface`, `type`, `declare`, `import type`, `export type`, `: Type`, `<T>`, `as`, `satisfies`, `!`, `?`, `readonly`/access/`override`/`abstract`, `this:` params) and strips `lang="ts"`. Works with `scoped`, `type="module"`, `inline`, and `<head>`. |

- **Runtime TS errors**: `enum`, `namespace`, and constructor parameter properties (`constructor(public x: number)`) fail the build with `file:line:col`.
- **Automatic JS/TS checking**: Every inline executable `<script>` is parsed natively at build time. Bare `<script>` blocks containing TypeScript syntax emit a `file:line:col` warning suggesting `lang="ts"`; invalid JavaScript syntax warns as well.

## Build Phases and npm Hooks

Execution order during `wmake build`:

1. `npm install` (only if `package.json` has `dependencies`/`devDependencies` and `node_modules/` is missing) and `npm run wmake:pre` (if defined), skipped with `--no-npm`.
2. **`[pre]` phase**: `[pre]<name>.<ext>` runs first; `<wm-iter>` scans `src/pages/` (`accept` defaults to `*.md`).
3. **Main phase**: copies `static/` and renders regular `.html`, `[each].html`, `[list].html`, and `<wm-emit>` pages.
4. **`[post]` phase**: `[post]<name>.<ext>` runs last; `<wm-iter>` scans generated artifacts in `out/` (`accept` defaults to `*.html`).
5. Stale files and empty directories in `out/` are pruned.
6. `npm run wmake:post` (if defined), skipped with `--no-npm`.

Both npm hooks receive `WMAKE_INPUT` (absolute project root), `WMAKE_OUT` (absolute output dir), `WMAKE_MODE` (`"build"` or `"serve"`), and `.env` keys not already set in the OS environment. Emit compiled bundles straight into `$WMAKE_OUT/` (e.g. `$WMAKE_OUT/app.css`, `$WMAKE_OUT/app.js`) so they stay out of `static/` and do not trigger `wmake serve` rebuild loops. For production HTML/CSS/JS minification, run your preferred minifier (e.g. `html-minifier-terser` or `esbuild`/`lightningcss`) in `wmake:post` when `WMAKE_MODE=build`.

## Agent Validation Workflow

1. Run a fast build check without npm overhead:
   ```bash
   wmake build --no-npm
   ```
   (Drop `--no-npm` to verify asset hooks, or add `--offline` to verify hermetic builds against `.wmake-cache/`.)
2. Inspect exit code and `stderr`:
   - Non-zero exit: `error: file:line:col: ...` with source snippet and `hint:`.
   - Warnings (printed on both success and failure): missing `<wm-meta>`/`<wm-getenv>` without `default`, missing key in negated `<wm-if>` (`neq`/`nmatch`/`ncontains`), zero-match `<wm-iter>`, missing sort key (unless `missing="last|first|skip"`), and bare `<script>` containing TypeScript or invalid JavaScript syntax.
3. Fix all errors and unintended warnings until `wmake build` exits 0 with clean `stderr`.

## Common Pitfalls

- **`.md` without `[each].html`**: Every directory under `src/pages/` containing `.md` files needs its own `[each].html`. External Markdown directories are read only via `[each].html` `src:`.
- **`index.html` + `[list].html` conflict**: Cannot coexist in the same folder; both output `index.html`.
- **Bare `<script>` with TypeScript**: Always add `lang="ts"` when writing TypeScript inside inline `<script>` tags; `wmake` warns if you forget it.
- **`url:` in frontmatter**: Rejected; use `slug:` instead.
- **Component prop vs page meta**: Inside `src/comp/*.html`, `<wm-meta key="title" />` checks component props before page frontmatter; pass `type="page"` to force page lookup.
- **Styling `<wm-md />` or slots in scoped `<style>`**: Wrap selectors targeting Markdown or slotted elements in `:global(...)` (e.g. `.prose :global(h2)`), or use `<style global>`.
- **Quote collisions in attributes**: Use opposite quotes (`'` inside `"`) or escape matching inner quotes (`\"` / `\'`).
