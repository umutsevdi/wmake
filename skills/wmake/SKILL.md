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

`wmake` is a static site generator that compiles plain HTML, reusable HTML components (`<wm-*>` tags), and GitHub Flavored Markdown into `out/`. Folder structure defines all routes; external JS/CSS toolchains run via `package.json` hooks.

## CLI Reference

Run `wmake` non-interactively in agent workflows:

```bash
# Scaffold without launching the interactive TUI (always pass -y)
wmake init my-site -y -t blog --title "My Site" --url "https://example.com"
# Templates: minimal | blog | full (Tailwind v4 + TypeScript + esbuild)
# Optional flags: --git, --npm, -f/--force

# Production build (default subcommand; skips draft: true posts; -o defaults to <input>/out)
wmake build [-i .] [-o <input>/out] [-j 0] [--drafts] [--no-npm] [--offline]

# Dev server (auto-headless when non-TTY; watches src/, static/, package.json,
# .env, and every [each].html src: directory)
wmake serve [-i .] [-o <input>/out] [--host 127.0.0.1] [-p 8080] [--poll 200] [--no-reload] [--no-npm] [--offline]
```

## Project Layout and Routing

```text
site/
├── .env                      # Optional build-time variables for templates and npm hooks
├── static/                   # Copied verbatim to out/static/
├── package.json              # Optional npm dependencies and wmake:pre / wmake:post hooks
└── src/
    ├── comp/                 # Reusable HTML layouts & components (never emitted as pages)
    └── pages/                # Routes, Markdown collections, and [pre]/[post] templates
```

Other files inside `src/` (e.g. `src/main.ts`, `src/styles.css`) are ignored by `wmake` and can be compiled by npm hooks. Directories outside `src/` (e.g. `content/`, `data/`) hold Markdown collections for `[each].html` `src:` and JSON files for `<wm-iter type="json">`.

| Source | Output (`out/`) | URL | Rules |
| --- | --- | --- | --- |
| `static/css/app.css` | `out/static/css/app.css` | `/static/css/app.css` | Copied verbatim |
| `src/pages/index.html` | `out/index.html` | `/` | Root page |
| `src/pages/about.html` | `out/about/index.html` | `/about/` | Clean URLs for all `.html` except `index.html` and `404.html` |
| `src/pages/about.html` with `slug: company` | `out/company/index.html` | `/company/` | `slug:` in frontmatter renames the output file and URL |
| `src/pages/404.html` | `out/404.html` | `/404.html` | Kept at root (no folder wrapper) |
| `src/pages/blog/[each].html` + `post.md` | `out/blog/post/index.html` | `/blog/post/` | `[each].html` renders every `.md` in the **same folder**, or in the directory named by its `src:` frontmatter |
| `src/pages/blog/[list].html` | `out/blog/index.html` | `/blog/` | Cannot coexist with `index.html` in the same folder; paginated pages emit `/blog/2/`, `/blog/3/`, ... |
| `src/pages/sitemap[post].xml` | `out/sitemap.xml` | `/sitemap.xml` | `[pre]`/`[post]` stripped from output filename |

Stale files in `out/` not produced by the current build are automatically pruned (along with empty directories). Two sources that resolve to the same output file fail the build with `Duplicate output path`.

### `[each].html` source directory

`[each].html` can pull Markdown from a directory outside `src/pages/`:

```html
---
src: content/docs
pager_sort: order
---
<h1><wm-meta key="title" /></h1>
<wm-md />
```

- `src`: directory relative to the project root (leading `/` optional). It must exist and stay inside the project, or the build fails. Only `.md` files directly inside it are read; subdirectories are skipped.
- Output goes under the `[each].html` folder. `src/pages/docs/[each].html` with `src: content/docs` renders `content/docs/intro.md` to `/docs/intro/`.
- `pager_sort`: frontmatter key for prev/next order, with a `-` prefix for descending. See "Frontmatter and Computed Keys".
- `wmake serve` watches the directory and rebuilds on change.

