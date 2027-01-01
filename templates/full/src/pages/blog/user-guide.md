---
title: Complete Guide to wmake
desc: Routing, layouts, Markdown collections, scoped styles, conditionals, feeds, and build hooks
date: 2026-01-02
tags: guide, docs
---

`wmake` compiles plain HTML, reusable HTML components, and GitHub Flavored Markdown into static files under `out/`. Folder structure defines your routes, `.env` holds site-level config, and `<wm-*>` tags handle layouts, loops, dates, conditionals, and feeds.

## Project Structure and Routing

Every `wmake` site follows the same layout:

```text
my-site/
├── .env                        # Site-level build variables (SITE_TITLE, SITE_URL, ...)
├── static/                     # Copied verbatim to out/ root (css/, logo.svg, CNAME, robots.txt, ...)
│   ├── css/style.css           #   -> /css/style.css
│   └── robots.txt              #   -> /robots.txt
├── package.json                # Optional: npm dependencies and build hooks
├── data/                       # Optional: JSON or text files for <wm-iter> / <wm-fetch>
└── src/
    ├── comp/                   # Reusable HTML layouts and components (never emitted as pages)
    │   ├── base.html
    │   ├── nav.html
    │   └── blog/card.html
    └── pages/                  # Public routes, colocated Markdown posts, and [pre]/[post] feeds
        ├── index.html          #   -> /
        ├── about.html          #   -> /about/
        ├── [post]sitemap.xml   #   -> /sitemap.xml
        ├── [post]rss.xml       #   -> /rss.xml
        └── blog/
            ├── [each].html     #   template for *.md in src/pages/blog/
            ├── [list].html     #   -> /blog/
            └── hello-world.md  #   -> /blog/hello-world/
```

Other files inside `src/` (such as `src/main.ts` or `src/styles.css`) are ignored by `wmake`, so TypeScript or Tailwind source files can live alongside your templates.

### Routing Rules

| Source | Output (`out/`) | Notes |
| --- | --- | --- |
| `static/img/logo.png` | `out/img/logo.png` | Copied verbatim to `out/` root (works for assets and root files like `CNAME`, `.nojekyll`, `robots.txt`) |
| `src/pages/about.html` | `out/about/index.html` (`/about/`) | Clean URLs by default (`404.html` stays `out/404.html`) |
| `src/pages/about.html` (`slug: company`) | `out/company/index.html` (`/company/`) | `slug:` in frontmatter renames the output path and URL |
| `src/pages/blog/[each].html` + `post.md` | `out/blog/post/index.html` (`/blog/post/`) | Renders `.md` files in the same folder, or in `[each].html`'s `src:` directory |
| `src/pages/blog/[list].html` | `out/blog/index.html` (`/blog/`) | Cannot coexist with `index.html`; `paginate="N"` emits `/blog/2/`, `/blog/3/`, ... |
| `src/pages/[post]sitemap.xml` | `out/sitemap.xml` | Runs after main pages and iterates generated files in `out/` |

If a `.md` file sits under `src/pages/` without `[each].html` in the same folder, the build fails with an error instead of silently skipping it. Deleting a source file removes its stale output (and empty folders) from `out/` on the next build.

### Path Bases

- **Project root**: `[each].html` `src:`, `<wm-fetch src="...">`, and `<wm-iter type="json" src="...">`.
- **`src/comp/`**: `<wm-comp src="...">` (leading `/` and `.html` are optional).
- **Current folder**: `<wm-iter>` file mode resolves relative to the current page's folder in `src/pages/` (or `out/` during `[post]`); a leading `/` jumps to that phase root.

## Layouts, Components, and Slots (`src/comp/`)

Layouts and components are plain HTML files under `src/comp/`.

Create `src/comp/base.html`:

