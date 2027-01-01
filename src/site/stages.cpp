#include "core/json.h"
#include "core/util.h"
#include "site/pipeline.h"
#include "wmake.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace wm {

namespace {

    enum FilePhase : std::uint8_t {
        PHASE_MAIN,
        PHASE_PRE,
        PHASE_POST,
    };

    constexpr std::string_view PRE_MARKER        = "[pre]";
    constexpr std::string_view POST_MARKER       = "[post]";
    constexpr std::string_view MANIFEST_FILENAME = ".wmake-manifest";

    FilePhase detect_phase(
        std::string_view stem, std::string_view& stripped_stem) noexcept
    {
        if (stem.starts_with(PRE_MARKER)) {
            stripped_stem = stem.substr(PRE_MARKER.size());
            return PHASE_PRE;
        }
        if (stem.starts_with(POST_MARKER)) {
            stripped_stem = stem.substr(POST_MARKER.size());
            return PHASE_POST;
        }
        stripped_stem = stem;
        return PHASE_MAIN;
    }

    bool has_legacy_phase_suffix(std::string_view stem) noexcept
    {
        return stem.ends_with(PRE_MARKER) || stem.ends_with(POST_MARKER);
    }

    PackageInfo inspect_package_json(std::string_view json)
    {
        PackageInfo info;
        auto parsed = parse_json(json);
        if (!parsed || parsed->kind != JsonValue::JSON_OBJECT) {
            return info;
        }
        if (const JsonValue* deps = parsed->find_key("dependencies");
            deps != nullptr && deps->kind == JsonValue::JSON_OBJECT
            && !deps->object_keys.empty()) {
            info.has_deps = true;
        }
        if (const JsonValue* dev_deps = parsed->find_key("devDependencies");
            dev_deps != nullptr && dev_deps->kind == JsonValue::JSON_OBJECT
            && !dev_deps->object_keys.empty()) {
            info.has_deps = true;
        }
        if (const JsonValue* scripts = parsed->find_key("scripts");
            scripts != nullptr && scripts->kind == JsonValue::JSON_OBJECT) {
            info.has_pre_script  = scripts->find_key("wmake:pre") != nullptr;
            info.has_post_script = scripts->find_key("wmake:post") != nullptr;
        }
        return info;
    }

    void enqueue_load_pages(
        ThreadPool& pool, std::vector<PageFile>& pages, BuildDiagnostics& diag)
    {
        for (PageFile& page : pages) {
            pool.enqueue([&page, &diag] {
                auto content = read_file(page.abs_path);
                if (!content) {
                    diag.record_error(std::move(content.error()));
                    return;
                }
                if (page.rel_path.extension() == ".html"
                    || page.rel_path.extension() == ".htm") {
                    auto fm               = parse_frontmatter(*content);
                    page.frontmatter      = std::move(fm.meta);
                    page.body_line_offset = fm.body_line_offset;
                    page.contents         = std::string(fm.body);
                } else {
                    page.contents = std::move(*content);
                }
            });
        }
    }

    bool is_draft_doc(const MarkdownDoc& doc)
    {
        const auto it = doc.meta.find("draft");
        if (it == doc.meta.end()) {
            return false;
        }
        const std::string lower = ascii_lower(it->second);
        return lower == "true" || lower == "yes" || lower == "1";
    }

    void populate_prev_next(std::vector<MarkdownDoc>& docs,
        const StringMap<std::string>& pager_sort_by_dir)
    {
        StringMap<std::vector<std::size_t>> by_dir;
        for (std::size_t i = 0; i < docs.size(); ++i) {
            by_dir[docs[i].rel_dir.generic_string()].push_back(i);
        }

        for (auto& [dir, indices] : by_dir) {
            std::string sort_key;
            bool descending = false;

            if (const auto it = pager_sort_by_dir.find(dir);
                it != pager_sort_by_dir.end() && !it->second.empty()) {
                std::string_view spec(it->second);
                if (spec.front() == '-') {
                    descending = true;
                    spec.remove_prefix(1);
                }
                sort_key.assign(spec);
            } else {
                bool any_order = false;
                bool any_date  = false;
                for (const std::size_t idx : indices) {
                    if (const auto oi = docs[idx].meta.find("order");
                        oi != docs[idx].meta.end() && !oi->second.empty()) {
                        any_order = true;
                    }
                    if (const auto di = docs[idx].meta.find("date");
                        di != docs[idx].meta.end() && !di->second.empty()) {
                        any_date = true;
                    }
                }
                if (any_order) {
                    sort_key = "order";
                } else if (any_date) {
                    sort_key = "date";
                }
            }

            std::ranges::sort(indices, [&](std::size_t a, std::size_t b) {
                if (!sort_key.empty()) {
                    const auto ita = docs[a].meta.find(sort_key);
                    const auto itb = docs[b].meta.find(sort_key);
                    const bool has_a
                        = ita != docs[a].meta.end() && !ita->second.empty();
                    const bool has_b
                        = itb != docs[b].meta.end() && !itb->second.empty();
                    if (has_a != has_b) {
                        return has_a;
                    }
                    if (has_a) {
                        const int cmp
                            = natural_compare(ita->second, itb->second);
                        if (cmp != 0) {
                            return descending ? (cmp > 0) : (cmp < 0);
                        }
                    }
                }
                return natural_compare(docs[a].rel_path.generic_string(),
                           docs[b].rel_path.generic_string())
                    < 0;
            });

            const auto title_of = [&](std::size_t idx) -> std::string {
                const auto it = docs[idx].meta.find("title");
                return it != docs[idx].meta.end() ? it->second : docs[idx].slug;
            };

            for (std::size_t i = 0; i < indices.size(); ++i) {
                MarkdownDoc& cur = docs[indices[i]];
                if (i > 0) {
                    cur.meta.try_emplace("prev_url", docs[indices[i - 1]].url);
                    cur.meta.try_emplace(
                        "prev_title", title_of(indices[i - 1]));
                }
                if (i + 1 < indices.size()) {
                    cur.meta.try_emplace("next_url", docs[indices[i + 1]].url);
                    cur.meta.try_emplace(
                        "next_title", title_of(indices[i + 1]));
                }
            }
        }
    }

