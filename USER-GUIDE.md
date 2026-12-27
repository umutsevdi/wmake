# webmake User Guide

`webmake` is an HTML-first static site generator. You write plain HTML templates extended with `<wm-*>` tags and Markdown files, and `webmake` builds your site into static HTML.

---

## CLI Usage

### Initialize a new project

```bash
webmake init [dir] [OPTIONS]
```

Running `webmake init` in an interactive terminal launches a guided setup wizard to choose the directory, site title, base URL, starter template (`blog`, `full`, or `minimal`), and optional `git init` / `npm install`.

| Option | Default | Description |
| --- | --- | --- |
| `dir` | `.` | Target project directory |
| `-t, --template <name>` | `blog` | Starter template: `blog`, `full` (Tailwind CSS v4 + TypeScript + esbuild), or `minimal` |
| `--title <text>` | `My Site` | Site title |
| `--url <url>` | `https://example.com` | Base URL used in generated sitemap/RSS |
| `--git` | off | Run `git init` after creating files |
| `--npm` | off | Run `npm install` after creating files |
| `-f, --force` | off | Overwrite existing files |
| `-y, --yes` | off | Skip interactive wizard and use CLI options/defaults |

### Build a site

```bash
webmake [build] [OPTIONS]
```

Running bare `webmake` defaults to `build`.

| Option | Default | Description |
| --- | --- | --- |
| `-i, --input <dir>` | `.` | Site root directory (must contain `pages/`) |
| `-o, --output <dir>` | `out` | Output directory |
| `-j, --jobs <n>` | `0` | Worker thread count (`0` = automatic) |
| `--no-npm` | off | Skip automatic `npm install` and `package.json` hook scripts |
| `-h, --help` | | Print help message |

Examples:

```bash
webmake init my-site
webmake build -i ./my-site -o ./out
webmake serve -i ./my-site -p 8080
```

### Serve locally (dev daemon mode)

```bash
webmake serve [OPTIONS]
```

Builds the site, starts a local HTTP server, watches `pages/`, `comp/`, `static/`, `src/`, and `package.json` for changes, automatically rebuilds, and live-reloads open browser tabs over Server-Sent Events (the live-reload snippet is injected into served HTML responses only—files on disk in `out/` remain untouched).

| Option | Default | Description |
| --- | --- | --- |
| `-i, --input <dir>` | `.` | Site root directory |
| `-o, --output <dir>` | `out` | Output directory |
| `-j, --jobs <n>` | `0` | Worker thread count (`0` = automatic) |
| `--no-npm` | off | Skip automatic `npm install` and `package.json` hook scripts |
| `--host <addr>` | `127.0.0.1` | Bind address |
| `-p, --port <port>` | `8080` | HTTP port |
| `--poll <ms>` | `200` | File watcher poll interval in milliseconds |
| `--no-reload` | off | Disable browser live-reload injection |

---

## Directory Layout

A `webmake` site uses three top-level directories:

```text
my-site/
├── static/                 # Copied verbatim to out/static/
│   └── css/
│       └── style.css       # -> out/static/css/style.css
├── comp/                   # Reusable HTML components & layouts (optional)
│   ├── base.html
│   ├── nav.html
│   └── blog/
│       └── card.html
└── pages/                  # Site pages & markdown content (required)
    ├── index.html          # -> out/index.html
    ├── about.html          # -> out/about.html
    └── blog/
        ├── [each].html     # Template applied to every .md in pages/blog/
        ├── [list].html     # -> out/blog/index.html
        ├── first-post.md   # -> out/blog/first-post.html
        └── second-post.md  # -> out/blog/second-post.html
```

### Routing Rules

- **`static/**`** — Copied as-is to `out/static/**` so static assets never collide with generated pages. Reference them in HTML as `/static/...`.
- **`pages/**/*.html`** — Regular HTML pages are processed for `<wm-*>` tags and written to the same relative path under `out/`.
- **`pages/<dir>/[each].html`** — Applied to every `.md` file in the **same directory** (`pages/<dir>/<name>.md` -> `out/<dir>/<name>.html`). Subdirectories need their own `[each].html` if they contain `.md` files. A `.md` file in a directory without `[each].html` fails the build.
- **`pages/<dir>/[list].html`** — Rendered to `out/<dir>/index.html`. Having both `index.html` and `[list].html` in the same directory fails the build.
- **`pages/<dir>/<name>[pre].<ext>`** — Runs **before** the main HTML phase and writes to `out/<dir>/<name>.<ext>`. Inside a `[pre]` file, `<wm-iter>` iterates over source files in `pages/`.
- **`pages/<dir>/<name>[post].<ext>`** — Runs **after** the main HTML and static phases and writes to `out/<dir>/<name>.<ext>` (works with any text/XML/HTML extension, such as `sitemap[post].xml` or `rss[post].xml`). Inside a `[post]` file, `<wm-iter>` iterates over generated output artifacts in `out/` (preserving frontmatter metadata on Markdown-generated HTML pages).
- **Stale cleanup** — On every successful build, files in `out/` that are no longer produced by the build (and resulting empty directories) are automatically removed.