```html
<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="UTF-8">
  <title><wm-meta key="title" default="My Site" /></title>
  <meta name="description" content="<wm-meta key='desc' default='' />">
  <link rel="canonical" href="<wm-getenv key='SITE_URL' /><wm-meta key='url' default='/' />">
  <link rel="stylesheet" href="/css/style.css">
  <wm-comp-body name="head" />
</head>
<body>
  <wm-comp src="/nav.html" brand="My Site" />
  <main>
    <wm-comp-body />
  </main>
</body>
</html>
```

Use it from `src/pages/about.html`:

```html
<wm-comp src="/base.html" title="About" desc="About this site">
  <wm-slot name="head">
    <meta name="robots" content="index, follow">
  </wm-slot>
  <h1>About Me</h1>
  <p>Hello from wmake.</p>
</wm-comp>
```

- **Props and body**: `title` and `desc` are exposed inside `base.html` via `<wm-meta>`. Everything outside `<wm-slot>` fills `<wm-comp-body />`, and `<wm-slot name="head">` fills `<wm-comp-body name="head" />`.
- **Tags inside attributes**: `<wm-meta>`, `<wm-getenv>`, `<wm-if>`, and `<wm-iter>` expand inside quoted HTML attributes and component props (alternate quotes like `'` inside `"`, or escape inner quotes with `\"` / `\'`). They evaluate in the caller's scope before entering the component.
- **Slot scoping**: Body and slot markup always reads from the caller's scope, never the wrapper component's props.
- **HTML/XML escaping**: In `.html`, `.xml`, and `.svg` files, `<wm-meta>` and `<wm-getenv>` escape `&`, `<`, `>`, `"`, and `'` automatically. Pass `raw="true"` to emit unescaped HTML.
- **Cycle detection**: Circular includes (`a.html` -> `b.html` -> `a.html`) fail the build with `file:line:col`.

## Scoped Styles and Scripts (`<style>` and `<script>`)

Any page or component can co-locate its own `<style>` and `<script>` blocks with zero bundler:

- **`<style>` (scoped & hoisted)**: Automatically scoped to that file's elements via `data-wm-<id>` (never leaking into `<wm-comp-body />` slots), local `@keyframes` names are isolated, and the stylesheet is deduplicated and hoisted before `</head>`. Use `:global(...)` to target Markdown or slotted elements (e.g. `.prose :global(h2)`).
- **`<style global>` / `<style inline>`**: `global` hoists and deduplicates without scoping; `inline` keeps the tag in place. `<style>` inside `<svg>` is untouched.
- **`<script>` (isolated & hoisted)**: Body scripts are deduplicated per file, wrapped in an IIFE (or left module-scoped for `type="module"`), and hoisted before `</body>`. External `<script src="...">` tags deduplicate by `src`. Scripts in `<head>`, `<script inline>`, and non-JS data blocks (`type="application/ld+json"`) stay in place.
- **`<script scoped>`**: Runs once per component instance with `root` bound to each top-level element of that component.
- **`<script lang="ts">`**: Strips TypeScript annotations natively at build time (`interface`, `type`, `: Type`, `<T>`, `as`, `satisfies`, `!`, `?`, `import type`, `export type`) with zero Node tooling. Runtime-emitting constructs (`enum`, `namespace`, constructor parameter properties) fail the build with a diagnostic.
- **Built-in script checks**: Inline `<script>` blocks are parsed at build time and emit a `file:line:col` warning if a plain `<script>` contains TypeScript syntax without `lang="ts"` or a JavaScript syntax error.

## Markdown Collections (`[each].html` and `[list].html`)

### Frontmatter and Computed Keys

Both `.md` files and `.html` pages can start with a `---` frontmatter block of `key: value` pairs:

```markdown
---
title: My First Post
desc: A short summary for cards and meta tags
author: Umut
date: 2026-01-15
tags: web, notes
---

Write standard **GitHub Flavored Markdown** here: headings, lists,
fenced code blocks, tables, ~~strikethrough~~, and task lists.
```