## Frontmatter and Computed Keys

Frontmatter is flat `key: value` pairs between `---` fences (single/double outer quotes stripped; no nested YAML). Both `.md` files and `.html` pages can carry it. On `.html` pages the block is stripped from the output and error line numbers still match the source file.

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

- **GFM extensions enabled**: tables, strikethrough, autolink, tagfilter, tasklist (raw HTML allowed).
- **`slug`**: filename without extension (e.g. `my-first-post`), or the frontmatter `slug:` value. A `slug:` must be one path segment: `/`, `\`, `..`, control characters, or an empty value fail the build.
- **`url`**: clean output URL (e.g. `/blog/my-first-post/`), derived from `slug` and the folder. Setting `url:` in frontmatter fails the build; set `slug:` instead.
- **`word_count`** and **`reading_time`**: computed from the Markdown body (`"N min read"`).
- **`prev_url`**, **`prev_title`**, **`next_url`**, **`next_title`**: adjacent docs in the same collection. Order is `order` if any doc in the collection has it, otherwise `date`, otherwise path. Values compare naturally, so `10` sorts after `9`. `pager_sort:` on `[each].html` overrides this.
- **Heading anchors and `<wm-toc />`**: Markdown headings receive unique `id="..."` attributes, and `<wm-toc min="2" max="4" />` generates a table of contents for the post.
- **Syntax highlighting**: Fenced code blocks with a recognized language tag (`c`, `cpp`, `html`, `css`, `javascript`/`js`, `typescript`/`ts`, `tsx`, `go`, `rust`/`rs`, `swift`, `dockerfile`, `java`, `cmake`, `dart`, `make`, `json`, `lua`, `markdown`/`md`, `toml`, `xml`, `yaml`/`yml`, `csharp`/`cs`, `python`/`py`, `php`, `bash`/`sh`, `powershell`/`ps1`) are highlighted at build time into `<pre class="wm-code" data-lang="..."><code class="language-...">` with zero client JS. Unrecognized or unlabeled fences remain plain `<pre><code>`. Pages containing highlighted code automatically get a zero-specificity `:where(...)` `<style data-wm-syntax>` block hoisted before `</head>` (light + dark defaults for `prefers-color-scheme: dark`, `[data-theme="dark"]`, and `.dark`), driven by 9 `:root` CSS variables: `--wm-code-bg`, `--wm-code-fg`, `--wm-code-font`, `--wm-color-keyword`, `--wm-color-class`, `--wm-color-function`, `--wm-color-string`, `--wm-color-number`, and `--wm-color-comment`.
- **Drafts**: Setting `draft: true` excludes the post from `wmake build` (including `[list]`, RSS, and sitemaps) while keeping it visible in `wmake serve` and `wmake build --drafts`.
- **`[list].html` frontmatter**: exposed as page meta on every generated page, alongside `page_num`, `page_count`, `prev_page_url`, and `next_page_url`.

## Template Tags (`<wm-*>`)

All 12 supported tags (unknown `<wm-*>` tags or unknown attributes fail the build with `file:line:col`):

| Tag | Allowed Attributes | Behavior |
| --- | --- | --- |
| `<wm-comp>` | `src` (required) + arbitrary props | Includes `src/comp/<src>`. Leading `/` and `.html` optional (`src="/base"` -> `src/comp/base.html`). Supports self-closing or body content. Detects include cycles. |
| `<wm-comp-body />` | `name` (optional) | Inserts caller's default body (no `name`) or named slot inside a component. Slot content evaluates in the **caller's** scope. |
| `<wm-slot>` | `name` (required) | Direct child of `<wm-comp>` that fills `<wm-comp-body name="..." />`. Must have closing `</wm-slot>`. |
| `<wm-meta />` | `key` (required), `type` (`comp`\|`page`), `default`, `raw` (`true`\|`false`), `format` | Inserts component arg, loop variable, or page metadata. Default lookup order: `comp` then `page`. HTML/XML-escaped by default in `.html`/`.xml`/`.svg`; pass `raw="true"` for unescaped output. Pass `format="..."` to format ISO-8601 dates using presets (`rfc822`, `iso`, `date`) or `strftime` tokens (`%Y`, `%y`, `%m`, `%-m`, `%d`, `%-d`, `%b`, `%B`, `%a`, `%A`, `%H`, `%-H`, `%I`, `%-I`, `%p`, `%M`, `%S`, `%z`, `%:z`, `%%`). |
| `<wm-md />` | *(none)* | Inserts rendered GFM HTML for the active Markdown document (with unique heading `id`s). |
| `<wm-toc />` | `min` (`1`-`6`, default `2`), `max` (`1`-`6`, default `4`) | Emits `<nav class="wm-toc"><ul><li class="wm-toc-hN"><a href="#id">...</a></li></ul></nav>` for the active Markdown document. |
| `<wm-iter>` | File mode: `type`, `src`, `depth`, `accept`, `ignore`, `where`, `cond`, `value`, `group`, `sep`, `sort`, `missing`, `limit`, `paginate`<br>Split mode: `type="split"`, `key`, `sep`, `sort`, `limit`<br>JSON mode: `type="json"`, `src`, `key`, `where`, `cond`, `value`, `sep`, `sort`, `missing`, `limit`, `cached` | Repeats body per matched file (or grouped frontmatter values), delimited string item, or JSON array item. Must have closing `</wm-iter>`. Each mode rejects the other modes' attributes. |
| `<wm-emit>` | `slug` or `path` (exactly one required) | Emits its rendered body as a standalone output file in `out/` (with its own `url`, `<style>`/`<script>` hoisting, manifest pruning, and `[post]` artifact visibility) while outputting nothing into the enclosing page. Works in any file/phase; nested `<wm-emit>` fails the build. |
| `<wm-if>` | `cond` (`exist`\|`eq`\|`neq`\|`match`\|`nmatch`\|`contains`\|`ncontains`\|`gt`\|`gte`\|`lt`\|`lte`), `type` (`page`\|`comp`\|`env`\|`slot`, optional), `key` (optional for `slot`), `value` (required unless `exist`) | Conditional block. `exist` is true when key is present and non-empty. `match`/`nmatch` use comma-separated globs (`*`, `?`). `contains`/`ncontains` match an exact comma-separated item/slug. Must have closing `</wm-if>`. |
| `<wm-else>` | *(none)* | Optional fallback directly inside `<wm-if>...</wm-if>`. |
| `<wm-getenv />` | `key` (required), `default`, `raw` (`true`\|`false`) | Reads an OS environment variable at build time, then falls back to `.env`. Escaped like `<wm-meta>` unless `raw="true"`. |
| `<wm-fetch />` | `src` (required), `default`, `escape` (`true`\|`false`), `strip` (`frontmatter`), `cached` (seconds) | Injects local file (relative to project root; paths outside it fail the build) or `http://`/`https://` response verbatim at build time (`escape="true"` HTML-escapes it, `strip="frontmatter"` removes leading `---` YAML frontmatter, `cached="3600"` caches remote URLs in `.wmake-cache/` for `N` seconds). |

