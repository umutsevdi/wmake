#!/usr/bin/env python3
"""Fetch pinned Tree-sitter grammars and generate embedded_grammars.h + CMake sources."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
import io
from pathlib import Path
import shutil
import sys
import tarfile
import urllib.error
import urllib.request


@dataclass(frozen=True)
class Repo:
    github: str
    sha: str


@dataclass(frozen=True)
class Language:
    aliases: tuple[str, ...]
    repo: str | None = None
    subdir: str = "."
    symbol: str | None = None
    query: str = "queries/highlights.scm"
    base: str | None = None


CORE_REPOS: frozenset[str] = frozenset({"css", "javascript", "typescript"})

REPOS: dict[str, Repo] = {
    "c": Repo("tree-sitter/tree-sitter-c", "b780e47fc780ddc8da13afa35a3f4ed5c157823d"),
    "cpp": Repo("tree-sitter/tree-sitter-cpp", "f41e1a044c8a84ea9fa8577fdd2eab92ec96de02"),
    "css": Repo("tree-sitter/tree-sitter-css", "dda5cfc5722c429eaba1c910ca32c2c0c5bb1a3f"),
    "javascript": Repo("tree-sitter/tree-sitter-javascript", "44c892e0be055ac465d5eeddae6d3e194424e7de"),
    "typescript": Repo("tree-sitter/tree-sitter-typescript", "f975a621f4e7f532fe322e13c4f79495e0a7b2e7"),
    "go": Repo("tree-sitter/tree-sitter-go", "1547678a9da59885853f5f5cc8a99cc203fa2e2c"),
    "rust": Repo("tree-sitter/tree-sitter-rust", "77a3747266f4d621d0757825e6b11edcbf991ca5"),
    "swift": Repo("alex-pinkus/tree-sitter-swift", "31d17fe7e818a2048c808b5c6fdc2dc792f4f5b5"),
    "dockerfile": Repo("camdencheek/tree-sitter-dockerfile", "868e44ce378deb68aac902a9db68ff82d2299dd0"),
    "java": Repo("tree-sitter/tree-sitter-java", "94703d5a6bed02b98e438d7cad1136c01a60ba2c"),
    "cmake": Repo("uyha/tree-sitter-cmake", "ca627bb5828616b6246aafdc3c3222789e728e37"),
    "dart": Repo("UserNobody14/tree-sitter-dart", "be07cf7118d3dba06236a3f19541685a68209934"),
    "make": Repo("alemuller/tree-sitter-make", "a4b9187417d6be349ee5fd4b6e77b4172c6827dd"),
    "json": Repo("tree-sitter/tree-sitter-json", "ee35a6ebefcef0c5c416c0d1ccec7370cfca5a24"),
    "lua": Repo("tree-sitter-grammars/tree-sitter-lua", "10fe0054734eec83049514ea2e718b2a56acd0c9"),
    "markdown": Repo("tree-sitter-grammars/tree-sitter-markdown", "a0a00f817d02412bd92c54d316f164d827b57b5c"),
    "toml": Repo("tree-sitter-grammars/tree-sitter-toml", "64b56832c2cffe41758f28e05c756a3a98d16f41"),
    "xml": Repo("tree-sitter-grammars/tree-sitter-xml", "5000ae8f22d11fbe93939b05c1e37cf21117162d"),
    "yaml": Repo("tree-sitter-grammars/tree-sitter-yaml", "a1c4812a73ec5e089de8e441fdea3a921e8d5079"),
    "c_sharp": Repo("tree-sitter/tree-sitter-c-sharp", "8c0abe0b84a3681d3e6852ce2e2a1eecb4f731c5"),
    "python": Repo("tree-sitter/tree-sitter-python", "293fdc02038ee2bf0e2e206711b69c90ac0d413f"),
    "php": Repo("tree-sitter/tree-sitter-php", "5b5627faaa290d89eb3d01b9bf47c3bb9e797dea"),
    "bash": Repo("tree-sitter/tree-sitter-bash", "a06c2e4415e9bc0346c6b86d401879ffb44058f7"),
    "powershell": Repo("airbus-cert/tree-sitter-powershell", "d398441825243b00e317e87e1829b9d6a3e54ce0"),
}

LANGUAGES: dict[str, Language] = {
    "c": Language(aliases=("c", "h")),
    "cpp": Language(aliases=("cpp", "cc", "cxx", "hpp", "hh", "hxx", "c++"), base="c"),
    "html": Language(aliases=("html", "htm")),
    "css": Language(aliases=("css",)),
    "javascript": Language(aliases=("js", "mjs", "cjs", "jsx")),
    "typescript": Language(aliases=("ts", "mts", "cts"), subdir="typescript", base="javascript"),
    "tsx": Language(aliases=("tsx",), repo="typescript", subdir="tsx", base="javascript"),
    "go": Language(aliases=("go", "golang")),
    "rust": Language(aliases=("rs",)),
    "swift": Language(aliases=("swift",)),
    "dockerfile": Language(aliases=("docker", "containerfile")),
    "java": Language(aliases=("java",)),
    "cmake": Language(aliases=("cmake",)),
    "dart": Language(aliases=("dart",)),
    "make": Language(aliases=("mk", "mak", "makefile")),
    "json": Language(aliases=("json", "jsonc")),
    "lua": Language(aliases=("lua",)),
    "markdown": Language(
        aliases=("md",),
        subdir="tree-sitter-markdown",
        query="tree-sitter-markdown/queries/highlights.scm",
    ),
    "toml": Language(aliases=("toml",)),
    "xml": Language(aliases=("xml", "svg", "xsl"), subdir="xml", query="queries/xml/highlights.scm"),
    "yaml": Language(aliases=("yaml", "yml")),
    "csharp": Language(aliases=("cs", "c#"), repo="c_sharp", symbol="tree_sitter_c_sharp"),
    "python": Language(aliases=("py", "pyw", "pyi")),
    "php": Language(aliases=("php", "phtml"), subdir="php"),
    "bash": Language(aliases=("sh", "bash", "shell", "zsh")),
    "powershell": Language(aliases=("ps1", "psm1", "psd1", "pwsh")),
}


@dataclass(frozen=True)
class ResolvedLanguage:
    name: str
    aliases: tuple[str, ...]
    symbol: str
    sources: tuple[Path, ...]
    query: str


def write_if_changed(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.is_file() and path.read_text(encoding="utf-8") == content:
        return
    path.write_text(content, encoding="utf-8")


def cpp_raw_string(text: str) -> str:
    delim = "WM_Q"
    while f"){delim}\"" in text:
        delim += "_"
    # Split long queries into adjacent literals to stay under MSVC's 16 KB limit.
    chunks = [text[i : i + 12000] for i in range(0, len(text), 12000)] or [""]
    return "\n".join(f'R"{delim}({chunk}){delim}"' for chunk in chunks)


def fetch_repo(name: str, repo: Repo, cache_dir: Path) -> tuple[str, Path | None, str | None]:
    dest = cache_dir / name
    stamp = dest / ".wm_sha"
    if stamp.is_file() and stamp.read_text(encoding="utf-8").strip() == repo.sha:
        return name, dest, None

    url = f"https://github.com/{repo.github}/archive/{repo.sha}.tar.gz"
    try:
        with urllib.request.urlopen(url, timeout=30) as resp:
            archive_bytes = resp.read()
    except (urllib.error.URLError, TimeoutError, OSError) as exc:
        return name, None, f"{url}: {exc}"

    stage = cache_dir / f"_stage_{name}"
    shutil.rmtree(stage, ignore_errors=True)
    shutil.rmtree(dest, ignore_errors=True)
    stage.mkdir(parents=True, exist_ok=True)

    try:
        with tarfile.open(fileobj=io.BytesIO(archive_bytes), mode="r:gz") as tar:
            try:
                tar.extractall(stage, filter="data")
            except TypeError:
                tar.extractall(stage)
        roots = [p for p in stage.iterdir() if p.is_dir()]
        if not roots:
            return name, None, f"{url}: empty archive"
        roots[0].rename(dest)
        stamp.write_text(repo.sha + "\n", encoding="utf-8")
        return name, dest, None
    except (tarfile.TarError, OSError) as exc:
        return name, None, f"{url}: {exc}"
    finally:
        shutil.rmtree(stage, ignore_errors=True)


def resolve_languages(
    repo_dirs: dict[str, Path], strict: bool
) -> list[ResolvedLanguage]:
    resolved: list[ResolvedLanguage] = []
    for name, lang in LANGUAGES.items():
        pkg = lang.repo or name
        pkg_dir = repo_dirs.get(pkg)
        if pkg_dir is None:
            continue

        query_parts: list[str] = []
        if lang.base:
            base_dir = repo_dirs.get(lang.base)
            base_query = (base_dir / "queries/highlights.scm") if base_dir else None
            if base_query is None or not base_query.is_file():
                msg = f"Skipping '{name}': missing base grammar '{lang.base}'"
                if strict:
                    sys.exit(f"error: {msg}")
                print(f"warning: {msg}", file=sys.stderr)
                continue
            query_parts.append(base_query.read_text(encoding="utf-8"))

        main_query = pkg_dir / lang.query
        src_dir = (pkg_dir / "src") if lang.subdir == "." else (pkg_dir / lang.subdir / "src")
        parser = src_dir / "parser.c"
        if not parser.is_file() or not main_query.is_file():
            msg = f"Skipping '{name}': incomplete grammar in {pkg_dir}"
            if strict:
                sys.exit(f"error: {msg}")
            print(f"warning: {msg}", file=sys.stderr)
            continue

        query_parts.append(main_query.read_text(encoding="utf-8"))
        sources: list[Path] = []
        if pkg != "html":
            sources.append(parser)
            scanner = src_dir / "scanner.c"
            if scanner.is_file():
                sources.append(scanner)

        resolved.append(
            ResolvedLanguage(
                name=name,
                aliases=lang.aliases,
                symbol=lang.symbol or f"tree_sitter_{name}",
                sources=tuple(sources),
                query="\n".join(query_parts),
            )
        )
    return resolved


def render_header(languages: list[ResolvedLanguage]) -> str:
    decls = "\n".join(
        f'extern "C" const TSLanguage* {lang.symbol}(void);' for lang in languages
    )
    data_blocks: list[str] = []
    entries: list[str] = []
    for lang in languages:
        ident = lang.name.upper()
        alias_vals = ", ".join(f'std::string_view {{ "{a}" }}' for a in lang.aliases)
        data_blocks.append(
            f"inline constexpr std::array<std::string_view, {len(lang.aliases)}> "
            f"ALIASES_{ident} = {{ {alias_vals} }};\n"
            f"inline constexpr std::string_view QUERY_{ident} =\n"
            f"{cpp_raw_string(lang.query)};"
        )
        entries.append(
            f'    SyntaxGrammarEntry {{ "{lang.name}", ALIASES_{ident}, '
            f"{lang.symbol}, QUERY_{ident} }},"
        )

    return (
        "#pragma once\n\n"
        "#include <tree_sitter/api.h>\n\n"
        "#include <array>\n"
        "#include <span>\n"
        "#include <string_view>\n\n"
        f"{decls}\n\n"
        "namespace wm::embedded {\n\n"
        "struct SyntaxGrammarEntry {\n"
        "    std::string_view name;\n"
        "    std::span<const std::string_view> aliases;\n"
        "    const TSLanguage* (*load_language)(void);\n"
        "    std::string_view highlight_query;\n"
        "};\n\n"
        + "\n\n".join(data_blocks)
        + f"\n\ninline constexpr std::array<SyntaxGrammarEntry, {len(languages)}> "
        "ALL_SYNTAX_GRAMMARS = {\n"
        + "\n".join(entries)
        + "\n};\n\n} // namespace wm::embedded\n"
    )


def render_cmake_sources(languages: list[ResolvedLanguage]) -> str:
    lines = ["set(WM_SYNTAX_GRAMMAR_SOURCES"]
    for lang in languages:
        for src in lang.sources:
            cmake_path = str(src.resolve()).replace("\\", "/")
            lines.append(f'    "{cmake_path}"')
    lines.append(")")
    lines.append(f"set(WM_SYNTAX_GRAMMAR_COUNT {len(languages)})")
    return "\n".join(lines) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--cache-dir", type=Path, required=True)
    parser.add_argument("--html-dir", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--strict", action="store_true")
    args = parser.parse_args()

    args.cache_dir.mkdir(parents=True, exist_ok=True)
    repo_dirs: dict[str, Path] = {"html": args.html_dir.resolve()}

    with ThreadPoolExecutor(max_workers=8) as pool:
        futures = [
            pool.submit(fetch_repo, name, repo, args.cache_dir)
            for name, repo in REPOS.items()
        ]
        for fut in futures:
            name, path, err = fut.result()
            if err is not None:
                msg = f"Failed to fetch Tree-sitter grammar '{name}' ({err})"
                if args.strict or name in CORE_REPOS:
                    sys.exit(f"error: {msg}")
                print(f"warning: {msg}", file=sys.stderr)
            elif path is not None:
                repo_dirs[name] = path

    languages = resolve_languages(repo_dirs, args.strict)
    write_if_changed(args.output_dir / "embedded_grammars.h", render_header(languages))
    write_if_changed(
        args.output_dir / "grammars_sources.cmake", render_cmake_sources(languages)
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