Alongside your frontmatter keys, `wmake` provides:
- **`url` and `slug`**: Clean output URL (e.g. `/blog/my-first-post/`) and slug. Override with `slug: custom-name` in frontmatter (`url:` cannot be set directly).
- **`title` fallback**: If a Markdown file omits `title:` in frontmatter, `wmake` automatically uses its first `<h1>` heading. Plain `.html` pages also expose their rendered `<title>` during `[post]`.
- **`word_count` and `reading_time`**: Computed from the Markdown body (`"3 min read"`).
- **`prev_url` / `prev_title` and `next_url` / `next_title`**: Adjacent posts in the same collection ordered naturally by `order` (if set), else `date`, else path — override with `pager_sort: order` or `pager_sort: -date` in `[each].html` frontmatter.
- **Heading anchors and `<wm-toc />`**: Headings receive unique `id` attributes; `<wm-toc min="2" max="4" />` generates a table of contents.
- **Syntax highlighting**: Fenced code blocks with a language tag (`c`, `cpp`, `html`, `css`, `js`, `ts`, `tsx`, `rust`, `go`, `python`, `bash`, `json`, `yaml`, `toml`, `xml`, `java`, `csharp`, `swift`, `dart`, `php`, `lua`, `cmake`, `make`, `dockerfile`, `powershell`, `markdown`) are highlighted at build time with zero client JS. Pages with highlighted code receive automatic light/dark styles driven by 9 `:root` CSS variables: `--wm-code-bg`, `--wm-code-fg`, `--wm-code-font`, `--wm-color-keyword`, `--wm-color-class`, `--wm-color-function`, `--wm-color-string`, `--wm-color-number`, and `--wm-color-comment`.
- **Drafts**: `draft: true` excludes the post from `wmake build` (including `[list]`, RSS, and sitemaps) while keeping it visible in `wmake serve` and `wmake build --drafts`.

### Per-Post Template (`[each].html`) and Date Formatting

Colocate `.md` files directly next to `[each].html` inside `src/pages/` — or, only when Markdown must live outside `src/pages/` (such as shared monorepo docs), set `src: ../docs` in `[each].html` frontmatter with `--allow-root <dir>`. Add `strip_prefix: true` to turn ordered filenames like `04_Sessions.md` into clean `/docs/sessions/` slugs with auto-derived `order: 4`, and `smart: true` to enable smart typography (curly quotes, dashes, ellipses):

```html
<wm-comp
  src="/base.html"
  title="<wm-meta key='title' />"
  desc="<wm-meta key='desc' default='' />">
  <article>
    <h1><wm-meta key="title" /></h1>
    <wm-if cond="exist" type="page" key="date">
      <time datetime="<wm-meta key='date' format='iso' />">
        <wm-meta key="date" format="%b %-d, %Y" />
      </time>
    </wm-if>
    <wm-toc min="2" max="3" />
    <div class="prose">
      <wm-md />
    </div>
  </article>
</wm-comp>
```

`<wm-meta>` checks component props first, then page metadata (pass `type="page"` or `type="comp"` to choose explicitly). Pass `format="..."` to format ISO-8601 dates (with optional time and timezone offset) using presets (`rfc822`, `iso`, `date`) or `strftime` tokens (`%Y`, `%y`, `%m`, `%-m`, `%d`, `%-d`, `%b`, `%B`, `%a`, `%A`, `%H`, `%I`, `%p`, `%M`, `%S`, `%z`, `%:z`).

## Loops, Filtering, Grouping, and Emitting Pages (`<wm-iter>` and `<wm-emit>`)

### Index Pages (`[list].html`)

Iterate over posts in `src/pages/blog/[list].html` (outputs `/blog/`):

```html
<wm-comp src="/base.html" title="Blog" desc="All posts">
  <h1>Blog</h1>
  <wm-iter sort="-date" missing="last" paginate="10">
    <wm-comp src="/blog/card.html" />
  </wm-iter>
</wm-comp>
```

