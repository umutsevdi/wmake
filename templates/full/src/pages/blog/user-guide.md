---
title: Complete Guide to wmake
desc: Routing, layouts, Markdown collections, conditionals, feeds, and npm build hooks
date: 2026-01-02
tags: guide, docs
---

`wmake` compiles plain HTML, reusable HTML components, and GitHub Flavored Markdown into static files under `out/`. Routes come from the folder structure under `src/pages/`, and `<wm-*>` tags handle layouts, loops, metadata, and conditionals.

## Project Structure

Every `wmake` project uses the same layout:

```text
my-site/
├── .env                        # Site-level build variables (SITE_TITLE, SITE_URL, ...)
├── static/                     # Copied verbatim to out/static/
│   └── css/style.css           #   -> /static/css/style.css
├── package.json                # Optional: npm dependencies and build hooks
└── src/
    ├── comp/                   # Reusable HTML layouts and components
    │   ├── base.html
    │   ├── nav.html
    │   └── blog/card.html
    └── pages/                  # Public routes, Markdown posts, and feeds
        ├── index.html          #   -> /
        ├── about.html          #   -> /about/
        ├── sitemap[post].xml   #   -> /sitemap.xml
        ├── rss[post].xml       #   -> /rss.xml
        └── blog/
            ├── [each].html     #   template for *.md in src/pages/blog/
            ├── [list].html     #   -> /blog/
            └── hello-world.md  #   -> /blog/hello-world/
```

- **`static/`**: Assets copied as-is (CSS, images, fonts, PDFs). Everything lands under `/static/...` so asset paths cannot collide with page routes.
- **`src/comp/`**: Reusable HTML files (page layouts, navbars, footers, cards). They are never emitted as standalone pages; they are only rendered when included by a page or another component.
- **`src/pages/`**: Output routes. `.html` files become pages, `.md` files render through `[each].html`, `[list].html` becomes the directory index, and `[pre]`/`[post]` files run before/after main pages for feeds or auxiliary files.

Other file types inside `src/` (such as `src/main.ts` or `src/styles.css`) are ignored by `wmake`, so TypeScript or Tailwind source files can live directly in `src/`.

### Routing Rules

| Source file | Output file | Notes |
| --- | --- | --- |
| `static/img/logo.png` | `out/static/img/logo.png` | Copied verbatim |
| `src/pages/about.html` | `out/about/index.html` (`/about/`) | Clean URLs by default (`404.html` stays `out/404.html`) |
| `src/pages/blog/[each].html` + `src/pages/blog/post.md` | `out/blog/post/index.html` (`/blog/post/`) | `[each].html` applies to `.md` files in the **same folder** |
| `src/pages/blog/[list].html` | `out/blog/index.html` (`/blog/`) | Cannot coexist with `src/pages/blog/index.html`; supports `paginate="N"` (`/blog/2/`, `/blog/3/`, ...) |
| `src/pages/sitemap[post].xml` | `out/sitemap.xml` | Runs after main pages and iterates generated files in `out/` |

If a `.md` file sits in a folder without `[each].html`, the build fails with an error instead of silently skipping the post. When you delete a source page or static file and rebuild, `wmake` removes the stale output file and any empty directories from `out/`.

## Layouts and Components (`src/comp/`)

Layouts and components are the same thing: HTML files inside `src/comp/`.

### Example: Shared page layout

Create `src/comp/base.html`:

```html
<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="UTF-8">
  <title><wm-meta key="title" default="My Site" /></title>
  <meta name="description" content="<wm-meta key='desc' default='' />">
  <link rel="stylesheet" href="/static/css/style.css">
</head>
<body>
  <wm-comp src="/nav.html" brand="My Site" />
  <main>
    <wm-comp-body />
  </main>
</body>
</html>
```

Wrap a page in `src/pages/about.html`:

```html
<wm-comp src="/base.html" title="About" desc="About this site">
  <h1>About Me</h1>
  <p>Hello from wmake.</p>
</wm-comp>
```

When `wmake` builds `out/about/index.html`:
- `<wm-comp src="/base.html" ...>` loads `src/comp/base.html`.
- `title="About"` and `desc="About this site"` are exposed inside `base.html` via `<wm-meta key="title" />` and `<wm-meta key="desc" />`.
- Everything inside `<wm-comp>...</wm-comp>` replaces `<wm-comp-body />`.
- `<wm-comp src="/nav.html" brand="My Site" />` is self-closing and inserts `src/comp/nav.html` with no body.

### Component Behavior

