---
title: Complete Guide to webmake
desc: Everything you need to know about routing, layouts, Markdown collections, conditionals, feeds, and npm hooks
date: 2026-01-02
tags: guide, docs
---

`webmake` is an HTML-first static site generator. There is no client-side framework, no JavaScript router, and no config file to maintain. You write plain HTML, reusable HTML components, and Markdown files—and `webmake` compiles everything into static files inside `out/`.

This guide walks through every concept with concrete examples so you can build and customize your site from scratch.

---

## The Mental Model

Every `webmake` project follows one folder structure:

```text
my-site/
├── static/                     # Copied as-is to out/static/
│   └── css/style.css           #   -> /static/css/style.css
├── package.json                # Optional: npm tools & build hooks
└── src/
    ├── comp/                   # Reusable HTML layouts & components
    │   ├── base.html
    │   ├── nav.html
    │   └── blog/card.html
    └── pages/                  # Every public route, post, and feed
        ├── index.html          #   -> /index.html
        ├── about.html          #   -> /about.html
        ├── sitemap[post].xml   #   -> /sitemap.xml
        ├── rss[post].xml       #   -> /rss.xml
        └── blog/
            ├── [each].html     #   template for *.md in src/pages/blog/
            ├── [list].html     #   -> /blog/index.html
            └── hello-world.md  #   -> /blog/hello-world.html
```

Think of the three folders like this:
1. **`static/`** — Untouched assets (CSS, images, fonts, PDFs). Always published under `/static/...` so they can never collide with page URLs.
2. **`src/comp/`** — Reusable HTML building blocks (page shells, navbars, footers, cards). Never published directly as pages; only included by pages or other components.
3. **`src/pages/`** — Your actual routes. `.html` files become pages, `.md` files become pages via `[each].html`, `[list].html` becomes a directory's `index.html`, and `[pre]`/`[post]` files generate auxiliary outputs like sitemaps and RSS feeds.

Any other file type inside `src/` (such as `src/main.ts` or `src/styles.css`) is ignored by `webmake` so you can freely keep TypeScript or Tailwind source files right inside `src/`.

### Routing Rules & Safety Checks

| File in your project | Generated output | Rule |
| --- | --- | --- |
| `static/img/logo.png` | `out/static/img/logo.png` | Copied verbatim |
| `src/pages/about.html` | `out/about.html` | Rendered with `<wm-*>` tags |
| `src/pages/blog/[each].html` + `src/pages/blog/post.md` | `out/blog/post.html` | `[each].html` applies to `.md` files in the **same folder** |
| `src/pages/blog/[list].html` | `out/blog/index.html` | Cannot coexist with `src/pages/blog/index.html`; supports `paginate="N"` (`2.html`, `3.html`, …) |
| `src/pages/tags/[tag].html` | `out/tags/<tag>.html` | Generates one page per unique tag in frontmatter `tags:` |
| `src/pages/sitemap[post].xml` | `out/sitemap.xml` | Runs after main pages; iterates files in `out/` |

Two built-in safety guards prevent silent mistakes:
- If a `.md` file sits in a folder without `[each].html`, the build fails with an error instead of silently dropping your post.
- When you delete a page or static file and rebuild, `webmake` automatically removes the stale file (and any empty directories) from `out/`.

---

## Layouts & Components (`src/comp/`)

In `webmake`, a layout and a component are the exact same primitive: an HTML file inside `src/comp/`.

### Example: Creating a shared page layout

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

Now wrap a page in `src/pages/about.html`:

```html
<wm-comp src="/base.html" title="About" desc="About this site">
  <h1>About Me</h1>
  <p>Hello from webmake.</p>
</wm-comp>
```

When `webmake` builds `out/about.html`:
- `<wm-comp src="/base.html" ...>` loads `src/comp/base.html`.
- `title="About"` and `desc="About this site"` become available inside `base.html` via `<wm-meta key="title" />` and `<wm-meta key="desc" />`.
- Everything between `<wm-comp ...>` and `</wm-comp>` replaces `<wm-comp-body />`.
- `<wm-comp src="/nav.html" brand="My Site" />` is a self-closing component with no body, so it simply inserts `src/comp/nav.html`.

