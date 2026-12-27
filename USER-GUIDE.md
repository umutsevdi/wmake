# webmake User Guide

`webmake` is an HTML-first static site generator. You write plain HTML templates extended with `<webmake-*>` tags and Markdown files, and `webmake` builds your site into static HTML.

---

## CLI Usage

### Initialize a new project

```bash
webmake init [dir] [OPTIONS]
```

Running `webmake init` in an interactive terminal launches a guided setup wizard to choose the directory, site title, base URL, starter template (`blog` or `minimal`), and optional `git init` / `npm install`.

| Option | Default | Description |
| --- | --- | --- |
| `dir` | `.` | Target project directory |
| `-t, --template <name>` | `blog` | Starter template: `blog` (includes `[each]`, `[list]`, `sitemap[post].xml`, `rss[post].xml`) or `minimal` |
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
| `-h, --help` | | Print help message |

Examples:

```bash
webmake init my-site
webmake build -i ./my-site -o ./out
```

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
- **`pages/**/*.html`** — Regular HTML pages are processed for `<webmake-*>` tags and written to the same relative path under `out/`.
- **`pages/<dir>/[each].html`** — Applied to every `.md` file in the **same directory** (`pages/<dir>/<name>.md` -> `out/<dir>/<name>.html`). Subdirectories need their own `[each].html` if they contain `.md` files. A `.md` file in a directory without `[each].html` fails the build.
- **`pages/<dir>/[list].html`** — Rendered to `out/<dir>/index.html`. Having both `index.html` and `[list].html` in the same directory fails the build.
- **`pages/<dir>/<name>[pre].<ext>`** — Runs **before** the main HTML phase and writes to `out/<dir>/<name>.<ext>`. Inside a `[pre]` file, `<webmake-iter>` iterates over source files in `pages/`.
- **`pages/<dir>/<name>[post].<ext>`** — Runs **after** the main HTML and static phases and writes to `out/<dir>/<name>.<ext>` (works with any text/XML/HTML extension, such as `sitemap[post].xml` or `rss[post].xml`). Inside a `[post]` file, `<webmake-iter>` iterates over generated output artifacts in `out/` (preserving frontmatter metadata on Markdown-generated HTML pages).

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

### `<webmake-md />`

Inserts the rendered HTML body of the active Markdown file (inside `[each].html` or inside a `<webmake-iter>` block).

```html
<main>
  <webmake-md />
</main>
```

### `<webmake-md-meta key="..." [default="..."] />`

Inserts a frontmatter or computed metadata value for the active Markdown file. If the key is missing, outputs `default` (or an empty string if omitted).

Works in element bodies, `<title>`, and inside quoted HTML attribute values:

```html
<title><webmake-md-meta key="title" /></title>
<meta name="description" content="<webmake-md-meta key='desc' />">
<p>By <webmake-md-meta key="author" default="Anonymous" /></p>
<a href="<webmake-md-meta key='url' />"><webmake-md-meta key="title" /></a>
```

### `<webmake-iter>`

Iterates over matching Markdown files and repeats its inner HTML once per match. Inside `<webmake-iter>`, the currently iterated file becomes the active Markdown context for `<webmake-md-meta>` and `<webmake-md />`.

Works in `[list].html` as well as any regular `.html` page or component.

| Attribute | Default | Description |
| --- | --- | --- |
| `src` | `.` | Starting directory relative to the current page (prefix with `/` to resolve relative to `pages/`) |
| `depth` | `1` | Directory traversal depth (`1` = same directory only, `2` = +1 subdir level, `0` = unlimited) |
| `accept` | `*.md` | Comma-separated glob pattern(s) (`*`, `?`) files must match |
| `ignore` | *(empty)* | Comma-separated glob pattern(s) to exclude |
| `sort` | *(path asc)* | Frontmatter key to sort by ascending (`date`) or descending (`-date`) |

Example in `pages/blog/[list].html`:

```html
<webmake-iter ignore="draft-*.md" sort="-date">
  <article>
    <h2><a href="<webmake-md-meta key='url' />"><webmake-md-meta key="title" /></a></h2>
    <p><webmake-md-meta key="desc" /></p>
  </article>
</webmake-iter>
```

Example in `pages/index.html` listing posts across nested subdirectories:

```html
<webmake-iter src="blog" depth="2" sort="-date">
  <li><a href="<webmake-md-meta key='url' />"><webmake-md-meta key="title" /></a></li>
</webmake-iter>
```

### Components & Layouts (`comp/`)

Components and layouts are unified under `comp/`. Any `.html` file in `comp/` can be invoked with `<webmake-comp>`, receive arguments via `<webmake-comp-meta>`, and wrap caller content via `<webmake-content />`.

#### `<webmake-comp src="..." [arg="val" ...]>`

- `src` — Path relative to `comp/` (leading `/` and `.html` extension are both optional; e.g., `src="/base.html"`, `src="base.html"`, and `src="/base"` all resolve to `comp/base.html`).
- Any other attributes are passed to the component as metadata. `<webmake-md-meta>` and `<webmake-comp-meta>` tags inside attribute values are evaluated in the caller's scope before being passed.
- Missing components and circular component inclusions fail the build.

#### `<webmake-comp-meta key="..." [default="..."] />`

Reads an argument passed to the current component. Works in element bodies, `<title>`, and quoted attribute values.

#### `<webmake-content />`

Slot placeholder inside a component that expands to the inner HTML passed between `<webmake-comp ...>` and `</webmake-comp>`. Slot content is evaluated in the **caller's** scope (preserving the caller's `<webmake-comp-meta>`, `<webmake-content />`, and active Markdown context).

---

## Complete Example

**`comp/nav.html`**
```html
<nav>
  <a href="/"><webmake-comp-meta key="brand" default="webmake" /></a>
  <a href="/blog/index.html">Blog</a>
</nav>
```

**`comp/base.html`**
```html
<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="UTF-8">
  <title><webmake-comp-meta key="title" default="My Site" /></title>
  <meta name="description" content="<webmake-comp-meta key='desc' />">
  <link rel="stylesheet" href="/static/css/style.css">
</head>
<body>
  <webmake-comp src="/nav.html" brand="My Site" />
  <main>
    <webmake-content />
  </main>
</body>
</html>
```

**`comp/blog/card.html`**
```html
<article>
  <h2><a href="<webmake-md-meta key='url' />"><webmake-md-meta key="title" /></a></h2>
  <p><webmake-md-meta key="desc" /></p>
</article>
```

**`pages/blog/[each].html`**
```html
<webmake-comp
  src="/base.html"
  title="<webmake-md-meta key='title' />"
  desc="<webmake-md-meta key='desc' />">
  <article>
    <h1><webmake-md-meta key="title" /></h1>
    <p>By <webmake-md-meta key="author" default="Anonymous" /></p>
    <webmake-md />
  </article>
</webmake-comp>
```

**`pages/blog/[list].html`**
```html
<webmake-comp src="/base.html" title="Blog" desc="All posts">
  <h1>Blog</h1>
  <webmake-iter ignore="draft-*.md" sort="-date">
    <webmake-comp src="/blog/card.html" />
  </webmake-iter>
</webmake-comp>
```

**`pages/sitemap[post].xml`**
```xml
<?xml version="1.0" encoding="UTF-8"?>
<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">
<webmake-iter src="." depth="0" accept="*.html">
  <url>
    <loc>https://example.com<webmake-md-meta key="url" /></loc>
  </url>
</webmake-iter>
</urlset>
```