- **Paths**: `src` is relative to `src/comp/`. Leading `/` and `.html` are optional (`src="/base.html"`, `src="base.html"`, and `src="/base"` all resolve to `src/comp/base.html`).
- **Tags inside attributes**: You can nest `<wm-meta>`, `<wm-getenv>`, `<wm-if>`, or `<wm-iter>` inside quoted HTML attributes and component args (alternate quotes, e.g. `title="<wm-if cond='exist' key='title'><wm-meta key='title' /><wm-else>Untitled</wm-else></wm-if>"`, or escape inner quotes as `\"` / `\'`). They evaluate in the caller's scope before entering the component.
- **Slot scoping**: Body content passed to `<wm-comp-body />` keeps the caller's scope. If `outer` passes `<wm-meta key="title" />` into `inner`'s body, it reads `outer`'s `title`, not `inner`'s.
- **HTML/XML escaping**: In `.html` and `.xml` outputs, `<wm-meta>` escapes `&`, `<`, `>`, `"`, and `'` automatically so quotes in a title do not break attributes or XML. Pass `raw="true"` to insert unescaped HTML.
- **Named slots**: A layout can define extra slots with `<wm-comp-body name="head" />`, and callers fill them with `<wm-slot name="head">...</wm-slot>` (for example, page-specific `<link>` or `<meta>` tags).
- **Cycle detection**: Circular includes (`a.html` -> `b.html` -> `a.html`) fail the build with `file:line:col`.

### Scoped Styles and Scripts (`<style>` and `<script>`)

Components in `src/comp/` and pages in `src/pages/` can co-locate their own `<style>` and `<script>` tags with zero bundler setup:

- **`<style>` (scoped & hoisted)**: Selectors are scoped to that file's elements via `data-wm-<id>` (never leaking into `<wm-comp-body />` slots), `@keyframes` names are isolated automatically, and the tag is deduplicated and hoisted before `</head>`. Use `:global(...)` inside a scoped rule to style slotted or Markdown markup (e.g. `.prose :global(h2)`).
- **`<style global>` / `<style inline>`**: `global` hoists and deduplicates without scoping; `inline` keeps the tag verbatim at its call site.
- **`<script>` (isolated & hoisted)**: Body scripts are deduplicated per file, wrapped in an IIFE (or left module-scoped for `type="module"`), and hoisted before `</body>`. External `<script src="...">` tags are deduplicated by `src`. Scripts inside `<head>`, `<script inline>`, and non-JS data blocks (`type="application/ld+json"`) stay in place.
- **`<script scoped>`**: Runs once per component instance with `root` bound to each top-level element of that component (`document.querySelectorAll('[data-wm-<id>-root]').forEach((root) => { ... })`).
- **`<script lang="ts">`**: TypeScript type annotations (`interface`, `type`, `: Type`, `<T>`, `as`, `satisfies`, `!`) are stripped natively at build time with zero Node/JS tooling. Runtime-emitting TS constructs (`enum`, `namespace`, constructor parameter properties) fail the build with a diagnostic.

## Markdown Collections (`[each].html` and `[list].html`)

To build a blog, docs section, or portfolio, place Markdown files alongside `[each].html` and `[list].html`.

### 1. Frontmatter and Markdown

Any `.md` file can start with a `---` frontmatter block containing `key: value` pairs:

```markdown
---
title: My First Post
desc: A short summary for cards and meta tags
author: Umut
date: 2026-01-15
tags: web, notes
---

Write standard **GitHub Flavored Markdown** here: headings, lists,
fenced code blocks, tables, blockquotes, ~~strikethrough~~, and task lists.
```

Alongside your frontmatter keys, `wmake` computes these keys for every Markdown file (and `.html` pages can also start with a `---` frontmatter block for `title`, `desc`, `slug`, etc.):
- **`url`**: Clean output URL (e.g. `/blog/my-first-post/`). Cannot be overridden directly in frontmatter; set `slug:` instead.
- **`slug`**: Filename without extension (e.g. `my-first-post`), or set `slug: custom-name` in frontmatter to change both the output path and `url`.
- **`word_count`** and **`reading_time`**: Computed from the Markdown body (e.g. `"3 min read"`).
- **`prev_url` / `prev_title`** and **`next_url` / `next_title`**: Links to adjacent posts in the same folder ordered naturally by `order` (if present), otherwise `date`, otherwise path — or set `pager_sort: order` / `pager_sort: -date` in `[each].html`'s frontmatter.
- **Heading anchors and `<wm-toc />`**: Markdown headings receive unique `id="..."` attributes, and `<wm-toc min="2" max="4" />` generates a table of contents for the post.
- **Syntax highlighting**: Fenced code blocks with a recognized language tag (e.g. `cpp`, `html`, `css`, `js`, `ts`, `tsx`, `rust`, `go`, `python`, `bash`, `json`, `yaml`, `toml`, `xml`, `java`, `csharp`, `swift`, `dart`, `php`, `lua`, `cmake`, `make`, `dockerfile`, `powershell`, `markdown`) are highlighted at build time with zero client-side JS. Pages with highlighted code automatically receive light/dark default styles driven by 9 CSS variables you can override in `:root`: `--wm-code-bg`, `--wm-code-fg`, `--wm-code-font`, `--wm-color-keyword`, `--wm-color-class`, `--wm-color-function`, `--wm-color-string`, `--wm-color-number`, and `--wm-color-comment`.
- **Drafts**: Setting `draft: true` excludes the post from `wmake build` (including `[list]`, RSS, and sitemaps) while keeping it visible in `wmake serve` and `wmake build --drafts`.