    std::vector<MarkdownDoc> build_pre_sources(
        const SitePlan& plan, const std::vector<MarkdownDoc>& docs)
    {
        std::vector<MarkdownDoc> sources;
        sources.reserve(docs.size() + plan.regular_pages.size());
        for (const MarkdownDoc& doc : docs) {
            sources.push_back(doc);
        }
        for (const PageFile& page : plan.regular_pages) {
            sources.push_back(page.page_meta);
        }
        std::ranges::sort(
            sources, [](const MarkdownDoc& a, const MarkdownDoc& b) {
                return natural_compare(a.rel_path.generic_string(),
                           b.rel_path.generic_string())
                    < 0;
            });
        return sources;
    }

    std::vector<MarkdownDoc> build_post_artifacts(const SitePlan& plan,
        const std::vector<MarkdownDoc>& docs,
        const std::vector<DynamicPageJob>& list_jobs,
        const std::vector<MarkdownDoc>& emitted_artifacts)
    {
        std::vector<MarkdownDoc> artifacts;
        artifacts.reserve(docs.size() + plan.regular_pages.size()
            + list_jobs.size() + emitted_artifacts.size()
            + plan.pre_pages.size() + plan.static_jobs.size());

        for (const MarkdownDoc& doc : docs) {
            MarkdownDoc out_doc = doc;
            out_doc.rel_path    = (doc.rel_dir == ".")
                ? std::filesystem::path(doc.slug + ".html")
                : (doc.rel_dir / (doc.slug + ".html"));
            out_doc.filename    = out_doc.rel_path.filename().string();
            artifacts.push_back(std::move(out_doc));
        }
        for (const PageFile& page : plan.regular_pages) {
            artifacts.push_back(page.page_meta);
        }
        for (const DynamicPageJob& job : list_jobs) {
            artifacts.push_back(job.page_meta);
        }
        for (const MarkdownDoc& emitted : emitted_artifacts) {
            artifacts.push_back(emitted);
        }
        for (const PageFile& page : plan.pre_pages) {
            artifacts.push_back(make_file_artifact(page.out_rel, page.out_rel));
        }
        for (const StaticCopyJob& job : plan.static_jobs) {
            artifacts.push_back(make_file_artifact(job.out_rel, job.out_rel));
        }

        std::ranges::sort(
            artifacts, [](const MarkdownDoc& a, const MarkdownDoc& b) {
                return natural_compare(a.rel_path.generic_string(),
                           b.rel_path.generic_string())
                    < 0;
            });
        return artifacts;
    }

} // namespace

MarkdownDoc make_file_artifact(const std::filesystem::path& logical_rel,
    const std::filesystem::path& out_rel)
{
    MarkdownDoc doc;
    doc.rel_path = logical_rel;
    doc.rel_dir  = normalize_rel_dir(logical_rel.parent_path());
    doc.out_rel  = out_rel;
    doc.filename = logical_rel.filename().string();
    doc.slug     = logical_rel.stem().string();
    doc.url      = clean_out_url(out_rel);
    doc.meta.emplace("url", doc.url);
    doc.meta.emplace("slug", doc.slug);
    return doc;
}