### Inline Tags Inside Attributes

`<wm-meta>`, `<wm-getenv>`, `<wm-if>`, and `<wm-iter>` expand inside quoted HTML attribute values, `<wm-comp>` props, and `<wm-fetch src="...">`. They evaluate in the caller's scope. Nest them with the opposite quote style (`'` inside `"`) or escape matching inner quotes (`\"` inside `"`, `\'` inside `'`); unescaped colliding quotes fail the build with a `quote collision` error.

```html
<wm-comp src="/base.html"
  title="<wm-if cond='exist' key='title'><wm-meta key='title' /><wm-else>Untitled</wm-else></wm-if>"
  authors="<wm-iter sort='order'><wm-if cond='neq' key='first' value='true'>, </wm-if><wm-meta key='name' /></wm-iter>">
  <wm-slot name="head">
    <link rel="canonical" href="<wm-getenv key='SITE_URL' default='https://example.com' /><wm-meta key='url' />">
  </wm-slot>
  <article><wm-md /></article>
</wm-comp>
```

### `.env` Variables

`wmake` reads `.env` at the project root on every build and serves it to templates and npm hooks:

```dotenv
# Public site origin
SITE_URL=https://example.com
export CACHE_BUST=v2
GREETING="line one\nline two"
```

- **Format**: `KEY=value` per line. `#` lines are comments. `export ` prefix is optional. Double quotes allow `\n`, `\t`, `\"`, `\\` escapes; single quotes are literal; unquoted values end at a ` #` comment.
- **Lookup**: `<wm-getenv>` and `<wm-if cond="exist" type="env">` read the OS environment first, then `.env`. OS variables win.
- **Hooks**: `wmake:pre` and `wmake:post` receive every `.env` key that the OS does not already set.
- **Dev server**: `wmake serve` rebuilds when `.env` changes.
- **Secrets**: values read into templates end up in the generated HTML. Treat `.env` as public.