### 2. Per-post template (`[each].html`)

Create `src/pages/blog/[each].html` in the same folder as your `.md` files (or add `src: content/blog` in `[each].html`'s frontmatter to pull Markdown files from a separate directory outside `src/pages/`):

```html
<wm-comp
  src="/base.html"
  title="<wm-meta key='title' />"
  desc="<wm-meta key='desc' default='' />">
  <article>
    <h1><wm-meta key="title" /></h1>
    <p><wm-meta key="date" /></p>
    <div class="prose">
      <wm-md />
    </div>
  </article>
</wm-comp>
```

`<wm-md />` inserts the rendered Markdown HTML. `<wm-meta>` reads both component arguments and page metadata:
- Inside a component, component arguments take precedence over page metadata (`comp` first, then `page`).
- Add `type="page"` or `type="comp"` to read one source explicitly (e.g. `<wm-meta key="title" type="page" />`).
- Format ISO-8601 dates with `format="..."` using presets (`rfc822`, `iso`, `date`) or `strftime` tokens (e.g. `<wm-meta key="date" format="%b %-d, %Y" />` or `<wm-meta key="date" format="rfc822" />`).

### 3. Index pages (`[list].html` and `<wm-iter>`)

Create a card component in `src/comp/blog/card.html`:

```html
<a href="<wm-meta key='url' />">
  <h2><wm-meta key="title" /></h2>
  <wm-if cond="exist" type="page" key="desc">
    <p><wm-meta key="desc" /></p>
  </wm-if>
</a>
```

Iterate over posts in `src/pages/blog/[list].html` (outputs `out/blog/index.html`):

```html
<wm-comp src="/base.html" title="Blog" desc="All posts">
  <h1>Blog</h1>
  <wm-iter sort="-date" ignore="draft-*.md">
    <wm-comp src="/blog/card.html" />
  </wm-iter>
</wm-comp>
```

Inside `<wm-iter>`, each matched file becomes the active page context, so `<wm-meta>` and `<wm-md />` read from that file.

### Common `<wm-iter>` Examples

Show the 5 newest blog posts on `src/pages/index.html`:

```html
<wm-iter src="blog" depth="1" sort="-date" limit="5">
  <wm-comp src="/blog/card.html" />
</wm-iter>
```

Scan nested subdirectories (e.g. `src/pages/blog/2026/*.md`):

```html
<wm-iter src="blog" depth="2" sort="-date">
  <wm-comp src="/blog/card.html" />
</wm-iter>
```

| Attribute | Default | Behavior |
| --- | --- | --- |
| `type` | `files` | `files`, `split`, or `json` |
| `src` | `.` | Starting folder for `files`, or local file / `http(s)://` URL for `type="json"` (optional when nested inside an outer JSON loop) |
| `key` | *(root)* | For `type="split"`: metadata key to split; for `type="json"`: dotted path to an array (e.g. `assets` or `data.items`) |
| `depth` | `1` | `1` = same folder, `2` = one subdir level deep, `0` = unlimited |
| `accept` | `*.md` (`*.html` in `[post]`) | Comma-separated glob patterns (`*`, `?`) to include |
| `ignore` | *(empty)* | Comma-separated glob patterns to exclude |
| `where` / `cond` / `value` | *(off)* | Filter matched items before `group`, `sort`, `limit`, and `paginate` using `<wm-if>`'s `cond` operators (`exist`, `eq`, `neq`, `match`, `nmatch`, `contains`, `ncontains`, `gt`, `gte`, `lt`, `lte`; `cond` defaults to `eq` when `value` is given, `exist` when omitted) |
| `group` / `sep` | *(off)* / `,` | Reduce matched files into unique values of any frontmatter key (`value`, `slug`, `item_count`); pass `sep=""` for unsplit strings |
| `sort` / `missing` | *(path asc)* / `warn` | Natural-sorted key ascending (`order`, `date`) or descending (`-date`). `missing` handles items lacking the key: `warn` (default), `last`, `first`, or `skip` |
| `cached` | `0` | For `type="json"` with `http(s)://` URLs: cache response in `.wmake-cache/` for `N` seconds |
| `limit` | *(unlimited)* | Maximum items to emit (applied after `sort`) |
| `paginate` | *(off)* | On `[list].html`, splits items across `/blog/`, `/blog/2/`, ... and exposes `page_num`, `page_count`, `prev_page_url`, and `next_page_url` |

Every `<wm-iter>` loop (`files`, `split`, and `json`) also exposes loop metadata via `<wm-meta>` and `<wm-if>`: `index` (0-based), `index1` (1-based), `first` (`true`/`false`), `last` (`true`/`false`), and `count`.

Generate standalone pages or auxiliary files from any `<wm-iter>` loop with `<wm-emit>` (`slug="..."` for a clean HTML route, or `path="..."` for an exact output path):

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

Iterate over a local JSON file or remote JSON API (including nested arrays):

```html
<wm-iter type="json" src="data/releases.json" sort="-version">
  <section class="release <wm-if cond='eq' key='first' value='true'>latest</wm-if>">
    <h2><wm-meta key="name" /></h2>
    <wm-iter type="json" key="assets">
      <a href="<wm-meta key='url' />"><wm-meta key="file" /></a>
    </wm-iter>
  </section>
</wm-iter>
```

## Conditionals, Environment Variables, and Fetching Files

### Missing Keys and Warnings

If `<wm-meta key="author" />` or `<wm-getenv key="SITE_URL" />` is missing and has no `default="..."`, `wmake` outputs an empty string and logs a warning with `file:line:col` instead of failing the build.

To silence a warning for an optional key, pass `default="..."` or wrap it in `<wm-if>`.

### `<wm-if>` and `<wm-else>`

```html
<!-- Render author only when set (omitting type checks comp then page) -->
<wm-if cond="exist" key="author">
  <span>By <wm-meta key="author" /></span>
  <wm-else>
  <span>By Staff</span>
  </wm-else>
</wm-if>

<!-- Include analytics only in production -->
<wm-if cond="eq" type="env" key="WMAKE_ENV" value="prod">
  <script defer src="/static/analytics.js"></script>
</wm-if>

<!-- Check whether a caller passed content into a named slot -->
<wm-if cond="exist" type="slot" key="head">
  <wm-comp-body name="head" />
</wm-if>

<!-- Glob-match frontmatter tags or compare numbers -->
<wm-if cond="match" type="page" key="tags" value="*guide*">
  <span class="tag">Guide</span>
</wm-if>
```

- **`type`**: optional (defaults to `comp` then `page`, matching `<wm-meta>`), or explicitly `page`, `comp`, `env`, or `slot` (omit `key` to test the default `<wm-comp-body />` slot).
- **`cond`**: `exist`, `eq`, `neq`, `match`, `nmatch` (comma-separated glob patterns), `contains`, `ncontains` (exact comma-separated item/slug match), `gt`, `gte`, `lt`, or `lte` (numeric/natural compare). Negated conditions (`neq`, `nmatch`, `ncontains`) warn when the tested key is missing.

### `<wm-getenv>`

Reads an OS environment variable at build time, falling back to a root `.env` file if present (OS variables take precedence):

```html
<link rel="canonical" href="<wm-getenv key='SITE_URL' /><wm-meta key='url' />">
```

### `<wm-fetch>`

Injects a local file (relative to the project root) or a remote `http://`/`https://` URL at build time:

```html
<!-- Inline a local SVG file verbatim -->
<wm-fetch src="static/logo.svg" />

<!-- Include a Markdown file without its YAML frontmatter -->
<wm-fetch src="content/resume.md" strip="frontmatter" />

<!-- Pull a shared robots.txt, cached for 1 hour, with an offline fallback -->
<wm-fetch src="https://example.com/shared/robots.txt" cached="3600" default="User-agent: *" />
```

Content is inserted verbatim by default; add `escape="true"` to HTML-escape it, `strip="frontmatter"` to drop leading `---` YAML frontmatter, and `cached="<seconds>"` to cache remote responses in `.wmake-cache/`. Pass `--offline` to `wmake build` or `wmake serve` to serve cached responses without hitting the network.

## Build Phases (`[pre]` and `[post]`)

`wmake` runs builds in three phases:

1. **`[pre]` phase**: Files named `<name>[pre].<ext>` run first, and `<wm-iter>` iterates source files in `src/pages/`.
2. **Main phase**: Copies `static/` and renders regular `.html`, `[each].html`, and `[list].html` pages (plus any files emitted via `<wm-emit>`).
3. **`[post]` phase**: Files named `<name>[post].<ext>` run last, strip `[post]` from the output filename, and `<wm-iter>` iterates generated files in `out/` (defaulting to `accept="*.html"`). Each artifact exposes `url` and `slug`, plus preserved frontmatter and computed keys on `.html` pages (`word_count`, `reading_time`, `page_num`, etc.).

This lets you generate `sitemap.xml` and `rss.xml` directly as templates:

**`src/pages/sitemap[post].xml`** -> `out/sitemap.xml`:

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

**`src/pages/rss[post].xml`** -> `out/rss.xml`:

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

## npm Hooks (Tailwind, TypeScript, esbuild)

`wmake` runs external frontend tools through standard `package.json` scripts:

1. If `package.json` lists `dependencies` or `devDependencies` and `node_modules/` does not exist, `wmake` runs `npm install`.
2. `"wmake:pre"` runs before copying `static/` and rendering pages.
3. `"wmake:post"` runs after rendering and pruning `out/`.

Both hooks receive three environment variables:
- `WMAKE_INPUT`: Absolute path to the project root.
- `WMAKE_OUT`: Absolute path to the output directory.
- `WMAKE_MODE`: `"build"` during `wmake build`, or `"serve"` during `wmake serve`.

Write compiled CSS/JS from `wmake:post` straight into `$WMAKE_OUT/static/` instead of `static/` so built bundles stay out of git and do not trigger the file watcher during `wmake serve`.

Pass `--no-npm` to `wmake build` or `wmake serve` to skip npm checks and hooks.

## Dev Server and Production Builds

Run `wmake serve` during development:
- Watches `src/`, `static/`, `package.json`, `.env`, and any external `[each].html` `src:` directories, rebuilding on save.
- Reloads open browser tabs over Server-Sent Events (the dev script is injected only in HTTP responses, leaving `out/` untouched on disk).
- Displays a status pill in the bottom-left corner of the page (green = ready, yellow = warnings, red = error console opens automatically with `file:line:col`, gray = disconnected; server restarts reload the tab).
- Press `r` in the terminal to trigger a manual rebuild, or `Ctrl+C` to exit.

Run `wmake build` for production. It sets `WMAKE_MODE=build` (enabling CSS/JS minification in the `full` template), skips drafts unless `--drafts` is passed, defaults `-o` to `<input>/out`, supports `--offline` to use `.wmake-cache/` without network requests, and prunes stale files from `out/`.

## Tag Reference

| Tag | Purpose |
| --- | --- |
| `<wm-md />` | Insert rendered Markdown HTML (with heading `id`s) |
| `<wm-toc [min="2"] [max="4"] />` | Insert table of contents from Markdown headings |
| `<wm-meta key="..." [type="comp\|page"] [default="..."] [raw="true"] [format="..."] />` | Insert component or page metadata (optional date formatting) |
| `<wm-comp src="..." [arg="..."]>...</wm-comp>` | Invoke a component or layout from `src/comp/` |
| `<wm-comp-body [name="..."] />` | Insert caller's default or named slot inside a component |
| `<wm-slot name="...">...</wm-slot>` | Fill a named slot inside `<wm-comp>` |
| `<wm-iter [type="files\|split\|json"] [src] [key] [depth] [accept] [ignore] [where] [cond] [value] [group] [sep] [sort] [missing] [limit] [paginate] [cached]>...</wm-iter>` | Repeat block per file, grouped value, delimited item, or JSON array item |
| `<wm-emit slug="..."\|path="...">...</wm-emit>` | Emit rendered body as a standalone file in `out/` |
| `<wm-if cond="exist\|eq\|neq\|match\|nmatch\|contains\|ncontains\|gt\|gte\|lt\|lte" [type="page\|comp\|env\|slot"] [key="..."] [value="..."]>` | Conditional block |
| `<wm-else>...</wm-else>` | Optional fallback inside `<wm-if>` |
| `<wm-getenv key="..." [default="..."] [raw="true"] />` | Insert OS or `.env` environment variable |
| `<wm-fetch src="..." [default="..."] [escape="true"] [strip="frontmatter"] [cached="3600"] />` | Inject local file or HTTP(S) URL at build time |
