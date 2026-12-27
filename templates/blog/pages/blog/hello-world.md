---
title: Hello World
desc: First post powered by webmake
author: Site Author
date: 2026-01-01
tags: intro, webmake
---

Welcome to your new **webmake** blog. Add more `.md` files inside `pages/blog/` and they will automatically render using `pages/blog/[each].html`, appear on the blog index, and publish to your RSS feed and sitemap.

## Markdown & Code

GitHub Flavored Markdown works out of the box—including code blocks, tables, blockquotes, and task lists:

```html
<wm-iter src="blog" depth="1" sort="-date" limit="5">
  <wm-comp src="/blog/card.html" />
</wm-iter>
```

> Everything is plain HTML and CSS with automatic light and dark mode support.

## Project Layout

| Directory | Purpose |
| --- | --- |
| `pages/` | HTML pages, `[each]`/`[list]` templates, `[post]` feeds, and Markdown posts |
| `comp/` | Reusable HTML layouts and components |
| `static/` | Stylesheets, images, and assets served under `/static/` |

## Next Steps

- [x] Initialize site with `webmake init`
- [ ] Customize `comp/base.html` and `static/css/style.css`
- [ ] Write your first real post in `pages/blog/`