### Component Rules to Remember

- **Paths**: `src` is always relative to `src/comp/`. Leading `/` and `.html` are both optional—`src="/base.html"`, `src="base.html"`, and `src="/base"` all resolve to `src/comp/base.html`.
- **Attributes inside attributes**: You can pass `<wm-meta>` or `<wm-getenv>` inside component attributes, like `<wm-comp src="/base.html" title="<wm-meta key='title' />">`. They are evaluated in the **caller's** scope before being passed into the component.
- **Slot scoping**: Content passed to `<wm-comp-body />` keeps the **caller's** scope. If a component `outer` passes `<wm-meta key="title" />` into `inner`'s body, it reads `outer`'s `title`—not `inner`'s.
- **Escaping**: In `.html` and `.xml` outputs, `<wm-meta>` automatically escapes `&`, `<`, `>`, `"`, and `'` so quotes in a title never break HTML attributes or XML. Pass `raw="true"` if you explicitly want unescaped HTML.
- **Named slots**: A layout can declare additional named slots with `<wm-comp-body name="head" />` and callers can fill them with `<wm-slot name="head">...</wm-slot>` (for example, page-specific CSS or `<meta>` tags).
- **Cycle protection**: Circular includes (`a.html` -> `b.html` -> `a.html`) fail the build cleanly with `file:line:col`.

---

## Markdown Collections (`[each].html` & `[list].html`)

To turn a folder into a blog, docs section, or portfolio, add Markdown files plus `[each].html` and `[list].html`.

### 1. Write a Markdown file with frontmatter

Every `.md` file can start with a `---` frontmatter block containing arbitrary `key: value` pairs:

```markdown
---
title: My First Post
desc: A short summary for cards and meta tags
author: Alex
date: 2026-01-15
tags: web, notes
---

Write standard **GitHub Flavored Markdown** here: headings, lists,
fenced code blocks, tables, blockquotes, ~~strikethrough~~, and task lists.
```

In addition to your custom frontmatter keys, `webmake` automatically generates computed keys for every Markdown file:
- **`url`** — the output URL (e.g., `/blog/my-first-post.html`)
- **`slug`** — the filename without extension (e.g., `my-first-post`)
- **`prev_url` / `prev_title`** and **`next_url` / `next_title`** — links to adjacent posts in the same folder (ordered chronologically by `date`)
- **Heading anchors & `<wm-toc />`** — Markdown headings automatically get unique `id="..."` attributes, and `<wm-toc min="2" max="4" />` renders a table of contents for the active post.
- **Drafts** — setting `draft: true` in frontmatter hides the post from `webmake build` (and from `[list]`, `[tag]`, RSS, and sitemaps) while still showing it during `webmake serve` (or `webmake build --drafts`).

### 2. Define the per-post template (`[each].html`)

Put `src/pages/blog/[each].html` in the same folder:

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

`<wm-md />` inserts the rendered HTML body of the Markdown file. Notice how `<wm-meta>` works uniformly for both component args and Markdown frontmatter:
- Inside a component, **component args shadow page metadata** (`comp` checked first, then `page`).
- If you ever need to force one source explicitly, add `type="page"` or `type="comp"` (e.g., `<wm-meta key="title" type="page" />`).

### 3. Build an index page (`[list].html` & `<wm-iter>`)

Create a card component in `src/comp/blog/card.html`:

```html
<a href="<wm-meta key='url' />">
  <h2><wm-meta key="title" /></h2>
  <wm-if cond="exist" type="page" key="desc">
    <p><wm-meta key="desc" /></p>
  </wm-if>
</a>
```

Then iterate over your posts in `src/pages/blog/[list].html` (which outputs `out/blog/index.html`):

```html
<wm-comp src="/base.html" title="Blog" desc="All posts">
  <h1>Blog</h1>
  <wm-iter sort="-date" ignore="draft-*.md">
    <wm-comp src="/blog/card.html" />
  </wm-iter>
</wm-comp>
```

