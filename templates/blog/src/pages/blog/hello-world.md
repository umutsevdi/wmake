---
title: Hello World
desc: Welcome to your new webmake site
date: 2026-01-01
tags: intro
---

Welcome to your new **webmake** site.

Add Markdown files inside `src/pages/blog/` and they automatically render through `src/pages/blog/[each].html`, appear on the blog index, and publish to `/rss.xml` and `/sitemap.xml`.

```html
<wm-iter src="blog" depth="1" sort="-date" limit="5">
  <wm-comp src="/blog/card.html" />
</wm-iter>
```

Check out the [User Guide](/blog/user-guide.html) post for a full walkthrough of layouts, components, conditionals, and feeds.