std::vector<std::filesystem::path> scan_decoupled_each_dirs(
    const std::filesystem::path& input_dir,
    const std::filesystem::path& canonical_in,
    std::span<const std::filesystem::path> extra_roots)
{
    std::vector<std::filesystem::path> dirs;
    std::error_code ec;
    const auto pages_dir = input_dir / "src" / "pages";
    if (!std::filesystem::exists(pages_dir, ec)
        || !std::filesystem::is_directory(pages_dir, ec)) {
        return dirs;
    }
    std::filesystem::recursive_directory_iterator pit(pages_dir,
        std::filesystem::directory_options::skip_permission_denied, ec);
    if (ec) {
        return dirs;
    }
    for (const auto& entry : pit) {
        std::error_code item_ec;
        if (!entry.is_regular_file(item_ec) || item_ec
            || entry.path().filename() != "[each].html") {
            continue;
        }
        auto raw = read_file(entry.path());
        if (!raw) {
            continue;
        }
        const auto fm  = parse_frontmatter(*raw);
        const auto sit = fm.meta.find("src");
        if (sit == fm.meta.end() || sit->second.empty()) {
            continue;
        }
        if (const auto candidate
            = resolve_allowed_path(canonical_in, sit->second, extra_roots);
            candidate.has_value()) {
            dirs.push_back(*candidate);
        }
    }
    return dirs;
}

std::expected<void, std::string> ValidatePathsStage::run(BuildContext& ctx)
{
    std::error_code ec;
    if (!std::filesystem::exists(ctx.pages_dir, ec)
        || !std::filesystem::is_directory(ctx.pages_dir, ec)) {
        return std::unexpected(
            std::format("Missing pages directory: {}\n  hint: Run 'wmake init' "
                        "to create a project, or pass '-i <dir>'.",
                ctx.pages_dir.string()));
    }

    ctx.canonical_in
        = std::filesystem::weakly_canonical(ctx.options.input_dir, ec);
    if (ec) {
        return std::unexpected(
            "Failed to resolve input directory: " + ec.message());
    }
    ctx.canonical_out
        = std::filesystem::weakly_canonical(ctx.options.output_dir, ec);
    if (ec) {
        return std::unexpected(
            "Failed to resolve output directory: " + ec.message());
    }
    if (ctx.canonical_in == ctx.canonical_out
        || is_path_within(ctx.canonical_in, ctx.canonical_out)) {
        return std::unexpected(std::format(
            "Output directory ('{}') cannot be the same as or an ancestor of "
            "the input directory ('{}').\n  hint: Pass a separate '-o <dir>' "
            "(default: out).",
            ctx.options.output_dir.string(), ctx.options.input_dir.string()));
    }
    if (is_path_within(ctx.canonical_out, ctx.canonical_in / "src")
        || is_path_within(ctx.canonical_out, ctx.canonical_in / "static")) {
        return std::unexpected(std::format(
            "Output directory ('{}') cannot be inside 'src/' or 'static/'.\n"
            "  hint: Pass a separate '-o <dir>' (default: out).",
            ctx.options.output_dir.string()));
    }
    if (std::filesystem::exists(ctx.canonical_out / ".git", ec)) {
        return std::unexpected(std::format(
            "Refusing to write to output directory '{}' because it contains a "
            "'.git' repository.\n  hint: Pass a dedicated output directory "
            "with '-o <dir>'.",
            ctx.options.output_dir.string()));
    }

    ctx.canonical_extra_roots.clear();
    for (const std::filesystem::path& raw_root : ctx.options.extra_roots) {
        std::error_code rec;
        const auto resolved = raw_root.is_absolute()
            ? std::filesystem::weakly_canonical(raw_root, rec)
            : std::filesystem::weakly_canonical(
                  ctx.canonical_in / raw_root, rec);
        if (rec || !std::filesystem::exists(resolved, rec)
            || !std::filesystem::is_directory(resolved, rec)) {
            return std::unexpected(std::format(
                "Allowed root directory '{}' (resolved to '{}') does not "
                "exist.",
                raw_root.string(), resolved.string()));
        }
        ctx.canonical_extra_roots.push_back(resolved);
    }

    const auto dotenv_path = ctx.options.input_dir / ".env";
    if (std::filesystem::exists(dotenv_path, ec)
        && std::filesystem::is_regular_file(dotenv_path, ec)) {
        auto raw_env = read_file(dotenv_path);
        if (!raw_env) {
            return std::unexpected(std::move(raw_env.error()));
        }
        ctx.dotenv = parse_dotenv(*raw_env);
    }

    for (const auto& [k, v] : ctx.dotenv) {
        if (!get_env(k).has_value()) {
            ctx.hook_env.emplace_back(k, v);
        }
    }
    ctx.hook_env.emplace_back("WMAKE_INPUT", ctx.canonical_in.string());
    ctx.hook_env.emplace_back("WMAKE_OUT", ctx.canonical_out.string());
    ctx.hook_env.emplace_back(
        "WMAKE_MODE", ctx.options.mode == BUILD_SERVE ? "serve" : "build");
    return { };
}