On the home page (`src/pages/index.html`), show the 5 newest posts across nested folders:

```html
<wm-iter src="blog" depth="2" sort="-date" limit="5">
  <wm-comp src="/blog/card.html" />
</wm-iter>
```

### `<wm-iter>` Attributes

| Attribute | Default | Behavior |
| --- | --- | --- |
| `type` | `files` | `files`, `split` (delimited string), or `json` (local/remote JSON array) |
| `src` | `.` | Starting folder (`files`) or local file / `http(s)://` URL (`json`; optional when nested) |
| `key` | *(root)* | Metadata key to split (`split`) or dotted path to an array (`json`, e.g. `data.items`) |
| `depth` | `1` | `1` = current folder, `2` = one level deep, `0` = unlimited |
| `accept` | `*.md` (`*.html` in `[post]`) | Comma-separated glob patterns (`*`, `?`) to include |
| `ignore` | *(empty)* | Comma-separated glob patterns to exclude |
| `where` / `cond` / `value` | *(off)* | Pre-loop filter using `<wm-if>` operators (`cond` defaults to `eq` with `value`, `exist` without) |
| `group` / `sep` | *(off)* / `,` | Deduplicate matched files by frontmatter key (`value`, `slug`, `item_count`); pass `sep=""` for unsplit strings |
| `sort` / `missing` | *(path asc)* / `warn` | Natural ascending (`order`, `date`) or descending (`-date`). `missing`: `warn`, `last`, `first`, or `skip` |
| `limit` | *(unlimited)* | Maximum items to render (applied after `sort`) |
| `require` | `0` | Fail the build if fewer than `N` items match |
| `paginate` | *(off)* | On `[list].html`, splits items across `/blog/`, `/blog/2/`, ... (`page_num`, `page_count`, `prev_page_url`, `next_page_url`) |
| `headers` | *(empty)* | For `type="json"` with `http(s)://` URLs: semicolon- or newline-separated `Name: Value` HTTP headers |
| `cached` | `0` | For `type="json"` with `http(s)://` URLs: cache response in `.wmake-cache/` for `N` seconds |

Every loop exposes `index` (0-based), `index1` (1-based), `first` (`true`/`false`), `last` (`true`/`false`), and `count`. Zero-match file/group loops emit a warning with the resolved directory and base.

### Generating Pages with `<wm-emit>`

Emit standalone pages (`slug="..."`) or exact files (`path="..."`) from any loop without adding markup to the enclosing page:

```html
<!-- src/pages/tags/index.html renders /tags/ AND emits /tags/<slug>/ for each tag -->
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

### Iterating JSON Data

```html
<wm-iter type="json" src="data/releases.json" key="releases" sort="-version" missing="last">
  <section class="release <wm-if cond='eq' key='first' value='true'>latest</wm-if>">
    <h2><wm-meta key="name" /></h2>
    <p>By <wm-meta key="author.login" /></p>
    <wm-if cond="exist" key="assets">
      <wm-iter type="json" key="assets">
        <a href="<wm-meta key='url' />"><wm-meta key="file" /></a>
      </wm-iter>
    </wm-if>
  </section>
</wm-iter>
```

## Conditionals, `.env`, and Fetching Files

### `<wm-if>` and `<wm-else>`

```html
<!-- Check component prop then page meta -->
<wm-if cond="exist" key="author">
  <span>By <wm-meta key="author" /></span>
  <wm-else><span>By Staff</span></wm-else>
</wm-if>

<!-- Suppress heading on landing routes with a single negated glob -->
<wm-if cond="nmatch" type="page" key="url" value="/, /blog/, /uses/">
  <h1><wm-meta key="title" /></h1>
</wm-if>

<!-- Test whether the caller supplied a named slot -->
<wm-if cond="exist" type="slot" key="head">
  <wm-comp-body name="head" />