### `<wm-if>` Details

- **`type` omitted**: checks component args first, then page meta, matching `<wm-meta>`. Pass `page`, `comp`, or `env` to restrict.
- **`type="slot"`**: true when the caller passed non-empty content to the named slot. Omit `key` to test the default `<wm-comp-body />` slot.
- **`gt`**, **`gte`**, **`lt`**, **`lte`**: compare as integers when both sides are integers, otherwise by natural string order. False when the key is missing or empty.
- **`match` / `nmatch`**: `value` is a comma-separated list of globs; `match` passes on any hit, `nmatch` passes when none match.
- **`contains` / `ncontains`**: exact comma-separated item/slug match (or its negation).
- **Missing keys on negated conditions**: `neq`, `nmatch`, and `ncontains` evaluate to `true` when the key is missing and emit a warning so typos (e.g. `key="path"` instead of `key="url"`) do not fail silently. Guard optional keys with `<wm-if cond="exist">`.
- **Inside `<wm-iter type="json">`**: `cond="exist"` on a key that resolves to a non-empty array is true, so a nested loop can be guarded.
- **`value` with `cond="exist"`**: ignored, emits a warning.

```html
<wm-if cond="exist" key="author">
  <span>By <wm-meta key="author" /></span>
  <wm-else><span>By Staff</span></wm-else>
</wm-if>

<wm-if cond="gt" key="order" value="9"><span>Pinned</span></wm-if>

<wm-if cond="exist" type="slot" key="head">
  <wm-comp-body name="head" />
</wm-if>

<wm-if cond="match" type="page" key="tags" value="*guide*, tutorial">
  <span class="tag">Guide</span>
</wm-if>
```

### `<wm-iter>` Details