std::expected<void, std::string> NpmPreStage::run(BuildContext& ctx)
{
    std::error_code ec;
    const auto pkg_path = ctx.options.input_dir / "package.json";
    if (!ctx.options.run_npm || !std::filesystem::exists(pkg_path, ec)
        || !std::filesystem::is_regular_file(pkg_path, ec)) {
        return { };
    }

    auto pkg_text = read_file(pkg_path);
    if (!pkg_text) {
        return std::unexpected(std::move(pkg_text.error()));
    }
    ctx.pkg_info = inspect_package_json(*pkg_text);

    if (ctx.pkg_info.has_deps
        && !std::filesystem::exists(
            ctx.options.input_dir / "node_modules", ec)) {
        if (auto res = run_command(ctx.options.input_dir, { "npm", "install" });
            !res) {
            return std::unexpected(
                "npm install failed: " + std::move(res.error()));
        }
    }

    if (ctx.pkg_info.has_pre_script) {
        if (auto res = run_command(ctx.options.input_dir,
                { "npm", "run", "wmake:pre" }, ctx.hook_env);
            !res) {
            return std::unexpected(
                "wmake:pre script failed: " + std::move(res.error()));
        }
    }
    return { };
}

std::expected<void, std::string> DiscoverStage::run(BuildContext& ctx)
{
    std::error_code ec;
    std::filesystem::create_directories(ctx.options.output_dir, ec);
    if (ec) {
        return std::unexpected(
            "Failed to create output directory: " + ec.message());
    }

    SitePlan& plan        = ctx.plan;
    const auto static_dir = ctx.options.input_dir / "static";
    const auto comp_dir   = ctx.options.input_dir / "src" / "comp";

    if (std::filesystem::exists(static_dir, ec)
        && std::filesystem::is_directory(static_dir, ec)) {
        for (const auto& entry :
            std::filesystem::recursive_directory_iterator(static_dir, ec)) {
            if (!entry.is_regular_file()) {
                continue;
            }
            const auto rel
                = std::filesystem::relative(entry.path(), static_dir, ec);
            if (ec) {
                return std::unexpected("Failed to resolve static file path: "
                    + entry.path().string());
            }
            plan.static_jobs.push_back(StaticCopyJob { entry.path(), rel });
        }
    }

    if (std::filesystem::exists(comp_dir, ec)
        && std::filesystem::is_directory(comp_dir, ec)) {
        for (const auto& entry :
            std::filesystem::recursive_directory_iterator(comp_dir, ec)) {
            if (!entry.is_regular_file()
                || entry.path().extension() != ".html") {
                continue;
            }
            const auto rel
                = std::filesystem::relative(entry.path(), comp_dir, ec);
            if (ec) {
                return std::unexpected("Failed to resolve component path: "
                    + entry.path().string());
            }
            plan.comp_files.push_back(
                CompFile { entry.path(), rel.generic_string(), { } });
        }
    }

    for (const auto& entry :
        std::filesystem::recursive_directory_iterator(ctx.pages_dir, ec)) {
        if (!entry.is_regular_file()) {
            continue;
        }
        const auto rel
            = std::filesystem::relative(entry.path(), ctx.pages_dir, ec);
        if (ec) {
            return std::unexpected(
                "Failed to resolve page path: " + entry.path().string());
        }

        const auto rel_dir         = normalize_rel_dir(rel.parent_path());
        const std::string dir_key  = rel_dir.generic_string();
        const std::string filename = rel.filename().string();
        const std::string stem     = rel.stem().string();
        const std::string ext      = rel.extension().string();

        std::string_view stripped_stem;
        const FilePhase phase = detect_phase(stem, stripped_stem);

        if (has_legacy_phase_suffix(stem)) {
            const std::string_view marker
                = stem.ends_with(PRE_MARKER) ? PRE_MARKER : POST_MARKER;
            return std::unexpected(std::format(
                "Phase file 'src/pages/{}' uses the old '<name>{}' suffix; "
                "the marker must come first.\n  hint: Rename it to "
                "'{}{}{}'.",
                rel.generic_string(), marker, marker,
                stem.substr(0, stem.size() - marker.size()), ext));
        }

        if (phase == PHASE_PRE || phase == PHASE_POST) {
            if (stripped_stem.empty()) {
                return std::unexpected("Phase file has empty output name: "
                    + rel.generic_string());
            }
            const std::string out_name = std::string(stripped_stem) + ext;
            const auto logical_out     = rel_dir == "."
                ? std::filesystem::path(out_name)
                : rel_dir / out_name;
            const auto out_rel         = clean_html_out_rel(logical_out);

            PageFile pf { entry.path(), rel, rel_dir, out_rel, { }, 0, { },
                { } };
            if (phase == PHASE_PRE) {
                plan.pre_pages.push_back(std::move(pf));
            } else {
                plan.post_pages.push_back(std::move(pf));
            }
            continue;
        }

        if (ext == ".html") {
            if (filename == "[each].html") {
                plan.each_by_dir.emplace(dir_key, plan.each_templates.size());
                plan.each_templates.push_back(PageFile {
                    entry.path(), rel, rel_dir, rel, { }, 0, { }, { } });
            } else if (filename == "[list].html") {
                plan.dirs_with_list.insert(dir_key);
                const auto out_rel = rel_dir == "."
                    ? std::filesystem::path("index.html")
                    : rel_dir / "index.html";
                plan.list_templates.push_back(PageFile {
                    entry.path(), rel, rel_dir, out_rel, { }, 0, { }, { } });
            } else {
                if (filename == "index.html") {
                    plan.dirs_with_index.insert(dir_key);
                }
                plan.regular_pages.push_back(PageFile { entry.path(), rel,
                    rel_dir, clean_html_out_rel(rel), { }, 0, { }, { } });
            }
        } else if (ext == ".md") {
            plan.md_entries.push_back(
                MdFileEntry { entry.path(), rel_dir, { } });
        }
    }

    for (const std::string& dir_key : plan.dirs_with_list) {
        if (plan.dirs_with_index.contains(dir_key)) {
            const std::string loc
                = dir_key.empty() ? "src/pages/" : "src/pages/" + dir_key;
            return std::unexpected(
                std::format("Route conflict in {}: cannot have both "
                            "'index.html' and '[list].html' because both "
                            "write to the same index page.\n  hint: Remove "
                            "either index.html or [list].html.",
                    loc));
        }
    }

    for (const MdFileEntry& md : plan.md_entries) {
        const std::string dir_key = md.rel_dir.generic_string();
        if (!plan.each_by_dir.contains(dir_key)) {
            const std::string loc
                = dir_key.empty() ? "src/pages" : "src/pages/" + dir_key;
            return std::unexpected(std::format(
                "Markdown file '{}' has no '[each].html' template in {}.\n"
                "  hint: Create {}/[each].html to render Markdown files in "
                "this folder.",
                md.abs_path.string(), loc, loc));
        }
    }

    auto register_output = [&](const std::filesystem::path& out_rel)
        -> std::expected<void, std::string> {
        const std::string key = out_rel.generic_string();
        if (!plan.expected_outputs.insert(key).second) {
            return std::unexpected(
                std::format("Duplicate output path '{}': two source files "
                            "resolve to the same output file.",
                    key));
        }
        return { };
    };

    for (const PageFile& p : plan.pre_pages) {
        if (auto res = register_output(p.out_rel); !res) {
            return res;
        }
    }
    for (const PageFile& p : plan.list_templates) {
        if (auto res = register_output(p.out_rel); !res) {
            return res;
        }
    }
    for (const PageFile& p : plan.post_pages) {
        if (auto res = register_output(p.out_rel); !res) {
            return res;
        }
    }
    for (const StaticCopyJob& s : plan.static_jobs) {
        if (auto res = register_output(s.out_rel); !res) {
            return res;
        }
    }

    return { };
}

