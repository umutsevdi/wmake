---
name: wmake
description: >-
  Build, scaffold, and edit static websites with the wmake static site
  generator using <wm-*> HTML template tags, Markdown collections, build
  phases, and npm hooks. Use when working in a wmake site (src/comp/,
  src/pages/, [each].html, [list].html, [tag].html, or <wm-*> tags) or when
  the user asks to build, scaffold, or debug a wmake project.
disable-model-invocation: true
---

# wmake

`wmake` is a zero-config static site generator that compiles plain HTML, reusable HTML components (`<wm-*>` tags), and GitHub Flavored Markdown into `out/`. Folder structure defines all routes; external JS/CSS toolchains run via `package.json` hooks.

## CLI Reference

Run `wmake` non-interactively in agent workflows:

```bash
# Scaffold without launching the interactive TUI (always pass -y)
wmake init my-site -y -t blog --title "My Site" --url "https://example.com"
# Templates: minimal | blog | full (Tailwind v4 + TypeScript + esbuild)
# Optional flags: --git, --npm, -f/--force

# Production build (default subcommand; skips draft: true posts)
wmake build [-i .] [-o out] [-j 0] [--drafts] [--no-npm]

# Dev server (auto-headless when non-TTY; watches src/, static/, package.json)
wmake serve [-i .] [-o out] [--host 127.0.0.1] [-p 8080] [--poll 200] [--no-reload] [--no-npm]
```

## Project Layout and Routing

```text
site/
├── static/                  # Copied verbatim to out/static/
├── package.json             # Optional npm dependencies and wmake:pre / wmake:post hooks
└── src/
    ├── comp/                # Reusable HTML layouts & components (never emitted as pages)
    └── pages/               # Routes, Markdown collections, and [pre]/[post] templates
```

Other files inside `src/` (e.g. `src/main.ts`, `src/styles.css`) are ignored by `wmake` and can be compiled by npm hooks.

| Source | Output (`out/`) | URL | Rules |
| --- | --- | --- | --- |
| `static/css/app.css` | `out/static/css/app.css` | `/static/css/app.css` | Copied verbatim |
| `src/pages/index.html` | `out/index.html` | `/` | Root page |
| `src/pages/about.html` | `out/about/index.html` | `/about/` | Clean URLs for all `.html` except `index.html` and `404.html` |
| `src/pages/404.html` | `out/404.html` | `/404.html` | Kept at root (no folder wrapper) |
| `src/pages/blog/[each].html` + `post.md` | `out/blog/post/index.html` | `/blog/post/` | `[each].html` renders every `.md` in the **same folder** |
| `src/pages/blog/[list].html` | `out/blog/index.html` | `/blog/` | Cannot coexist with `index.html` in the same folder; paginated pages emit `/blog/2/`, `/blog/3/`, ... |
| `src/pages/tags/[tag].html` | `out/tags/<slug>/index.html` | `/tags/<slug>/` | One page per unique frontmatter tag; exposes `tag` & `tag_count` and auto-filters `<wm-iter>` by that tag |
| `src/pages/sitemap[post].xml` | `out/sitemap.xml` | `/sitemap.xml` | `[pre]`/`[post]` stripped from output filename |

Stale files in `out/` not produced by the current build are automatically pruned (along with empty directories).

## Template Tags (`<wm-*>`)

All 11 supported tags (unknown `<wm-*>` tags or unknown attributes fail the build with `file:line:col`):

| Tag | Allowed Attributes | Behavior |
| --- | --- | --- |
| `<wm-comp>` | `src` (required) + arbitrary props | Includes `src/comp/<src>`. Leading `/` and `.html` optional (`src="/base"` -> `src/comp/base.html`). Supports self-closing or body content. Detects include cycles. |
| `<wm-comp-body />` | `name` (optional) | Inserts caller's default body (no `name`) or named slot inside a component. Slot content evaluates in the **caller's** scope. |
| `<wm-slot>` | `name` (required) | Direct child of `<wm-comp>` that fills `<wm-comp-body name="..." />`. Must have closing `</wm-slot>`. |
| `<wm-meta />` | `key` (required), `type` (`comp`\|`page`), `default`, `raw` (`true`\|`false`) | Inserts component arg or page metadata. Default lookup order: `comp` then `page`. HTML/XML-escaped by default in `.html`/`.xml`/`.svg`; pass `raw="true"` for unescaped output. |
| `<wm-md />` | *(none)* | Inserts rendered GFM HTML for the active Markdown document (with unique heading `id`s). |
| `<wm-toc />` | `min` (`1`–`6`, default `2`), `max` (`1`–`6`, default `4`) | Emits `<nav class="wm-toc"><ul><li class="wm-toc-hN"><a href="#id">...</a></li></ul></nav>` for the active Markdown document. |
| `<wm-iter>` | File mode: `type`, `src`, `depth`, `accept`, `ignore`, `sort`, `limit`, `paginate`<br>Tag mode: `type="tags"`, `scope` (`page`\|`site`), `base` (default `/tags`), `sort`, `limit` | Repeats body per matched file or tag. Must have closing `</wm-iter>`. |
| `<wm-if>` | `cond` (`exist`\|`eq`\|`neq`\|`match`), `type` (`page`\|`comp`\|`env`), `key`, `value` (required for `eq`/`neq`/`match`) | Conditional block. `exist` is true when key is present and non-empty. `match` uses glob (`*`, `?`). Must have closing `</wm-if>`. |
| `<wm-else>` | *(none)* | Optional fallback directly inside `<wm-if>...</wm-if>`. |
| `<wm-getenv />` | `key` (required), `default`, `raw` (`true`\|`false`) | Reads OS environment variable at build time. Escaped like `<wm-meta>` unless `raw="true"`. |
| `<wm-fetch />` | `src` (required), `default`, `escape` (`true`\|`false`) | Injects local file (relative to project root) or `http://`/`https://` response verbatim at build time (`escape="true"` HTML-escapes it). |