**File mode (default)**:
- `src`: starting directory relative to current page (default `.`; leading `/` starts from `src/pages/` in `[pre]`/main, or `out/` in `[post]`).
- `depth`: `1` = current folder only (default), `2` = one subdir deep, `0` = unlimited recursion.
- `accept` / `ignore`: comma-separated globs (`*`, `?`); `accept` defaults to `*.md` in `[pre]`/main and `*.html` in `[post]`. Zero-match loops emit a warning with the resolved directory and base.
- `where` / `cond` / `value` / `sep`: pre-loop filtering using the exact same `cond` operators as `<wm-if>` (`exist`, `eq`, `neq`, `match`, `nmatch`, `contains`, `ncontains`, `gt`, `gte`, `lt`, `lte`; `cond` defaults to `eq` when `value` is given, `exist` when omitted). Evaluated before `group`, `sort`, `limit`, and `paginate`.
- `group` / `sep`: reduces matched files into unique values of any frontmatter key (splitting by `sep`, default `,`; pass `sep=""` for unsplit strings like author names). Exposes `value`, `slug`, and `item_count`; `sort` accepts `value`, `-value`, `slug`, `-slug`, `item_count`, `-item_count`.
- `sort` / `missing`: frontmatter key ascending (`order`, `date`) or descending (`-date`); default is path ascending. Comparison is natural (`v1.9` before `v1.10`, `2` before `10`). `missing` controls items lacking the sort key: `warn` (default: sort last and emit a warning), `last` (sort last silently), `first` (sort first silently), or `skip` (drop items without the key).
- `limit`: max items after filtering and sorting.
- `paginate`: on `[list].html`, splits items across `/dir/`, `/dir/2/`, ... and exposes `page_num`, `page_count`, `prev_page_url`, `next_page_url` on the list page.

**Split mode (`type="split"`)**:
- `key` (required): metadata key to split (checks `comp` then `page`, matching `<wm-meta>`).
- `sep`: delimiter (default `,`).
- `sort`: `value`, `-value`, `slug`, `-slug`; `limit`: max items.
- Exposes `value` and `slug` inside the loop body.

**JSON mode (`type="json"`)**:
- `src`: local JSON file relative to the project root, or an `http://`/`https://` URL. Optional when nested inside another JSON loop. Paths outside the project root fail the build.
- `cached`: optional cache TTL in seconds (e.g. `cached="3600"`) for `http://`/`https://` URLs, stored under `.wmake-cache/`. Pass `--offline` on `wmake build`/`serve` to serve cached responses without making network requests.
- `key`: dotted path to an array (e.g. `releases` or `data.items`). Default is the root, which must be an array.
- `where`, `cond`, `value`, `sep`, `sort`, `missing`, `limit`: same semantics as file mode, read from each item's fields (including scalar JSON arrays with `cond="contains"` / `cond="ncontains"`).
- **Scalars** (strings, numbers, booleans) are exposed as `value`. **Object** fields are exposed by name, nested objects by dotted path (`author.login`), and arrays of scalars joined with `, `. Arrays of objects are not flattened; loop over them.
- Load and parse failures fail the build with the source path in the message.

### `<wm-emit>` Details

Works in any template (`[pre]`, main pages, `[each]`, `[list]`, `[post]`, components) to emit standalone output files into `out/` without writing anything into the enclosing page:
- `slug="..."`: clean HTML route under the current folder (e.g. `slug="cpp"` in `src/pages/tags/index.html` -> `out/tags/cpp/index.html`, URL `/tags/cpp/`).
- `path="..."`: exact output path relative to the current folder, or from `out/` root with a leading `/` (e.g. `path="feeds/cpp.xml"`).
- Each emitted file renders with its own isolated `<style>`/`<script>`/`<style data-wm-syntax>` hoisting and its own `url`/`slug`, is tracked for stale-file pruning and duplicate-path checks, and (when emitted in `[pre]` or main) is included in `[post]` artifacts (`sitemap[post].xml`). Nested `<wm-emit>` inside `<wm-emit>` fails the build.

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

**Loop metadata** (every mode): `index` (0-based), `index1` (1-based), `first` (`true`/`false`), `last` (`true`/`false`), and `count`, read with `<wm-meta>` or `<wm-if>`.

```html
<wm-iter type="json" src="data/releases.json" key="releases" sort="-order">
  <section class="release <wm-if cond='eq' key='first' value='true'>latest</wm-if>">
    <h2><wm-meta key="tag" /></h2>
    <p>By <wm-meta key="author.login" /></p>
    <wm-if cond="exist" key="assets">
      <wm-iter type="json" key="assets">
        <a href="<wm-meta key='url' />"><wm-meta key="name" /></a>
      </wm-iter>
      <wm-else>No assets</wm-else>
    </wm-if>
  </section>
</wm-iter>
```