std::expected<void, std::string> LoadInputsStage::run(
    BuildContext& ctx, ThreadPool& pool)
{
    for (CompFile& comp : ctx.plan.comp_files) {
        pool.enqueue([&comp, &diag = ctx.diag] {
            auto content = read_file(comp.abs_path);
            if (!content) {
                diag.record_error(std::move(content.error()));
                return;
            }
            comp.contents = std::move(*content);
        });
    }

    enqueue_load_pages(pool, ctx.plan.pre_pages, ctx.diag);
    enqueue_load_pages(pool, ctx.plan.regular_pages, ctx.diag);
    enqueue_load_pages(pool, ctx.plan.each_templates, ctx.diag);
    enqueue_load_pages(pool, ctx.plan.list_templates, ctx.diag);
    enqueue_load_pages(pool, ctx.plan.post_pages, ctx.diag);

    return ctx.wait_stage(pool);
}

std::expected<void, std::string> LoadExternalDocsStage::run(
    BuildContext& ctx, ThreadPool& pool)
{
    for (PageFile& page : ctx.plan.regular_pages) {
        const std::string label = "src/pages/" + page.rel_path.generic_string();
        if (auto valid = validate_route_frontmatter(page.frontmatter, label);
            !valid) {
            return valid;
        }

        std::string slug = page.rel_path.stem().string();
        if (const auto it = page.frontmatter.find("slug");
            it != page.frontmatter.end()) {
            slug                = it->second;
            const auto html_rel = (page.rel_dir == ".")
                ? std::filesystem::path(slug + ".html")
                : (page.rel_dir / (slug + ".html"));
            page.out_rel        = clean_html_out_rel(html_rel);
        }

        const std::string key = page.out_rel.generic_string();
        if (!ctx.plan.expected_outputs.insert(key).second) {
            return std::unexpected(
                std::format("Duplicate output path '{}': two source files "
                            "resolve to the same output file.",
                    key));
        }

        page.page_meta.rel_path = page.rel_path;
        page.page_meta.rel_dir  = page.rel_dir;
        page.page_meta.out_rel  = page.out_rel;
        page.page_meta.filename = page.rel_path.filename().string();
        page.page_meta.slug     = std::move(slug);
        page.page_meta.url      = clean_out_url(page.out_rel);
        page.page_meta.meta     = page.frontmatter;
        page.page_meta.meta.insert_or_assign("url", page.page_meta.url);
        page.page_meta.meta.insert_or_assign("slug", page.page_meta.slug);
    }

    auto is_truthy_fm
        = [](const StringMap<std::string>& fm, std::string_view key) -> bool {
        const auto it = fm.find(key);
        if (it == fm.end()) {
            return false;
        }
        const std::string lower = ascii_lower(it->second);
        return lower == "true" || lower == "yes" || lower == "1";
    };

    StringMap<MarkdownOptions> md_opts_by_dir;
    std::vector<MdFileEntry> all_md = ctx.plan.md_entries;
    for (const PageFile& tmpl : ctx.plan.each_templates) {
        const std::string dir_key = tmpl.rel_dir.generic_string();
        if (const auto it = tmpl.frontmatter.find("pager_sort");
            it != tmpl.frontmatter.end() && !it->second.empty()) {
            ctx.pager_sort_by_dir.insert_or_assign(dir_key, it->second);
        }

        MarkdownOptions md_opts;
        md_opts.smart_typography = is_truthy_fm(tmpl.frontmatter, "smart");
        md_opts.strip_prefix = is_truthy_fm(tmpl.frontmatter, "strip_prefix");
        md_opts_by_dir.insert_or_assign(dir_key, md_opts);

        const auto src_it = tmpl.frontmatter.find("src");
        if (src_it == tmpl.frontmatter.end() || src_it->second.empty()) {
            continue;
        }

        const auto candidate = resolve_allowed_path(
            ctx.canonical_in, src_it->second, ctx.canonical_extra_roots);
        if (!candidate.has_value()) {
            return std::unexpected(std::format(
                "src/pages/{}: frontmatter src '{}' escapes the site root "
                "directory '{}' (pass --allow-root <dir> to allow reading a "
                "parent/monorepo directory).",
                tmpl.rel_path.generic_string(), src_it->second,
                ctx.canonical_in.string()));
        }
        std::error_code ec;
        if (!std::filesystem::exists(*candidate, ec)
            || !std::filesystem::is_directory(*candidate, ec)) {
            return std::unexpected(std::format(
                "src/pages/{}: frontmatter src directory '{}' (resolved to "
                "'{}', relative to project root '{}') does not exist.",
                tmpl.rel_path.generic_string(), src_it->second,
                candidate->string(), ctx.canonical_in.string()));
        }

        for (const auto& entry :
            std::filesystem::directory_iterator(*candidate, ec)) {
            if (ec) {
                return std::unexpected(
                    std::format("Failed to read directory '{}': {}",
                        candidate->string(), ec.message()));
            }
            if (entry.is_regular_file() && entry.path().extension() == ".md") {
                all_md.push_back(
                    MdFileEntry { entry.path(), tmpl.rel_dir, tmpl.rel_dir });
            }
        }
    }

    if (all_md.empty()) {
        return { };
    }

    ctx.docs.resize(all_md.size());
    for (std::size_t i = 0; i < all_md.size(); ++i) {
        const std::string dir_key = all_md[i].rel_dir.generic_string();
        MarkdownOptions md_opts;
        if (const auto it = md_opts_by_dir.find(dir_key);
            it != md_opts_by_dir.end()) {
            md_opts = it->second;
        }
        pool.enqueue([i, md_opts, &all_md, &ctx] {
            auto doc = load_markdown_doc(all_md[i].abs_path, ctx.pages_dir,
                all_md[i].route_dir, md_opts);
            if (!doc) {
                ctx.diag.record_error(std::move(doc.error()));
                return;
            }
            ctx.docs[i] = std::move(*doc);
        });
    }
    return ctx.wait_stage(pool);
}