</wm-if>
```

- **`type`**: optional (`comp` then `page`), or `page`, `comp`, `env`, `slot` (omit `key` to test the default slot).
- **`cond`**: `exist`, `eq`, `neq`, `match`, `nmatch` (comma-separated globs), `contains`, `ncontains` (exact comma-separated item/slug match), `gt`, `gte`, `lt`, `lte`.
- **Warnings**: Missing `<wm-meta>`/`<wm-getenv>` keys without `default="..."` and missing keys in negated conditions (`neq`, `nmatch`, `ncontains`) log a `file:line:col` warning instead of failing silently. Pass `default="..."` or guard optional keys with `<wm-if cond="exist">`.

### Site Config with `.env` and `<wm-getenv>`

Store public site-wide values in `.env` at the project root (created by `wmake init`):

```dotenv
SITE_TITLE=My Site
SITE_URL=https://example.com
```

Read them anywhere without repeating defaults (OS environment variables override `.env`):

```html
<link rel="canonical" href="<wm-getenv key='SITE_URL' /><wm-meta key='url' />">
```

### `<wm-fetch>` and `<wm-exec>`

Inject a local file (relative to the project root, or an `--allow-root` directory) or a remote `http://`/`https://` URL at build time:

```html
<!-- Inline a local SVG verbatim -->
<wm-fetch src="static/logo.svg" />

<!-- Include a Markdown file without its YAML frontmatter -->
<wm-fetch src="src/pages/resume.md" strip="frontmatter" />

<!-- Fetch a remote API with custom headers, cached in .wmake-cache/ for 1 hour -->
<wm-fetch src="https://api.github.com/repos/org/repo/releases/latest"
  headers="Accept: application/vnd.github+json"
  cached="3600"
  default="{}" />
```

Run a build-time shell command and inject its **stdout** with `<wm-exec>` (inherits `.env`, `WMAKE_INPUT`, `WMAKE_OUT`, `WMAKE_MODE`, `WMAKE_URL`, and `WMAKE_SLUG`; trailing newlines are trimmed unless `trim="false"`):

```html
<!-- Embed current commit hash -->
<wm-exec cmd="git rev-parse --short HEAD" default="dev" />

<!-- Transform data with jq, cached for 1 hour -->
<wm-exec cmd="jq -r '.version' package.json" cached="3600" />
```

Add `escape="true"` to HTML-escape output. Run `wmake build --offline` to serve cached responses without hitting the network, or `--no-exec` to disable `<wm-exec>`.

## Build Phases (`[pre]` and `[post]`)

Builds run in three phases:

1. **`[pre]`**: `[pre]<name>.<ext>` runs first; `<wm-iter>` scans `src/pages/` (`accept` defaults to `*.md`).
2. **Main**: copies `static/` and renders regular `.html`, `[each].html`, `[list].html`, and `<wm-emit>` pages.
3. **`[post]`**: `[post]<name>.<ext>` runs last, strips the `[post]` prefix from the output name, and `<wm-iter>` scans generated artifacts in `out/` (`accept` defaults to `*.html`). Artifacts expose `url` and `slug`, plus preserved frontmatter and computed keys on `.html` pages.

**`src/pages/[post]sitemap.xml`** -> `out/sitemap.xml`:

```xml
<?xml version="1.0" encoding="UTF-8"?>
<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">
<wm-iter src="." depth="0">
  <url>
    <loc><wm-getenv key="SITE_URL" /><wm-meta key="url" /></loc>
  </url>
</wm-iter>
</urlset>
```

**`src/pages/[post]rss.xml`** -> `out/rss.xml`:

```xml
<?xml version="1.0" encoding="UTF-8"?>
<rss version="2.0">
<channel>
  <title><wm-getenv key="SITE_TITLE" /></title>
  <link><wm-getenv key="SITE_URL" /></link>
<wm-iter src="blog" depth="1" ignore="index.html" sort="-date">
  <item>
    <title><wm-meta key="title" /></title>
    <link><wm-getenv key="SITE_URL" /><wm-meta key="url" /></link>
    <description><wm-meta key="desc" default="" /></description>
    <wm-if cond="exist" key="date"><pubDate><wm-meta key="date" format="rfc822" /></pubDate></wm-if>
  </item>
</wm-iter>
</channel>
</rss>
```

## npm Hooks and CLI

External asset toolchains (Tailwind, esbuild, Sass, etc.) plug in through `package.json` scripts:

1. If `package.json` has `dependencies` or `devDependencies` and `node_modules/` is missing, `wmake` runs `npm install`.
2. `"wmake:pre"` runs before copying `static/` and rendering pages.
3. `"wmake:post"` runs after rendering and pruning `out/`.

Both hooks receive `WMAKE_INPUT` (absolute project root), `WMAKE_OUT` (absolute output directory), `WMAKE_MODE` (`"build"` or `"serve"`), and `.env` variables not already set in the OS environment. Write compiled bundles straight into `$WMAKE_OUT/` (e.g. `$WMAKE_OUT/app.css`, `$WMAKE_OUT/app.js`) so they stay out of `static/` and do not trigger `wmake serve` rebuild loops.

- **`wmake serve`**: Watches `src/`, `static/`, `package.json`, `.env`, and external `[each].html` `src:` directories; live-reloads tabs over SSE with an in-browser status/error overlay; press `r` for a manual rebuild or `Ctrl+C` to exit.
- **`wmake build`**: Production build (`-o` defaults to `<input>/out`). Useful flags: `--drafts`, `--no-npm`, `--no-exec`, `--offline`, `--allow-root <dir>`, `-i <dir>`, `-o <dir>`, `-j <threads>`.
- **`wmake skill`**: Prints the bundled agent skill (`SKILL.md`) to stdout (e.g. `wmake skill > ~/.config/agent/wmake/SKILL.md`).

## Tag Reference

| Tag | Purpose |
| --- | --- |
| `<wm-md />` | Insert rendered Markdown HTML (with heading `id`s) |
| `<wm-toc [min="2"] [max="4"] />` | Insert table of contents from Markdown headings |
| `<wm-meta key="..." [type="comp\|page"] [default="..."] [raw="true"] [format="..."] />` | Insert component/page metadata (with optional ISO-8601 date formatting) |
| `<wm-comp src="..." [prop="..."]>...</wm-comp>` | Invoke a component or layout from `src/comp/` |
| `<wm-comp-body [name="..."] />` | Insert caller's default or named slot inside a component |
| `<wm-slot name="...">...</wm-slot>` | Fill a named slot inside `<wm-comp>` |
| `<wm-iter [type="files\|split\|json"] [src] [key] [depth] [accept] [ignore] [where] [cond] [value] [group] [sep] [sort] [missing] [limit] [require] [paginate] [headers] [cached]>...</wm-iter>` | Repeat block per file, grouped value, delimited item, or JSON array item |
| `<wm-emit slug="..."\|path="...">...</wm-emit>` | Emit rendered body as a standalone file in `out/` |
| `<wm-if cond="exist\|eq\|neq\|match\|nmatch\|contains\|ncontains\|gt\|gte\|lt\|lte" [type="page\|comp\|env\|slot"] [key="..."] [value="..."]>` | Conditional block |
| `<wm-else>...</wm-else>` | Optional fallback inside `<wm-if>` |
| `<wm-getenv key="..." [default="..."] [raw="true"] />` | Insert OS or `.env` environment variable |
| `<wm-fetch src="..." [default="..."] [escape="true"] [strip="frontmatter"] [headers="..."] [cached="3600"] />` | Inject local file or HTTP(S) URL at build time |
| `<wm-exec cmd="..." [default="..."] [escape="true"] [strip="frontmatter"] [trim="false"] [cached="3600"] />` | Run a build-time command and inject its stdout |
