---
title: Hello World
desc: Getting started with webmake, Tailwind CSS v4, and TypeScript
author: Site Author
date: 2026-01-01
tags: webmake, tailwind, typescript
---

Welcome to your **webmake** site powered by **Tailwind CSS v4** and **TypeScript**.

## How the Build Works

1. `webmake` compiles HTML components in `comp/`, Markdown posts in `pages/`, and `[post]` feeds into `out/`.
2. The `webmake:post` hook runs `scripts/build-assets.mjs`, compiling `src/styles.css` with Tailwind CSS v4 and bundling `src/main.ts` with `esbuild` in parallel into `out/static/`.
3. During `webmake serve`, edits to `pages/`, `comp/`, `static/`, or `src/` automatically rebuild and reload your browser.

```ts
const greeting: string = "Hello from TypeScript + esbuild";
console.log(greeting);
```

Hover over the code block above to try the **Copy** button wired in `src/main.ts`.

## Project Overview

| Path | Role |
| --- | --- |
| `pages/` | HTML pages, `[each]`/`[list]` templates, `[post]` feeds, and Markdown posts |
| `comp/` | Reusable HTML layouts and components |
| `src/styles.css` | Tailwind CSS v4 entry point |
| `src/main.ts` | Strict TypeScript entry point bundled by `esbuild` |
| `scripts/build-assets.mjs` | Parallel Tailwind + esbuild build hook |

- [x] Run `webmake serve`
- [ ] Edit `src/styles.css` or `src/main.ts` and watch live reload
- [ ] Add new posts in `pages/blog/`