Inside `<wm-iter>`, each matched file becomes the active page context—so `<wm-meta>` and `<wm-md />` inside the loop read from that iterated file.

### Useful `<wm-iter>` Recipes

Show the 5 newest blog posts on `src/pages/index.html`:

```html
<wm-iter src="blog" depth="1" sort="-date" limit="5">
  <wm-comp src="/blog/card.html" />
</wm-iter>
```

Scan nested subdirectories (e.g., `src/pages/blog/2026/*.md`):

```html
<wm-iter src="blog" depth="2" sort="-date">
  <wm-comp src="/blog/card.html" />
</wm-iter>
```

| `<wm-iter>` attribute | Default | Behavior |
| --- | --- | --- |
| `src` | `.` | Starting folder relative to current page (leading `/` starts from `src/pages/`) |
| `depth` | `1` | `1` = same folder, `2` = +1 subdir level, `0` = unlimited |
| `accept` | `*.md` | Comma-separated glob patterns (`*`, `?`) to include |
| `ignore` | *(empty)* | Comma-separated glob patterns to exclude |
| `sort` | *(path asc)* | Frontmatter key ascending (`date`) or descending (`-date`) |
| `limit` | *(unlimited)* | Maximum items to emit (applied **after** `sort`) |
| `paginate` | *(off)* | On `[list].html`, splits items across `index.html`, `2.html`, … and exposes `page_num`, `page_count`, `prev_page_url`, `next_page_url` |

---

## Conditionals, Environment Variables & Fetching External Files

### Missing Keys & Warnings

If `<wm-meta key="author" />` or `<wm-getenv key="SITE_URL" />` is missing and has no `default="..."`, `webmake` does **not** fail your build—it outputs an empty string and logs a yellow warning with the exact `file:line:col` so typos are easy to spot without forcing you to guard every field.

To silence a warning on an intentionally optional key, either provide `default="..."` or wrap the block in `<wm-if>`.

### `<wm-if>` and `<wm-else>`

```html
<!-- Render author only when set, otherwise fall back -->
<wm-if cond="exist" type="page" key="author">
  <span>By <wm-meta key="author" /></span>
  <wm-else>
  <span>By Staff</span>
  </wm-else>
</wm-if>

<!-- Include analytics only in production -->
<wm-if cond="eq" type="env" key="WEBMAKE_ENV" value="prod">
  <script defer src="/static/analytics.js"></script>
</wm-if>

<!-- Glob-match frontmatter tags -->
<wm-if cond="match" type="page" key="tags" value="*guide*">
  <span class="tag">Guide</span>
</wm-if>
```

- **`type`**: `page` (frontmatter/computed keys), `comp` (component args), or `env` (OS environment variables).
- **`cond`**: `exist` (present and non-empty), `eq`, `neq`, or `match` (glob pattern match against `value`).

### `<wm-getenv>`

Reads any OS environment variable at build time (works in bodies, `<title>`, quoted attributes, and component args):

```html
<link rel="canonical" href="<wm-getenv key='SITE_URL' default='https://example.com' /><wm-meta key='url' />">
```

### `<wm-fetch>`

Injects a local file (relative to the site root) or a remote `http://`/`https://` URL at build time:

```html
<!-- Inline a local SVG file verbatim -->
<wm-fetch src="assets/logo.svg" />

<!-- Pull a centrally managed robots.txt with an offline fallback -->
<wm-fetch src="https://example.com/shared/robots.txt" default="User-agent: *" />
```

Content is inserted verbatim by default; add `escape="true"` if you want HTML escaping.

---

## Build Phases (`[pre]` and `[post]`) — Sitemaps & RSS

`webmake` runs every build in three ordered phases:
1. **`[pre]` phase** — files named `<name>[pre].<ext>` run first and `<wm-iter>` iterates **source files** in `src/pages/`.
2. **Main phase** — copies `static/` and renders regular `.html`, `[each].html`, and `[list].html` pages.
3. **`[post]` phase** — files named `<name>[post].<ext>` run last, strip `[post]` from their output filename, and `<wm-iter>` iterates **every generated artifact in `out/`** (while keeping frontmatter metadata attached to Markdown-generated HTML pages!).