std::expected<void, std::string> IndexContentStage::run(BuildContext& ctx)
{
    if (!ctx.options.include_drafts) {
        std::erase_if(ctx.docs, is_draft_doc);
    }

    for (const MarkdownDoc& doc : ctx.docs) {
        const std::string key = doc.out_rel.generic_string();
        if (!ctx.plan.expected_outputs.insert(key).second) {
            return std::unexpected("Duplicate output path: " + key);
        }
    }

    ctx.components.reserve(ctx.plan.comp_files.size());
    for (CompFile& comp : ctx.plan.comp_files) {
        ctx.components.emplace(std::move(comp.key), std::move(comp.contents));
    }

    std::ranges::sort(ctx.docs, [](const MarkdownDoc& a, const MarkdownDoc& b) {
        return natural_compare(
                   a.rel_path.generic_string(), b.rel_path.generic_string())
            < 0;
    });

    populate_prev_next(ctx.docs, ctx.pager_sort_by_dir);

    for (const PageFile& page : ctx.plan.list_templates) {
        const RenderContext inspect_ctx {
            .docs        = ctx.docs,
            .components  = ctx.components,
            .current_dir = page.rel_dir,
            .source_name = "src/pages/" + page.rel_path.generic_string(),
            .input_dir   = ctx.options.input_dir,
            .base_line   = page.body_line_offset,
            .dotenv      = &ctx.dotenv,
            .offline     = ctx.options.offline,
            .allow_exec  = ctx.options.allow_exec,
            .exec_env    = &ctx.hook_env,
            .extra_roots = &ctx.canonical_extra_roots,
        };
        const PaginationSpec spec
            = inspect_pagination(page.contents, inspect_ctx);

        const std::size_t total_pages = spec.per_page > 0
            ? std::max<std::size_t>(
                  1, (spec.total_items + spec.per_page - 1) / spec.per_page)
            : 1;

        const auto logical_rel_for = [&](std::size_t p) {
            const std::string fname
                = p == 0 ? "index.html" : (std::to_string(p + 1) + ".html");
            return page.rel_dir == "." ? std::filesystem::path(fname)
                                       : page.rel_dir / fname;
        };

        for (std::size_t p = 0; p < total_pages; ++p) {
            const auto logical_rel = logical_rel_for(p);
            const auto out_rel     = clean_html_out_rel(logical_rel);
            if (p > 0) {
                const std::string key = out_rel.generic_string();
                if (!ctx.plan.expected_outputs.insert(key).second) {
                    return std::unexpected("Duplicate output path: " + key);
                }
            }

            DynamicPageJob job;
            job.tmpl       = &page;
            job.out_rel    = out_rel;
            job.pagination = PaginationState { p, spec.per_page };
            job.page_meta  = make_file_artifact(logical_rel, out_rel);
            job.page_meta.meta["page_num"]   = std::to_string(p + 1);
            job.page_meta.meta["page_count"] = std::to_string(total_pages);
            if (p > 0) {
                job.page_meta.meta["prev_page_url"]
                    = clean_out_url(clean_html_out_rel(logical_rel_for(p - 1)));
            }
            if (p + 1 < total_pages) {
                job.page_meta.meta["next_page_url"]
                    = clean_out_url(clean_html_out_rel(logical_rel_for(p + 1)));
            }
            for (const auto& [k, v] : page.frontmatter) {
                job.page_meta.meta.try_emplace(k, v);
            }
            ctx.list_jobs.push_back(std::move(job));
        }
    }

    ctx.comp_count = ctx.components.size();
    ctx.each_count = ctx.docs.size();
    ctx.list_count = ctx.list_jobs.size();
    return { };
}

