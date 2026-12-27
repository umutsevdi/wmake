# webmake

Static site generator written in C++23. HTML-first, file-routed, and fast.

You write plain HTML, reusable HTML components, and GitHub Flavored Markdown—extended with a small set of `<wm-*>` tags. No JSX, no runtime framework, no config files required. If your project has a `package.json`, `webmake` orchestrates npm hooks alongside your build.

## Overview

A project keeps source files under `src/` and static assets under `static/`:

```text
site/
├── static/            # copied to out/static/
├── package.json
└── src/
    ├── comp/          # reusable HTML layouts & components
    └── pages/         # pages, markdown collections, and feeds
        ├── index.html
        ├── sitemap[post].xml
        └── blog/
            ├── [each].html
            ├── [list].html
            └── hello-world.md
```

Templates stay plain HTML:

```html
<wm-comp src="/base.html" title="<wm-meta key='title' />">
  <article>
    <h1><wm-meta key="title" /></h1>
    <wm-md />
  </article>
</wm-comp>
```

## Quickstart

Create a project interactively (choose from `minimal`, `blog`, or `full` with Tailwind CSS v4 + TypeScript):

```bash
webmake init my-site
cd my-site
webmake serve
```

Build for production:

```bash
webmake build
```

For a full walkthrough and tag reference, see [the user guide](templates/blog/src/pages/blog/user-guide.md) (also included as a post in the `blog` and `full` starter templates).

## Building from Source

Requires CMake 3.25+, Ninja (or another CMake generator), and a C++23 compiler (GCC, Clang, or MSVC). All third-party libraries are fetched automatically by CMake.

```bash
cmake --preset release
cmake --build --preset release
```

Debug build and test suite:

```bash
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

## Author

Umut Sevdi (<mail@umutsevdi.com>)

## License

GNU General Public License v3.0 or later. See [LICENSE](LICENSE).