That makes generating `sitemap.xml` and `rss.xml` trivial with no plugins:

**`src/pages/sitemap[post].xml`** -> `out/sitemap.xml`:

```xml
<?xml version="1.0" encoding="UTF-8"?>
<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">
<wm-iter src="." depth="0" accept="*.html">
  <url>
    <loc>https://example.com<wm-meta key="url" /></loc>
  </url>
</wm-iter>
</urlset>
```

**`src/pages/rss[post].xml`** -> `out/rss.xml`:

```xml
<?xml version="1.0" encoding="UTF-8"?>
<rss version="2.0">
<channel>
  <title>My Site</title>
  <link>https://example.com</link>
<wm-iter src="blog" depth="1" accept="*.html" ignore="index.html" sort="-date">
  <item>
    <title><wm-meta key="title" /></title>
    <link>https://example.com<wm-meta key="url" /></link>
    <description><wm-meta key="desc" default="" /></description>
  </item>
</wm-iter>
</channel>
</rss>
```

---

## Working with npm Tools (Tailwind, TypeScript, esbuild)

`webmake` stays library-agnostic and orchestrates any frontend tool through standard `package.json` scripts:

1. If `package.json` declares `dependencies` or `devDependencies` and `node_modules/` is missing, `webmake` automatically runs `npm install`.
2. `"webmake:pre"` runs **before** copying `static/` and rendering pages.
3. `"webmake:post"` runs **after** rendering and pruning `out/`.

Both hooks receive three environment variables:
- `WEBMAKE_INPUT` — absolute path to the project root
- `WEBMAKE_OUT` — absolute path to the output directory
- `WEBMAKE_MODE` — `"build"` during `webmake build`, or `"serve"` during `webmake serve`

> Tip: Have `webmake:post` write compiled CSS/JS directly into `$WEBMAKE_OUT/static/` instead of `static/`. That keeps generated bundles out of git and prevents file-watcher loops during `webmake serve`.

Pass `--no-npm` to `webmake build` or `webmake serve` to skip npm checks and hooks.

---

## Dev Server & Workflow

Run `webmake serve` while developing:
- Watches `src/`, `static/`, and `package.json` and rebuilds automatically on save.
- Live-reloads open browser tabs over Server-Sent Events (the dev script is injected into HTTP responses only—`out/` on disk stays clean).
- Shows a compact `webmake` status pill in the bottom-left corner of the page (green = ready, yellow = warnings, red = error console opens automatically with `file:line:col`, gray = disconnected; restarts auto-reload the tab).
- Press `r` in the terminal to force a rebuild, or `Ctrl+C` to exit.

Run `webmake build` for production—this sets `WEBMAKE_MODE=build` (so the `full` template automatically minifies Tailwind CSS and TypeScript) and prunes stale files from `out/`.

---

## Tag Quick Reference

| Tag | Purpose |
| --- | --- |
| `<wm-md />` | Insert rendered Markdown HTML (with auto heading `id`s) |
| `<wm-toc [min="2"] [max="4"] />` | Insert table of contents from Markdown headings |
| `<wm-meta key="..." [type="comp\|page"] [default="..."] [raw="true"] />` | Insert component or page metadata |
| `<wm-comp src="..." [arg="..."]>...</wm-comp>` | Invoke a component/layout from `src/comp/` |
| `<wm-comp-body [name="..."] />` | Insert caller's default or named slot inside a component |
| `<wm-slot name="...">...</wm-slot>` | Fill a named slot when invoking `<wm-comp>` |
| `<wm-iter [src] [depth] [accept] [ignore] [sort] [limit]>...</wm-iter>` | Repeat block per matching file |
| `<wm-if cond="exist\|eq\|neq\|match" type="page\|comp\|env" key="..." [value="..."]>` | Conditional block |
| `<wm-else>...</wm-else>` | Optional fallback inside `<wm-if>` |
| `<wm-getenv key="..." [default="..."] [raw="true"] />` | Insert environment variable |
| `<wm-fetch src="..." [default="..."] [escape="true"] />` | Inject local file or HTTP(S) URL at build time |