### `package.json` & `node_modules` Orchestration

When `package.json` is present in the site root (unless `--no-npm` is passed):

1. If `dependencies` or `devDependencies` is non-empty and `node_modules/` does not exist, `webmake` automatically runs `npm install`.
2. If `"webmake:pre"` is defined in `package.json` `"scripts"`, `webmake` runs `npm run webmake:pre` **before** copying `static/` and rendering pages.
3. If `"webmake:post"` is defined in `package.json` `"scripts"`, `webmake` runs `npm run webmake:post` **after** rendering and stale-file pruning (ideal for CSS/JS tools like Tailwind or esbuild scanning `out/`). Both hooks receive `WEBMAKE_INPUT`, `WEBMAKE_OUT`, and `WEBMAKE_MODE` (`"build"` or `"serve"`) environment variables.

---

## Markdown & Frontmatter

Markdown files support an optional frontmatter block at the top of the file delimited by `---`:

```markdown
---
title: First Post
desc: Getting started with webmake
author: Alice
date: 2026-12-20
---

# Welcome

Supports **GitHub Flavored Markdown**, including ~~strikethrough~~,
tables, task lists, and autolinks.
```

- Any `key: value` pair is stored and accessible in templates. Surrounding single or double quotes around values are automatically stripped.
- `webmake` automatically populates two computed keys (unless explicitly set in frontmatter):
  - `url` — Output URL path (e.g., `/blog/first-post.html`)
  - `slug` — Filename stem (e.g., `first-post`)

---

## Template Tags

Templates are plain HTML—formatting, doctypes, comments, and standard HTML attributes are preserved as written.

### `<wm-md />`

Inserts the rendered HTML body of the active Markdown file (inside `[each].html` or inside a `<wm-iter>` block).

```html
<main>
  <wm-md />
</main>
```

### `<wm-meta key="..." [type="comp|page"] [default="..."] [raw="true"] />`

Inserts a metadata value from component arguments or the active page/Markdown frontmatter. When `type` is omitted, component arguments shadow page metadata (checks component args first, then page frontmatter). Pass `type="comp"` or `type="page"` to force one source explicitly. Values are automatically HTML/XML-escaped in `.html`/`.xml` outputs unless `raw="true"` is set.

If the key is missing, outputs `default`—or emits a build warning and outputs an empty string if no `default` is set. Works in element bodies, `<title>`, quoted HTML attribute values, and component arguments:

```html
<title><wm-meta key="title" /></title>
<meta name="description" content="<wm-meta key='desc' />">
<p>By <wm-meta key="author" default="Anonymous" /></p>
<a href="<wm-meta key='url' />"><wm-meta key="title" /></a>
```

### `<wm-getenv key="..." [default="..."] />`

Inserts the value of an environment variable at build time. If unset or empty, outputs `default`—or emits a build warning and outputs an empty string if no `default` is set. Works in element bodies, `<title>`, quoted attributes, and component arguments.

```html
<loc><wm-getenv key="SITE_URL" default="https://example.com" /><wm-meta key="url" /></loc>
```

### `<wm-if>` & `<wm-else>`

Conditionally renders its inner HTML at build time without failing the build when optional keys are absent.

| Attribute | Values | Description |
| --- | --- | --- |
| `type` | `page`, `comp`, `env` | Lookup source: active page/Markdown metadata, component arguments, or environment variables |
| `cond` | `exist`, `eq`, `neq`, `match` | Condition to evaluate (`match` uses glob patterns like `*cpp*` or comma-separated globs) |
| `key` | *(string)* | Key or environment variable name to inspect |
| `value` | *(string)* | Comparison value or glob pattern (for `eq`, `neq`, `match`) |

