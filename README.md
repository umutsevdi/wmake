<p align="center">
  <img src="templates/minimal/static/logo.svg" alt="wMake" width="150">
</p>

`wmake` is a static site generator written in C++23. It compiles plain HTML, reusable HTML components, and GitHub Flavored Markdown into static files using `<wm-*>` template tags. If a project includes a `package.json`, `wmake` runs its npm lifecycle hooks alongside the build.

## Project Layout

Source files live in `src/` and static assets live in `static/`:

```text
site/
├── .env               # site variables (SITE_TITLE, SITE_URL, ...)
├── static/            # copied verbatim to out/
├── package.json
└── src/
    ├── comp/          # reusable HTML layouts and components
    └── pages/         # pages, colocated markdown, and feeds
        ├── index.html
        ├── sitemap[post].xml
        └── blog/
            ├── [each].html
            ├── [list].html
            └── hello-world.md
```

Pages and layouts are plain HTML with `<wm-*>` tags:

```html
<wm-comp src="/base.html" title="<wm-meta key='title' />">
  <article>
    <h1><wm-meta key="title" /></h1>
    <wm-md />
  </article>
</wm-comp>
```

## Quickstart

Create a new project interactively (choose `minimal`, `blog`, or `full` with Tailwind CSS v4 and TypeScript):

```bash
wmake init my-site
cd my-site
wmake serve
```

Build for production:

```bash
wmake build
```

Export the bundled AI coding-agent skill (`SKILL.md`):

```bash
wmake skill > path/to/skills/wmake/SKILL.md
```

For the full walkthrough and tag reference, see [the user guide](templates/blog/src/pages/blog/user-guide.md) (also included as a post in the `blog` and `full` templates).

## Building from Source

Requires CMake 3.25+, Ninja (or another CMake generator), and a C++23 compiler (GCC, Clang, or MSVC). Third-party dependencies are fetched automatically by CMake.

```bash
cmake --preset release
cmake --build --preset release
```

Debug build and tests:

```bash
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

## License

GNU General Public License v3.0 or later. See [LICENSE](LICENSE).