## Scoped Styles and Scripts (`<style>` and `<script>`)

Both `src/comp/` components and `src/pages/` pages can co-locate `<style>` and `<script>` tags with zero external bundler:

### `<style>` behavior

| Tag | Behavior |
| --- | --- |
| `<style>` *(default)* | Scoped to this file via `data-wm-<id>` stamped on its visual elements, deduplicated, and hoisted before `</head>` (after `<style data-wm-syntax>`). |
| `<style global>` | Hoisted and deduplicated before `</head>` without scoping. |
| `<style inline>` | Emitted verbatim in place (`inline` attribute stripped). |

- **Slot isolation**: Elements passed through `<wm-comp-body />` keep the **caller's** scope and never inherit the wrapper component's `data-wm-<id>`.
- **Selector rules**: `:root`, `html`, `body`, and CSS nesting `&` stay unscoped; pseudo-classes and pseudo-elements (`a.btn:hover::before`) receive `[data-wm-<id>]` before the pseudo suffix. Local `@keyframes` names and matching `animation`/`animation-name` declarations are automatically suffixed with `-<id>`.
- **`:global(...)` escape hatch**: Unwraps without scoping so a scoped stylesheet can target Markdown (`<wm-md />`) or slotted elements (e.g. `.prose :global(h2)` or `:global(.dark) .card`).
- **Inline SVG**: `<style>` inside `<svg>` is left untouched.

### `<script>` and `<script lang="ts">` behavior

| Tag | Behavior |
| --- | --- |
| `<script>` *(in body)* | Deduplicated per file, wrapped in an IIFE `(() => { ... })();`, and hoisted before `</body>`. |
| `<script type="module">` | Deduplicated and hoisted before `</body>` without extra wrapping (module-scoped by browser). |
| `<script scoped>` | Stamps `data-wm-<id>-root` on top-level elements of the file; deduplicated and hoisted before `</body>` wrapped in `document.querySelectorAll('[data-wm-<id>-root]').forEach((root) => { ... });`. |
| `<script src="...">` *(in body)* | Deduplicated by `src` and hoisted before `</body>`. |
| `<script>` in `<head>` or `<script inline>` | Left in place (preserves early `<head>` scripts such as theme initialization). |
| Non-JS `type` (e.g. `type="application/ld+json"`, `importmap`) | Left completely untouched in place. |
| `<script lang="ts">` | Strips TypeScript type annotations natively at build time (`interface`, `type`, `declare`, `import type`, `export type`, `: Type`, `<T>`, `as`, `satisfies`, `!`, `?`, `readonly`/`public`/`private`/`protected`/`override`/`abstract`, `this:` params) and removes `lang="ts"`. Works with `scoped`, `type="module"`, `inline`, and `<head>`. |

Runtime-emitting TypeScript constructs (`enum`, `namespace`, and constructor parameter properties such as `constructor(public x: number)`) fail the build with a `file:line:col` error.

## Build Phases and npm Hooks

Execution order during `wmake build`:

1. `npm install` (only if `package.json` has `dependencies`/`devDependencies` and `node_modules/` is missing) and `npm run wmake:pre` (if defined), skipped with `--no-npm`.
2. **`[pre]` phase**: `<name>[pre].<ext>` pages run first; `<wm-iter>` scans source files in `src/pages/`.
3. **Main phase**: copies `static/` and renders regular pages, `[each].html`, and `[list].html` (plus any pages emitted via `<wm-emit>`).
4. **`[post]` phase**: `<name>[post].<ext>` pages run last; `<wm-iter>` scans generated files in `out/` (with `accept` defaulting to `*.html`). Exposed metadata per artifact:
   - **Markdown-generated `.html` pages**: `url`, `slug`, `word_count`, `reading_time`, `prev_url`/`prev_title`/`next_url`/`next_title`, plus all frontmatter keys.
   - **Regular `.html` pages**: `url`, `slug`, plus all HTML frontmatter keys.
   - **`[list].html` pages**: `url`, `slug`, `page_num`, `page_count`, `prev_page_url`, `next_page_url`, plus `[list].html` frontmatter keys.
   - **`<wm-emit>`, `[pre]`, and `static/` artifacts**: `url`, `slug`.