std::expected<void, std::string> RenderPreStage::run(
    BuildContext& ctx, ThreadPool& pool)
{
    if (ctx.plan.pre_pages.empty()) {
        return { };
    }
    const auto pre_sources = build_pre_sources(ctx.plan, ctx.docs);
    ctx.render_page_batch(pool, ctx.plan.pre_pages, pre_sources, RENDER_PRE);
    if (auto res = ctx.wait_stage(pool); !res) {
        return res;
    }
    return ctx.flush_emitted(true);
}

std::expected<void, std::string> RenderMainStage::run(
    BuildContext& ctx, ThreadPool& pool)
{
    ctx.render_page_batch(pool, ctx.plan.regular_pages, ctx.docs, RENDER_MAIN);

    for (const MarkdownDoc& doc : ctx.docs) {
        const PageFile& tmpl = ctx.plan.each_templates[ctx.plan.each_by_dir.at(
            doc.rel_dir.generic_string())];
        const RenderContext rctx {
            .docs        = ctx.docs,
            .components  = ctx.components,
            .current_dir = doc.rel_dir,
            .active_doc  = &doc,
            .source_name = "src/pages/" + tmpl.rel_path.generic_string(),
            .input_dir   = ctx.options.input_dir,
            .base_line   = tmpl.body_line_offset,
            .dotenv      = &ctx.dotenv,
            .emitted     = &ctx.emitted,
            .phase       = RENDER_MAIN,
            .offline     = ctx.options.offline,
            .allow_exec  = ctx.options.allow_exec,
            .exec_env    = &ctx.hook_env,
            .extra_roots = &ctx.canonical_extra_roots,
        };
        ctx.enqueue_render_write(pool, tmpl.contents,
            ctx.options.output_dir / doc.out_rel, rctx,
            " (src/pages/" + doc.rel_path.generic_string() + ")");
    }

    for (const DynamicPageJob& job : ctx.list_jobs) {
        const RenderContext rctx {
            .docs        = ctx.docs,
            .components  = ctx.components,
            .current_dir = job.tmpl->rel_dir,
            .active_doc  = &job.page_meta,
            .source_name = "src/pages/" + job.tmpl->rel_path.generic_string(),
            .input_dir   = ctx.options.input_dir,
            .pagination  = job.pagination,
            .base_line   = job.tmpl->body_line_offset,
            .dotenv      = &ctx.dotenv,
            .emitted     = &ctx.emitted,
            .phase       = RENDER_MAIN,
            .offline     = ctx.options.offline,
            .allow_exec  = ctx.options.allow_exec,
            .exec_env    = &ctx.hook_env,
            .extra_roots = &ctx.canonical_extra_roots,
        };
        ctx.enqueue_render_write(pool, job.tmpl->contents,
            ctx.options.output_dir / job.out_rel, rctx);
    }

    if (auto res = ctx.wait_stage(pool); !res) {
        return res;
    }
    return ctx.flush_emitted(true);
}

