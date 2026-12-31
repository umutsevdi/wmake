# AGENTS.md

## Project

`wmake` is a cross-platform (Linux, macOS, Windows) C++23 static site generator built with `cmark-gfm`, `tree-sitter`, `tree-sitter-html`, `CLI11`, `FTXUI`, `cpp-httplib`, and `doctest`.

## Build & Layout

- Keep CMake configuration in the root `CMakeLists.txt` plus the three focused modules under `cmake/` (`deps.cmake`, `grammars.cmake`, `templates.cmake`). Do not add nested `CMakeLists.txt` files unless requested.
- Build with `cmake --preset debug && cmake --build --preset debug`.
- Keep the public library API in `include/wmake.h` (no `include/wmake/` subfolder) and organize implementations and private internal headers in shallow domain folders under `src/` (`core/`, `content/`, `engine/`, `site/`, `serve/`, `cli/`, plus `src/init.cpp`).
- Store `wmake init` starter templates as regular files under `templates/<name>/`; `cmake/templates.cmake` embeds them into `embedded_templates.h` at build time.
- Keep function definitions in `.cpp` files unless they are `inline`, `constexpr`, or templates that must live in a header.
- Keep all OS-specific code (Windows/macOS/POSIX process spawning, TTY checks, environment lookup) and shared file I/O in `src/core/platform.cpp`. Do not use Linux-only APIs (`execvpe`, raw `<unistd.h>`) outside `src/core/platform.cpp`.

## C++ Style & Design

- Put project code in `namespace wm`.
- Use `SCREAMING_SNAKE_CASE` for constants and enum values: `MY_BIG_CONSTANT` and `enum ConstantName { TYPE_ONE, TYPE_TWO }`.
- Use C++23 features (`std::println` / `std::print` instead of `<iostream>`, `std::string_view`, `std::expected`, `std::format`, etc.).
- Use raw multiline string literals (`R"(...)"`) for embedded HTML, XML, or script snippets instead of escaped string concatenation.
- Prefer direct, flat C++ over virtual interfaces, deep inheritance, or extra abstraction layers.
- Prefer templates and compile-time evaluation (`constexpr`, `consteval`, `if constexpr`, concepts) over runtime dispatch when practical.
- Skip redundant comments; keep code and build files readable on their own.
- Follow `.clang-format` and `.clang-tidy`, and compile cleanly with `-Wall -Wextra -Wpedantic` (and `/W4 /utf-8` on MSVC).

## Product & UI Conventions

- Keep `wmake` tool-agnostic: do not hardcode JS or CSS toolchains (Tailwind, esbuild, Sass, etc.). Run external tools through `package.json` hooks (`wmake:pre` and `wmake:post`).
- Keep template tags under the `<wm-*>` prefix (`<wm-md>`, `<wm-toc>`, `<wm-meta>`, `<wm-comp>`, `<wm-comp-body>`, `<wm-slot>`, `<wm-iter>`, `<wm-emit>`, `<wm-getenv>`, `<wm-fetch>`, `<wm-if>`, `<wm-else>`).
- For FTXUI screens: use standard terminal colors (no custom RGB palettes or gradients), fixed panel dimensions so redraws do not jump, no outer rounded border wire, `◉`/`○` and `▣`/`☐` choice markers, underlined inputs, and borderless inverted block buttons.
- Keep the embedded user guides (`templates/blog/src/pages/blog/user-guide.md` and `templates/full/src/pages/blog/user-guide.md`) identical and focused on site authors (CLI usage and templating only, not CMake, C++, or internals).
- Maintain `skills/wmake/SKILL.md` as the authoritative agent reference for using `wmake`. Whenever you add, change, or remove CLI flags, routing rules, frontmatter keys, `<wm-*>` tags, syntax highlighting, or `<style>`/`<script>` behavior, update `skills/wmake/SKILL.md` (and both embedded user guides) in the same task.

## Scope & Testing

- Implement only what is requested. Avoid speculative features, extra subcommands, or unused boilerplate.
- Add `doctest` tests for real behavior or when asked, not trivial placeholders. Keep tests cross-platform (avoid POSIX-only shell commands or Unix-only APIs without Windows handling).

## Finishing a Task

- Update `skills/wmake/SKILL.md` (and both embedded user guides) if user-facing `wmake` behavior changed.
- Format changed C++ files with `clang-format`.
- Run `clang-tidy -p build/debug` and resolve any warnings in project code.
- Run `ctest --preset debug` and confirm all tests pass.