### Inline Tags Inside Attributes

Only `<wm-meta>` and `<wm-getenv>` expand inside HTML attribute values (including `<wm-comp>` props and `<wm-fetch src="...">`). Use opposite quotes:

```html
<wm-comp src="/base.html" title="<wm-meta key='title' />" desc="<wm-meta key='desc' default='' />">
  <wm-slot name="head">
    <link rel="canonical" href="<wm-getenv key='SITE_URL' default='https://example.com' /><wm-meta key='url' />">
  </wm-slot>
  <article><wm-md /></article>
</wm-comp>
```

### `<wm-iter>` Details

**File mode (default)**:
- `src`: starting directory relative to current page (default `.`; leading `/` starts from `src/pages/`).
- `depth`: `1` = current folder only (default), `2` = one subdir deep, `0` = unlimited recursion.
- `accept` / `ignore`: comma-separated globs (`*`, `?`); `accept` defaults to `*.md`.
- `sort`: frontmatter key ascending (`date`) or descending (`-date`); default is path ascending.
- `limit`: max items after sorting.
- `paginate`: on `[list].html`, splits items across `/dir/`, `/dir/2/`, ... and exposes `page_num`, `page_count`, `prev_page_url`, `next_page_url` on the list page.

**Tag mode (`type="tags"`)**:
- `scope="page"` (default) iterates the active document's tags; `scope="site"` iterates all tags across the site.
- `base`: tag URL prefix (default `/tags`, producing `/tags/<slug>/`).
- `sort`: `tag`, `-tag`, `slug`, `-slug`, `tag_count`, `-tag_count`, `count`, `-count`.
- Exposes `tag`, `tag_slug`, `tag_url`, `tag_count` inside the loop body.

## Markdown Frontmatter and Computed Keys

Frontmatter is flat `key: value` pairs between `---` fences (single/double outer quotes stripped; no nested YAML):

```markdown
---
title: Hello World
desc: Short summary
date: 2026-01-15
tags: web, notes
draft: true
---
```

- **GFM extensions enabled**: tables, strikethrough, autolink, tagfilter, tasklist (raw HTML allowed).
- **Auto-computed page keys**: `url`, `slug`, `word_count`, `reading_time` (`"N min read"`), `prev_url`, `prev_title`, `next_url`, `next_title` (adjacent docs in the same folder ordered by `date`).
- **Drafts**: `draft: true` (or `yes`, `1`) is excluded from `wmake build` (including lists, tags, RSS, sitemap) unless `--drafts` is passed; always included in `wmake serve`.

## Build Phases and npm Hooks

Execution order during `wmake build`:

1. `npm install` (only if `package.json` has `dependencies`/`devDependencies` and `node_modules/` is missing) and `npm run wmake:pre` (if defined), skipped with `--no-npm`.
2. **`[pre]` phase**: `<name>[pre].<ext>` pages run first; `<wm-iter>` scans source files in `src/pages/`.
3. **Main phase**: copies `static/` and renders regular pages, `[each].html`, `[list].html`, and `[tag].html`.
4. **`[post]` phase**: `<name>[post].<ext>` pages run last; `<wm-iter>` scans generated files in `out/` (retaining frontmatter on Markdown-generated `.html` files — use `accept="*.html"` for sitemaps/RSS).
5. Stale files in `out/` are pruned.
6. `npm run wmake:post` (if defined), skipped with `--no-npm`.

Both npm hooks receive `WMAKE_INPUT` (absolute project root), `WMAKE_OUT` (absolute output dir), and `WMAKE_MODE` (`"build"` or `"serve"`). Emit compiled JS/CSS from `wmake:post` directly into `$WMAKE_OUT/static/` so bundles stay out of `static/` and do not trigger `wmake serve` rebuild loops.

## Agent Validation Workflow

After editing templates, components, or Markdown:

1. Run a fast template/route check without npm overhead:
   ```bash
   wmake build --no-npm
   ```
   (Run `wmake build` without `--no-npm` when also verifying `package.json` asset hooks.)
2. Check `stderr` and exit code:
   - Non-zero exit indicates a build error (`error: file:line:col: ...` with a source snippet and `hint:`).
   - Missing `<wm-meta>` / `<wm-getenv>` keys without `default="..."` emit `warning: file:line:col: ...` (printed both on success and on build failure).
3. Resolve all errors and any unintended warnings (add `default="..."` or guard optional keys with `<wm-if cond="exist" ...>`), then re-run `wmake build` until clean.

## Common Pitfalls

- **`.md` without `[each].html`**: Every directory containing `.md` files must have its own `[each].html` in that exact directory, or the build fails.
- **`index.html` + `[list].html` conflict**: Do not put both in the same folder; `[list].html` already outputs `index.html`.
- **RSS / Sitemap in `[post]`**: Remember `accept` defaults to `*.md`. In `[post]` files, pass `accept="*.html"` (and `ignore="index.html"` if excluding `[list].html`).
- **Silent warnings on optional fields**: Always pass `default=""` on optional `<wm-meta>`/`<wm-getenv>` tags (such as `desc`) or wrap them in `<wm-if cond="exist" ...>`.
- **Component prop vs page meta collision**: Inside `src/comp/*.html`, `<wm-meta key="title" />` reads the component prop first; use `type="page"` to force reading the active page's frontmatter.