5. Stale files in `out/` are pruned.
6. `npm run wmake:post` (if defined), skipped with `--no-npm`.

Both npm hooks receive `WMAKE_INPUT` (absolute project root), `WMAKE_OUT` (absolute output dir), `WMAKE_MODE` (`"build"` or `"serve"`), and any `.env` key not already set in the OS environment. Emit compiled JS/CSS from `wmake:post` directly into `$WMAKE_OUT/static/` so bundles stay out of `static/` and do not trigger `wmake serve` rebuild loops.

## Agent Validation Workflow

After editing templates, components, Markdown, or `.env`:

1. Run a fast template/route check without npm overhead:
   ```bash
   wmake build --no-npm
   ```
   (Run `wmake build` without `--no-npm` when also verifying `package.json` asset hooks, or `--offline` to forbid network requests and serve from `.wmake-cache/`.)
2. Check `stderr` and exit code:
   * Non-zero exit indicates a build error (`error: file:line:col: ...` with a source snippet and `hint:`).
   * Missing `<wm-meta>` / `<wm-getenv>` keys without `default="..."`, missing keys in negated `<wm-if>` (`neq`/`nmatch`/`ncontains`), zero-match `<wm-iter>` loops, and `<wm-iter sort="...">` with missing sort keys (unless `missing="last|first|skip"`) emit `warning: file:line:col: ...` (printed both on success and on build failure).
3. Resolve all errors and any unintended warnings (add `default="..."`, `missing="last"`, or guard optional keys with `<wm-if cond="exist" ...>`), then re-run `wmake build` until clean.

## Common Pitfalls

- **`.md` without `[each].html`**: Every directory under `src/pages/` containing `.md` files must have its own `[each].html` in that exact directory, or the build fails. Markdown outside `src/pages/` is only read through `[each].html` `src:`.
- **`index.html` + `[list].html` conflict**: Do not put both in the same folder; `[list].html` already outputs `index.html`.
- **`url:` in frontmatter**: fails the build. Set `slug:` instead. Two pages in one folder with the same `slug:` fail with `Duplicate output path`.
- **Path bases differ by tag**: `[each].html` `src:`, `<wm-fetch src="...">`, and `<wm-iter type="json" src="...">` resolve relative to the **project root**; `<wm-iter>` file mode resolves relative to the current folder under `src/pages/` (or `out/` in `[post]`), with leading `/` jumping to that phase root.
- **Silent warnings on optional fields**: Always pass `default=""` on optional `<wm-meta>`/`<wm-getenv>` tags (such as `desc`) or wrap them in `<wm-if cond="exist" ...>`.
- **Component prop vs page meta collision**: Inside `src/comp/*.html`, `<wm-meta key="title" />` reads the component prop first; use `type="page"` to force reading the active page's frontmatter.
- **Quote collisions in attributes**: An attribute wrapped in `"` cannot contain an unescaped nested tag with `"` attributes. Switch the inner tag to `'` or escape inner quotes as `\"`.
- **Styling `<wm-md />` or slotted content from a scoped `<style>`**: Scoped selectors only match elements written in the same file. Wrap child selectors targeting Markdown or slot content in `:global(...)` (e.g. `.prose :global(h2)`), or use `<style global>`.
- **Unsupported TypeScript in `<script lang="ts">`**: `wmake` performs pure type-stripping without a JS compiler. Avoid `enum`, `namespace`, and constructor parameter properties in inline `<script lang="ts">` blocks (or bundle full TS via `package.json` `wmake:post`).