An optional `<wm-else>...</wm-else>` block inside `<wm-if>` renders when the condition is false:

```html
<wm-if cond="exist" type="comp" key="subtitle">
  <p class="subtitle"><wm-meta key="subtitle" /></p>
  <wm-else>
  <p class="subtitle">Default tagline</p>
  </wm-else>
</wm-if>

<wm-if cond="eq" type="env" key="WEBMAKE_ENV" value="prod">
  <script defer src="/static/analytics.js"></script>
</wm-if>

<wm-if cond="match" type="page" key="tags" value="*cpp*">
  <span>C++</span>
</wm-if>
```

### `<wm-iter>`

Iterates over matching files and repeats its inner HTML once per match. Inside `<wm-iter>`, the currently iterated file becomes the active page context for `<wm-meta>` and `<wm-md />`.

Works in `[list].html`, `[pre]`/`[post]` files, regular `.html` pages, and components.

| Attribute | Default | Description |
| --- | --- | --- |
| `src` | `.` | Starting directory relative to the current page (prefix with `/` to resolve relative to `pages/`) |
| `depth` | `1` | Directory traversal depth (`1` = same directory only, `2` = +1 subdir level, `0` = unlimited) |
| `accept` | `*.md` | Comma-separated glob pattern(s) (`*`, `?`) files must match |
| `ignore` | *(empty)* | Comma-separated glob pattern(s) to exclude |
| `sort` | *(path asc)* | Frontmatter key to sort by ascending (`date`) or descending (`-date`) |
| `limit` | *(unlimited)* | Maximum number of entries to render (applied after `sort`) |

Example in `pages/blog/[list].html`:

```html
<wm-iter ignore="draft-*.md" sort="-date">
  <article>
    <h2><a href="<wm-meta key='url' />"><wm-meta key="title" /></a></h2>
    <p><wm-meta key="desc" /></p>
  </article>
</wm-iter>
```

Example in `pages/index.html` listing posts across nested subdirectories:

```html
<wm-iter src="blog" depth="2" sort="-date">
  <li><a href="<wm-meta key='url' />"><wm-meta key="title" /></a></li>
</wm-iter>
```

### Components & Layouts (`comp/`)

Components and layouts are unified under `comp/`. Any `.html` file in `comp/` can be invoked with `<wm-comp>`, receive arguments via `<wm-meta>`, and wrap caller content via `<wm-comp-body />`.

#### `<wm-comp src="..." [arg="val" ...]>`

- `src` — Path relative to `comp/` (leading `/` and `.html` extension are both optional; e.g., `src="/base.html"`, `src="base.html"`, and `src="/base"` all resolve to `comp/base.html`).
- Any other attributes are passed to the component as metadata. `<wm-meta>` and `<wm-getenv>` tags inside attribute values are evaluated in the caller's scope before being passed.
- Missing components and circular component inclusions fail the build.

#### `<wm-comp-body />`

Slot placeholder inside a component that expands to the inner HTML passed between `<wm-comp ...>` and `</wm-comp>`. Slot content is evaluated in the **caller's** scope (preserving the caller's component args, `<wm-comp-body />`, and active page/Markdown context).

---

## Complete Example

**`comp/nav.html`**
```html
<nav>
  <a href="/"><wm-meta key="brand" default="webmake" /></a>
  <a href="/blog/index.html">Blog</a>
</nav>
```

**`comp/base.html`**
```html
<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="UTF-8">
  <title><wm-meta key="title" default="My Site" /></title>
  <meta name="description" content="<wm-meta key='desc' />">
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

**`comp/blog/card.html`**
```html
<article>
  <h2><a href="<wm-meta key='url' />"><wm-meta key="title" /></a></h2>
  <p><wm-meta key="desc" /></p>
</article>
```

**`pages/blog/[each].html`**
```html
<wm-comp
  src="/base.html"
  title="<wm-meta key='title' />"
  desc="<wm-meta key='desc' />">
  <article>
    <h1><wm-meta key="title" /></h1>
    <p>By <wm-meta key="author" default="Anonymous" /></p>
    <wm-md />
  </article>
</wm-comp>
```

**`pages/blog/[list].html`**
```html
<wm-comp src="/base.html" title="Blog" desc="All posts">
  <h1>Blog</h1>
  <wm-iter ignore="draft-*.md" sort="-date">
    <wm-comp src="/blog/card.html" />
  </wm-iter>
</wm-comp>
```

**`pages/sitemap[post].xml`**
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