std::expected<void, std::string> RenderPostStage::run(
    BuildContext& ctx, ThreadPool& pool)
{
    if (ctx.plan.post_pages.empty()) {
        return { };
    }
    const auto post_artifacts = build_post_artifacts(
        ctx.plan, ctx.docs, ctx.list_jobs, ctx.emitted_artifacts);
    ctx.render_page_batch(
        pool, ctx.plan.post_pages, post_artifacts, RENDER_POST);
    if (auto res = ctx.wait_stage(pool); !res) {
        return res;
    }
    return ctx.flush_emitted(false);
}

std::expected<void, std::string> CopyStaticStage::run(
    BuildContext& ctx, ThreadPool& pool)
{
    for (const StaticCopyJob& job : ctx.plan.static_jobs) {
        const auto dst = ctx.options.output_dir / job.out_rel;
        pool.enqueue([src = job.src, dst, &diag = ctx.diag] {
            if (auto res = copy_file_overwrite(src, dst); !res) {
                diag.record_error(std::move(res.error()));
            }
        });
    }
    return ctx.wait_stage(pool);
}

std::expected<void, std::string> PruneManifestStage::run(BuildContext& ctx)
{
    std::error_code ec;
    const auto manifest_path = ctx.options.output_dir / MANIFEST_FILENAME;
    const auto canonical_out
        = std::filesystem::weakly_canonical(ctx.options.output_dir, ec);
    if (ec) {
        return std::unexpected(
            "Failed to resolve output directory: " + ec.message());
    }

    std::size_t pruned = 0;
    if (std::filesystem::exists(manifest_path, ec)
        && std::filesystem::is_regular_file(manifest_path, ec)) {
        auto prev = read_file(manifest_path);
        if (!prev) {
            return std::unexpected(std::move(prev.error()));
        }

        std::size_t pos = 0;
        while (pos < prev->size()) {
            const std::size_t nl = prev->find('\n', pos);
            std::string_view line(prev->data() + pos,
                nl == std::string::npos ? prev->size() - pos : nl - pos);
            if (!line.empty() && line.back() == '\r') {
                line.remove_suffix(1);
            }
            pos = nl == std::string::npos ? prev->size() : nl + 1;

            const auto norm_line
                = std::filesystem::path(line).lexically_normal();
            if (!is_safe_rel_path(norm_line)
                || ctx.plan.expected_outputs.contains(line)) {
                continue;
            }

            const auto target
                = ctx.options.output_dir / std::filesystem::path(line);
            const auto st = std::filesystem::symlink_status(target, ec);
            if (ec || !std::filesystem::is_regular_file(st)) {
                ec.clear();
                continue;
            }

            std::filesystem::remove(target, ec);
            if (ec) {
                return std::unexpected("Failed to remove stale file "
                    + target.string() + ": " + ec.message());
            }
            ++pruned;

            auto dir = target.parent_path();
            while (!dir.empty()) {
                const auto canon_dir
                    = std::filesystem::weakly_canonical(dir, ec);
                if (ec || canon_dir == canonical_out
                    || !is_path_within(canon_dir, canonical_out)) {
                    ec.clear();
                    break;
                }
                if (!std::filesystem::is_empty(dir, ec) || ec) {
                    ec.clear();
                    break;
                }
                std::filesystem::remove(dir, ec);
                if (ec) {
                    ec.clear();
                    break;
                }
                dir = dir.parent_path();
            }
        }
    }

    std::vector<std::string> sorted_outputs(
        ctx.plan.expected_outputs.begin(), ctx.plan.expected_outputs.end());
    std::ranges::sort(sorted_outputs);

    std::string manifest_text;
    for (const std::string& entry : sorted_outputs) {
        manifest_text.append(entry);
        manifest_text.push_back('\n');
    }
    if (auto res = write_file(manifest_path, manifest_text); !res) {
        return std::unexpected(std::move(res.error()));
    }

    ctx.pruned_files = pruned;
    return { };
}

std::expected<void, std::string> NpmPostStage::run(BuildContext& ctx)
{
    if (ctx.options.run_npm && ctx.pkg_info.has_post_script) {
        if (auto res = run_command(ctx.options.input_dir,
                { "npm", "run", "wmake:post" }, ctx.hook_env);
            !res) {
            return std::unexpected(
                "wmake:post script failed: " + std::move(res.error()));
        }
    }
    return { };
}

} // namespace wm
