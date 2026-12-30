#include "wmake.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace wm {

namespace {

    enum FilePhase : std::uint8_t {
        PHASE_MAIN,
        PHASE_PRE,
        PHASE_POST,
    };

    constexpr std::string_view PRE_SUFFIX        = "[pre]";
    constexpr std::string_view POST_SUFFIX       = "[post]";
    constexpr std::string_view MANIFEST_FILENAME = ".wmake-manifest";

    struct StaticCopyJob {
        std::filesystem::path src;
        std::filesystem::path out_rel;
    };

    struct PageFile {
        std::filesystem::path abs_path;
        std::filesystem::path rel_path;
        std::filesystem::path rel_dir;
        std::filesystem::path out_rel;
        std::string contents;
        std::uint32_t body_line_offset = 0;
        std::unordered_map<std::string, std::string> frontmatter;
        MarkdownDoc page_meta;
    };

    struct CompFile {
        std::filesystem::path abs_path;
        std::string key;
        std::string contents;
    };

    struct MdFileEntry {
        std::filesystem::path abs_path;
        std::filesystem::path rel_dir;
        std::filesystem::path route_dir;
    };

    struct SitePlan {
        std::vector<StaticCopyJob> static_jobs;
        std::vector<CompFile> comp_files;
        std::vector<PageFile> pre_pages;
        std::vector<PageFile> regular_pages;
        std::vector<PageFile> each_templates;
        std::vector<PageFile> list_templates;
        std::vector<PageFile> tag_templates;
        std::vector<PageFile> post_pages;
        std::vector<MdFileEntry> md_entries;
        std::unordered_set<std::string> dirs_with_index;
        std::unordered_set<std::string> dirs_with_list;
        std::unordered_map<std::string, std::size_t> each_by_dir;
        std::unordered_set<std::string> expected_outputs;
    };

    struct DynamicPageJob {
        const PageFile* tmpl = nullptr;
        std::filesystem::path out_rel;
        MarkdownDoc page_meta;
        PaginationState pagination;
        std::string tag_filter;
    };

    struct BuildDiagnostics {
        std::mutex mutex;
        std::string first_error;
        std::vector<std::string> warnings;

        void record_error(std::string msg)
        {
            std::scoped_lock lock(mutex);
            if (first_error.empty()) {
                first_error = std::move(msg);
            }
        }

        void record_warnings(
            std::vector<std::string>& local, std::string_view suffix = "")
        {
            if (local.empty()) {
                return;
            }
            std::scoped_lock lock(mutex);
            for (std::string& w : local) {
                if (!suffix.empty()) {
                    w.append(suffix);
                }
                warnings.push_back(std::move(w));
            }
        }

        BuildError take_error(std::string msg)
        {
            std::ranges::sort(warnings);
            return BuildError { std::move(msg), std::move(warnings) };
        }
    };

    struct PackageInfo {
        bool has_deps        = false;
        bool has_pre_script  = false;
        bool has_post_script = false;
    };

    std::filesystem::path normalize_dir(const std::filesystem::path& p)
    {
        return p.empty() ? std::filesystem::path(".") : p;
    }

    constexpr EscapeMode escape_mode_for_ext(std::string_view ext) noexcept
    {
        if (ext == ".html" || ext == ".htm" || ext == ".xml" || ext == ".svg"
            || ext == ".xhtml") {
            return ESCAPE_HTML;
        }
        return ESCAPE_NONE;
    }

    FilePhase detect_phase(
        std::string_view stem, std::string_view& stripped_stem) noexcept
    {
        if (stem.ends_with(PRE_SUFFIX)) {
            stripped_stem = stem.substr(0, stem.size() - PRE_SUFFIX.size());
            return PHASE_PRE;
        }
        if (stem.ends_with(POST_SUFFIX)) {
            stripped_stem = stem.substr(0, stem.size() - POST_SUFFIX.size());
            return PHASE_POST;
        }
        stripped_stem = stem;
        return PHASE_MAIN;
    }

    MarkdownDoc make_file_artifact(const std::filesystem::path& logical_rel,
        const std::filesystem::path& out_rel)
    {
        MarkdownDoc doc;
        doc.rel_path = logical_rel;
        doc.rel_dir  = normalize_dir(logical_rel.parent_path());
        doc.out_rel  = out_rel;
        doc.filename = logical_rel.filename().string();
        doc.slug     = logical_rel.stem().string();
        doc.url      = clean_out_url(out_rel);
        doc.meta.emplace("url", doc.url);
        doc.meta.emplace("slug", doc.slug);
        return doc;
    }

    void skip_json_ws(std::string_view s, std::size_t& i) noexcept
    {
        while (i < s.size()
            && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) {
            ++i;
        }
    }

    std::string parse_json_string(std::string_view s, std::size_t& i)
    {
        std::string out;
        if (i >= s.size() || s[i] != '"') {
            return out;
        }
        ++i;
        while (i < s.size() && s[i] != '"') {
            if (s[i] == '\\' && i + 1 < s.size()) {
                ++i;
            }
            out.push_back(s[i++]);
        }
        if (i < s.size() && s[i] == '"') {
            ++i;
        }
        return out;
    }

    void skip_json_string(std::string_view s, std::size_t& i) noexcept
    {
        if (i >= s.size() || s[i] != '"') {
            return;
        }
        ++i;
        while (i < s.size() && s[i] != '"') {
            if (s[i] == '\\' && i + 1 < s.size()) {
                ++i;
            }
            ++i;
        }
        if (i < s.size()) {
            ++i;
        }
    }

    void skip_json_value(std::string_view s, std::size_t& i) noexcept
    {
        skip_json_ws(s, i);
        if (i >= s.size()) {
            return;
        }
        if (s[i] == '"') {
            skip_json_string(s, i);
            return;
        }
        if (s[i] == '{' || s[i] == '[') {
            int depth = 0;
            while (i < s.size()) {
                if (s[i] == '"') {
                    skip_json_string(s, i);
                    continue;
                }
                const char ch = s[i++];
                if (ch == '{' || ch == '[') {
                    ++depth;
                } else if (ch == '}' || ch == ']') {
                    if (--depth == 0) {
                        return;
                    }
                }
            }
            return;
        }
        while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']'
            && s[i] != ' ' && s[i] != '\t' && s[i] != '\n' && s[i] != '\r') {
            ++i;
        }
    }

    PackageInfo inspect_package_json(std::string_view json)
    {
        PackageInfo info;
        std::size_t i = 0;
        skip_json_ws(json, i);
        if (i >= json.size() || json[i] != '{') {
            return info;
        }
        ++i;

        while (i < json.size()) {
            skip_json_ws(json, i);
            if (i >= json.size() || json[i] == '}') {
                break;
            }
            if (json[i] == ',') {
                ++i;
                continue;
            }
            if (json[i] != '"') {
                break;
            }
            const std::string section = parse_json_string(json, i);
            skip_json_ws(json, i);
            if (i >= json.size() || json[i] != ':') {
                break;
            }
            ++i;
            skip_json_ws(json, i);

            const bool is_deps
                = (section == "dependencies" || section == "devDependencies");
            const bool is_scripts = (section == "scripts");

            if ((is_deps || is_scripts) && i < json.size() && json[i] == '{') {
                ++i;
                while (i < json.size()) {
                    skip_json_ws(json, i);
                    if (i >= json.size() || json[i] == '}') {
                        if (i < json.size()) {
                            ++i;
                        }
                        break;
                    }
                    if (json[i] == ',') {
                        ++i;
                        continue;
                    }
                    if (json[i] != '"') {
                        break;
                    }
                    const std::string key = parse_json_string(json, i);
                    if (is_deps && !key.empty()) {
                        info.has_deps = true;
                    }
                    if (is_scripts) {
                        if (key == "wmake:pre") {
                            info.has_pre_script = true;
                        } else if (key == "wmake:post") {
                            info.has_post_script = true;
                        }
                    }
                    skip_json_ws(json, i);
                    if (i < json.size() && json[i] == ':') {
                        ++i;
                        skip_json_value(json, i);
                    }
                }
            } else {
                skip_json_value(json, i);
            }
        }

        return info;
    }

    std::expected<PackageInfo, std::string> run_npm_pre_phase(
        const BuildOptions& options, const EnvList& hook_env)
    {
        PackageInfo info;
        std::error_code ec;
        const auto pkg_path = options.input_dir / "package.json";
        if (!options.run_npm || !std::filesystem::exists(pkg_path, ec)
            || !std::filesystem::is_regular_file(pkg_path, ec)) {
            return info;
        }

        auto pkg_text = read_file(pkg_path);
        if (!pkg_text) {
            return std::unexpected(std::move(pkg_text.error()));
        }
        info = inspect_package_json(*pkg_text);

        if (info.has_deps
            && !std::filesystem::exists(
                options.input_dir / "node_modules", ec)) {
            if (auto res = run_command(options.input_dir, { "npm", "install" });
                !res) {
                return std::unexpected(
                    "npm install failed: " + std::move(res.error()));
            }
        }

        if (info.has_pre_script) {
            if (auto res = run_command(
                    options.input_dir, { "npm", "run", "wmake:pre" }, hook_env);
                !res) {
                return std::unexpected(
                    "wmake:pre script failed: " + std::move(res.error()));
            }
        }

        return info;
    }

    std::expected<SitePlan, std::string> discover_site(
        const std::filesystem::path& input_dir)
    {
        SitePlan plan;
        std::error_code ec;
        const auto pages_dir  = input_dir / "src" / "pages";
        const auto static_dir = input_dir / "static";
        const auto comp_dir   = input_dir / "src" / "comp";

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
                    return std::unexpected(
                        "Failed to resolve static file path: "
                        + entry.path().string());
                }
                plan.static_jobs.push_back(StaticCopyJob {
                    entry.path(), std::filesystem::path("static") / rel });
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
            std::filesystem::recursive_directory_iterator(pages_dir, ec)) {
            if (!entry.is_regular_file()) {
                continue;
            }
            const auto rel
                = std::filesystem::relative(entry.path(), pages_dir, ec);
            if (ec) {
                return std::unexpected(
                    "Failed to resolve page path: " + entry.path().string());
            }

            const auto rel_dir         = normalize_dir(rel.parent_path());
            const std::string dir_key  = rel_dir.generic_string();
            const std::string filename = rel.filename().string();
            const std::string stem     = rel.stem().string();
            const std::string ext      = rel.extension().string();

            std::string_view stripped_stem;
            const FilePhase phase = detect_phase(stem, stripped_stem);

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
                    plan.each_by_dir.emplace(
                        dir_key, plan.each_templates.size());
                    plan.each_templates.push_back(PageFile {
                        entry.path(), rel, rel_dir, rel, { }, 0, { }, { } });
                } else if (filename == "[list].html") {
                    plan.dirs_with_list.insert(dir_key);
                    const auto out_rel = rel_dir == "."
                        ? std::filesystem::path("index.html")
                        : rel_dir / "index.html";
                    plan.list_templates.push_back(PageFile { entry.path(), rel,
                        rel_dir, out_rel, { }, 0, { }, { } });
                } else if (filename == "[tag].html") {
                    plan.tag_templates.push_back(PageFile {
                        entry.path(), rel, rel_dir, rel, { }, 0, { }, { } });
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

        return plan;
    }

    std::expected<void, std::string> validate_plan(SitePlan& plan)
    {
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
                return std::unexpected(
                    std::format("Markdown file '{}' has no '[each].html' "
                                "template in {}.\n  hint: Create "
                                "{}/[each].html to render Markdown files in "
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
            plan.expected_outputs.insert(s.out_rel.generic_string());
        }

        return { };
    }

    void enqueue_load_pages(ThreadPool& pool, std::vector<PageFile>& pages,
        BuildDiagnostics& diag, bool parse_html_frontmatter)
    {
        for (PageFile& page : pages) {
            pool.enqueue([&page, &diag, parse_html_frontmatter] {
                auto content = read_file(page.abs_path);
                if (!content) {
                    diag.record_error(std::move(content.error()));
                    return;
                }
                if (parse_html_frontmatter
                    && (page.rel_path.extension() == ".html"
                        || page.rel_path.extension() == ".htm")) {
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

    std::expected<void, std::string> finalize_regular_pages(SitePlan& plan)
    {
        for (PageFile& page : plan.regular_pages) {
            const std::string label
                = "src/pages/" + page.rel_path.generic_string();
            if (auto valid
                = validate_route_frontmatter(page.frontmatter, label);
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
            if (!plan.expected_outputs.insert(key).second) {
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
        return { };
    }

    std::expected<std::vector<MdFileEntry>, std::string>
    collect_external_each_mds(const SitePlan& plan,
        const std::filesystem::path& canonical_in,
        std::unordered_map<std::string, std::string>& pager_sort_by_dir)
    {
        std::vector<MdFileEntry> extra;
        for (const PageFile& tmpl : plan.each_templates) {
            const std::string dir_key = tmpl.rel_dir.generic_string();
            if (const auto it = tmpl.frontmatter.find("pager_sort");
                it != tmpl.frontmatter.end() && !it->second.empty()) {
                pager_sort_by_dir.insert_or_assign(dir_key, it->second);
            }

            const auto src_it = tmpl.frontmatter.find("src");
            if (src_it == tmpl.frontmatter.end() || src_it->second.empty()) {
                continue;
            }

            std::string_view rel(src_it->second);
            while (
                !rel.empty() && (rel.front() == '/' || rel.front() == '\\')) {
                rel.remove_prefix(1);
            }
            const auto rel_path = std::filesystem::path(rel).lexically_normal();
            bool escapes        = rel_path.empty() || rel_path.is_absolute();
            if (!escapes) {
                for (const auto& part : rel_path) {
                    if (part == "..") {
                        escapes = true;
                        break;
                    }
                }
            }
            std::error_code ec;
            const auto candidate = std::filesystem::weakly_canonical(
                canonical_in / rel_path, ec);
            if (!escapes && (ec || !is_path_within(candidate, canonical_in))) {
                escapes = true;
            }
            if (escapes) {
                return std::unexpected(std::format(
                    "src/pages/{}: frontmatter src '{}' escapes the site root "
                    "directory.",
                    tmpl.rel_path.generic_string(), src_it->second));
            }
            if (!std::filesystem::exists(candidate, ec)
                || !std::filesystem::is_directory(candidate, ec)) {
                return std::unexpected(std::format(
                    "src/pages/{}: frontmatter src directory '{}' does not "
                    "exist.",
                    tmpl.rel_path.generic_string(), src_it->second));
            }

            for (const auto& entry :
                std::filesystem::directory_iterator(candidate, ec)) {
                if (ec) {
                    return std::unexpected(
                        std::format("Failed to read directory '{}': {}",
                            candidate.string(), ec.message()));
                }
                if (entry.is_regular_file()
                    && entry.path().extension() == ".md") {
                    extra.push_back(MdFileEntry {
                        entry.path(), tmpl.rel_dir, tmpl.rel_dir });
                }
            }
        }
        return extra;
    }

    std::expected<void, BuildError> wait_or_error(
        ThreadPool& pool, BuildDiagnostics& diag)
    {
        pool.wait();
        if (!diag.first_error.empty()) {
            return std::unexpected(
                diag.take_error(std::move(diag.first_error)));
        }
        return { };
    }

    void enqueue_render_write(ThreadPool& pool,
        const std::string& template_source, std::filesystem::path dst,
        RenderContext ctx, BuildDiagnostics& diag, std::string note = { })
    {
        pool.enqueue(
            [&template_source, dst = std::move(dst), ctx = std::move(ctx),
                &diag, note = std::move(note)]() mutable {
                std::vector<std::string> local_warnings;
                ctx.warnings  = &local_warnings;
                auto rendered = render_html_template(template_source, ctx);
                diag.record_warnings(local_warnings, note);
                if (!rendered) {
                    diag.record_error(std::move(rendered.error()) + note);
                    return;
                }
                if (auto res = write_file(dst, *rendered); !res) {
                    diag.record_error(std::move(res.error()));
                }
            });
    }

    void render_page_batch(ThreadPool& pool, const std::vector<PageFile>& pages,
        const std::vector<MarkdownDoc>& docs, const ComponentMap& components,
        const std::filesystem::path& input_dir,
        const std::filesystem::path& output_dir, const EnvMap& dotenv,
        BuildDiagnostics& diag)
    {
        for (const PageFile& page : pages) {
            const MarkdownDoc* active
                = page.page_meta.url.empty() ? nullptr : &page.page_meta;
            const RenderContext ctx {
                .docs        = docs,
                .components  = components,
                .current_dir = page.rel_dir,
                .active_doc  = active,
                .escape_mode
                = escape_mode_for_ext(page.out_rel.extension().string()),
                .source_name = "src/pages/" + page.rel_path.generic_string(),
                .input_dir   = input_dir,
                .base_line   = page.body_line_offset,
                .dotenv      = &dotenv,
            };
            enqueue_render_write(
                pool, page.contents, output_dir / page.out_rel, ctx, diag);
        }
    }

    void render_each_pages(ThreadPool& pool, const SitePlan& plan,
        const std::vector<MarkdownDoc>& docs, const ComponentMap& components,
        const std::filesystem::path& input_dir,
        const std::filesystem::path& output_dir, const EnvMap& dotenv,
        BuildDiagnostics& diag)
    {
        for (const MarkdownDoc& doc : docs) {
            const PageFile& tmpl = plan.each_templates[plan.each_by_dir.at(
                doc.rel_dir.generic_string())];
            const RenderContext ctx {
                .docs        = docs,
                .components  = components,
                .current_dir = doc.rel_dir,
                .active_doc  = &doc,
                .source_name = "src/pages/" + tmpl.rel_path.generic_string(),
                .input_dir   = input_dir,
                .base_line   = tmpl.body_line_offset,
                .dotenv      = &dotenv,
            };
            enqueue_render_write(pool, tmpl.contents, output_dir / doc.out_rel,
                ctx, diag,
                " (src/pages/" + doc.rel_path.generic_string() + ")");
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

    bool is_draft_doc(const MarkdownDoc& doc) noexcept
    {
        const auto it = doc.meta.find("draft");
        if (it == doc.meta.end()) {
            return false;
        }
        std::string lower;
        lower.reserve(it->second.size());
        for (const unsigned char ch : it->second) {
            if (ch >= 'A' && ch <= 'Z') {
                lower.push_back(static_cast<char>(ch + ('a' - 'A')));
            } else {
                lower.push_back(static_cast<char>(ch));
            }
        }
        return lower == "true" || lower == "yes" || lower == "1";
    }

    void populate_prev_next(std::vector<MarkdownDoc>& docs,
        const std::unordered_map<std::string, std::string>& pager_sort_by_dir)
    {
        std::unordered_map<std::string, std::vector<std::size_t>> by_dir;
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

    std::expected<std::vector<DynamicPageJob>, std::string> build_list_jobs(
        SitePlan& plan, const std::vector<MarkdownDoc>& docs,
        const ComponentMap& components, const std::filesystem::path& input_dir,
        const EnvMap& dotenv)
    {
        std::vector<DynamicPageJob> jobs;
        for (const PageFile& page : plan.list_templates) {
            const RenderContext inspect_ctx {
                .docs        = docs,
                .components  = components,
                .current_dir = page.rel_dir,
                .source_name = "src/pages/" + page.rel_path.generic_string(),
                .input_dir   = input_dir,
                .base_line   = page.body_line_offset,
                .dotenv      = &dotenv,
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
                    if (!plan.expected_outputs.insert(key).second) {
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
                    job.page_meta.meta["prev_page_url"] = clean_out_url(
                        clean_html_out_rel(logical_rel_for(p - 1)));
                }
                if (p + 1 < total_pages) {
                    job.page_meta.meta["next_page_url"] = clean_out_url(
                        clean_html_out_rel(logical_rel_for(p + 1)));
                }
                for (const auto& [k, v] : page.frontmatter) {
                    job.page_meta.meta.try_emplace(k, v);
                }
                jobs.push_back(std::move(job));
            }
        }
        return jobs;
    }

    std::expected<std::vector<DynamicPageJob>, std::string> build_tag_jobs(
        SitePlan& plan, const std::vector<MarkdownDoc>& docs)
    {
        std::vector<DynamicPageJob> jobs;
        if (plan.tag_templates.empty()) {
            return jobs;
        }

        const auto tags = collect_site_tags(docs);
        for (const PageFile& tmpl : plan.tag_templates) {
            for (const TagSummary& summary : tags) {
                const auto logical_rel = tmpl.rel_dir == "."
                    ? std::filesystem::path(summary.slug + ".html")
                    : tmpl.rel_dir / (summary.slug + ".html");
                const auto out_rel     = clean_html_out_rel(logical_rel);
                const std::string key  = out_rel.generic_string();
                if (!plan.expected_outputs.insert(key).second) {
                    return std::unexpected("Duplicate output path: " + key);
                }

                DynamicPageJob job;
                job.tmpl       = &tmpl;
                job.out_rel    = out_rel;
                job.tag_filter = summary.slug;
                job.page_meta  = make_file_artifact(logical_rel, out_rel);
                job.page_meta.meta["tag"]       = summary.display;
                job.page_meta.meta["tag_count"] = std::to_string(summary.count);
                for (const auto& [k, v] : tmpl.frontmatter) {
                    job.page_meta.meta.try_emplace(k, v);
                }
                jobs.push_back(std::move(job));
            }
        }
        return jobs;
    }

    void render_dynamic_jobs(ThreadPool& pool,
        const std::vector<DynamicPageJob>& jobs,
        const std::vector<MarkdownDoc>& docs, const ComponentMap& components,
        const std::filesystem::path& input_dir,
        const std::filesystem::path& output_dir, const EnvMap& dotenv,
        BuildDiagnostics& diag)
    {
        for (const DynamicPageJob& job : jobs) {
            const RenderContext ctx {
                .docs        = docs,
                .components  = components,
                .current_dir = job.tmpl->rel_dir,
                .active_doc  = &job.page_meta,
                .source_name
                = "src/pages/" + job.tmpl->rel_path.generic_string(),
                .input_dir  = input_dir,
                .pagination = job.pagination,
                .tag_filter = job.tag_filter,
                .base_line  = job.tmpl->body_line_offset,
                .dotenv     = &dotenv,
            };
            enqueue_render_write(
                pool, job.tmpl->contents, output_dir / job.out_rel, ctx, diag);
        }
    }

    std::vector<MarkdownDoc> build_post_artifacts(const SitePlan& plan,
        const std::vector<MarkdownDoc>& docs,
        const std::vector<DynamicPageJob>& list_jobs,
        const std::vector<DynamicPageJob>& tag_jobs)
    {
        std::vector<MarkdownDoc> artifacts;
        artifacts.reserve(docs.size() + plan.regular_pages.size()
            + list_jobs.size() + tag_jobs.size() + plan.pre_pages.size()
            + plan.static_jobs.size());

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
        for (const DynamicPageJob& job : tag_jobs) {
            artifacts.push_back(job.page_meta);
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

    bool is_safe_manifest_entry(std::string_view entry)
    {
        if (entry.empty()) {
            return false;
        }
        const auto rel = std::filesystem::path(entry).lexically_normal();
        if (rel.empty() || rel.is_absolute() || rel == ".") {
            return false;
        }
        for (const auto& part : rel) {
            if (part == "..") {
                return false;
            }
        }
        return true;
    }

    std::expected<std::size_t, std::string> prune_stale_outputs(
        const std::filesystem::path& output_dir,
        const std::unordered_set<std::string>& expected_outputs)
    {
        std::error_code ec;
        const auto manifest_path = output_dir / MANIFEST_FILENAME;
        const auto canonical_out
            = std::filesystem::weakly_canonical(output_dir, ec);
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

                if (!is_safe_manifest_entry(line)
                    || expected_outputs.contains(std::string(line))) {
                    continue;
                }

                const auto target = output_dir / std::filesystem::path(line);
                const auto st     = std::filesystem::symlink_status(target, ec);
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
            expected_outputs.begin(), expected_outputs.end());
        std::ranges::sort(sorted_outputs);

        std::string manifest_text;
        for (const std::string& entry : sorted_outputs) {
            manifest_text.append(entry);
            manifest_text.push_back('\n');
        }
        if (auto res = write_file(manifest_path, manifest_text); !res) {
            return std::unexpected(std::move(res.error()));
        }

        return pruned;
    }

} // namespace

std::expected<BuildStats, BuildError> build_site(const BuildOptions& options)
{
    std::error_code ec;
    const auto pages_dir = options.input_dir / "src" / "pages";

    if (!std::filesystem::exists(pages_dir, ec)
        || !std::filesystem::is_directory(pages_dir, ec)) {
        return std::unexpected(BuildError {
            std::format("Missing pages directory: {}\n  hint: Run 'wmake init' "
                        "to create a project, or pass '-i <dir>'.",
                pages_dir.string()),
            { } });
    }

    const auto canonical_in
        = std::filesystem::weakly_canonical(options.input_dir, ec);
    if (ec) {
        return std::unexpected(BuildError {
            "Failed to resolve input directory: " + ec.message(), { } });
    }
    const auto canonical_out
        = std::filesystem::weakly_canonical(options.output_dir, ec);
    if (ec) {
        return std::unexpected(BuildError {
            "Failed to resolve output directory: " + ec.message(), { } });
    }
    if (canonical_in == canonical_out
        || is_path_within(canonical_in, canonical_out)) {
        return std::unexpected(BuildError {
            std::format("Output directory ('{}') cannot be the same as or an "
                        "ancestor of the input directory ('{}').\n  hint: "
                        "Pass a separate '-o <dir>' (default: out).",
                options.output_dir.string(), options.input_dir.string()),
            { } });
    }
    if (is_path_within(canonical_out, canonical_in / "src")
        || is_path_within(canonical_out, canonical_in / "static")) {
        return std::unexpected(BuildError {
            std::format("Output directory ('{}') cannot be inside 'src/' or "
                        "'static/'.\n  hint: Pass a separate '-o <dir>' "
                        "(default: out).",
                options.output_dir.string()),
            { } });
    }
    if (std::filesystem::exists(canonical_out / ".git", ec)) {
        return std::unexpected(BuildError {
            std::format("Refusing to write to output directory '{}' because it "
                        "contains a '.git' repository.\n  hint: Pass a "
                        "dedicated output directory with '-o <dir>'.",
                options.output_dir.string()),
            { } });
    }

    EnvMap dotenv;
    const auto dotenv_path = options.input_dir / ".env";
    if (std::filesystem::exists(dotenv_path, ec)
        && std::filesystem::is_regular_file(dotenv_path, ec)) {
        auto raw_env = read_file(dotenv_path);
        if (!raw_env) {
            return std::unexpected(
                BuildError { std::move(raw_env.error()), { } });
        }
        dotenv = parse_dotenv(*raw_env);
    }

    EnvList hook_env;
    for (const auto& [k, v] : dotenv) {
        if (!get_env(k).has_value()) {
            hook_env.emplace_back(k, v);
        }
    }
    hook_env.emplace_back("WMAKE_INPUT", canonical_in.string());
    hook_env.emplace_back("WMAKE_OUT", canonical_out.string());
    hook_env.emplace_back(
        "WMAKE_MODE", options.mode == BUILD_SERVE ? "serve" : "build");

    auto pkg_info = run_npm_pre_phase(options, hook_env);
    if (!pkg_info) {
        return std::unexpected(BuildError { std::move(pkg_info.error()), { } });
    }

    std::filesystem::create_directories(options.output_dir, ec);
    if (ec) {
        return std::unexpected(BuildError {
            "Failed to create output directory: " + ec.message(), { } });
    }

    auto plan_res = discover_site(options.input_dir);
    if (!plan_res) {
        return std::unexpected(BuildError { std::move(plan_res.error()), { } });
    }
    SitePlan plan = std::move(*plan_res);

    if (auto valid = validate_plan(plan); !valid) {
        return std::unexpected(BuildError { std::move(valid.error()), { } });
    }

    BuildDiagnostics diag;
    std::size_t comp_count = 0;
    std::size_t each_count = 0;
    std::size_t list_count = 0;
    std::size_t tag_count  = 0;

    {
        ThreadPool pool(options.threads);

        for (CompFile& comp : plan.comp_files) {
            pool.enqueue([&comp, &diag] {
                auto content = read_file(comp.abs_path);
                if (!content) {
                    diag.record_error(std::move(content.error()));
                    return;
                }
                comp.contents = std::move(*content);
            });
        }

        enqueue_load_pages(pool, plan.pre_pages, diag, true);
        enqueue_load_pages(pool, plan.regular_pages, diag, true);
        enqueue_load_pages(pool, plan.each_templates, diag, true);
        enqueue_load_pages(pool, plan.list_templates, diag, true);
        enqueue_load_pages(pool, plan.tag_templates, diag, true);
        enqueue_load_pages(pool, plan.post_pages, diag, true);

        std::vector<MarkdownDoc> docs(plan.md_entries.size());
        for (std::size_t i = 0; i < plan.md_entries.size(); ++i) {
            pool.enqueue([i, &plan, &docs, &pages_dir, &diag] {
                auto doc = load_markdown_doc(plan.md_entries[i].abs_path,
                    pages_dir, plan.md_entries[i].route_dir);
                if (!doc) {
                    diag.record_error(std::move(doc.error()));
                    return;
                }
                docs[i] = std::move(*doc);
            });
        }

        if (auto res = wait_or_error(pool, diag); !res) {
            return std::unexpected(std::move(res.error()));
        }

        if (auto res = finalize_regular_pages(plan); !res) {
            return std::unexpected(diag.take_error(std::move(res.error())));
        }

        std::unordered_map<std::string, std::string> pager_sort_by_dir;
        auto extra_mds
            = collect_external_each_mds(plan, canonical_in, pager_sort_by_dir);
        if (!extra_mds) {
            return std::unexpected(
                diag.take_error(std::move(extra_mds.error())));
        }
        if (!extra_mds->empty()) {
            const std::size_t base_idx = docs.size();
            docs.resize(base_idx + extra_mds->size());
            for (std::size_t i = 0; i < extra_mds->size(); ++i) {
                pool.enqueue(
                    [i, base_idx, &extra_mds, &docs, &pages_dir, &diag] {
                        auto doc = load_markdown_doc((*extra_mds)[i].abs_path,
                            pages_dir, (*extra_mds)[i].route_dir);
                        if (!doc) {
                            diag.record_error(std::move(doc.error()));
                            return;
                        }
                        docs[base_idx + i] = std::move(*doc);
                    });
            }
            if (auto res = wait_or_error(pool, diag); !res) {
                return std::unexpected(std::move(res.error()));
            }
        }

        if (!options.include_drafts) {
            std::erase_if(docs, is_draft_doc);
        }

        for (const MarkdownDoc& doc : docs) {
            const std::string key = doc.out_rel.generic_string();
            if (!plan.expected_outputs.insert(key).second) {
                return std::unexpected(
                    diag.take_error("Duplicate output path: " + key));
            }
        }

        ComponentMap components;
        components.reserve(plan.comp_files.size());
        for (CompFile& comp : plan.comp_files) {
            components.emplace(std::move(comp.key), std::move(comp.contents));
        }

        std::ranges::sort(docs, [](const MarkdownDoc& a, const MarkdownDoc& b) {
            return natural_compare(
                       a.rel_path.generic_string(), b.rel_path.generic_string())
                < 0;
        });

        populate_prev_next(docs, pager_sort_by_dir);

        auto list_jobs_res = build_list_jobs(
            plan, docs, components, options.input_dir, dotenv);
        if (!list_jobs_res) {
            return std::unexpected(
                diag.take_error(std::move(list_jobs_res.error())));
        }
        const auto list_jobs = std::move(*list_jobs_res);

        auto tag_jobs_res = build_tag_jobs(plan, docs);
        if (!tag_jobs_res) {
            return std::unexpected(
                diag.take_error(std::move(tag_jobs_res.error())));
        }
        const auto tag_jobs = std::move(*tag_jobs_res);

        if (!plan.pre_pages.empty()) {
            const auto pre_sources = build_pre_sources(plan, docs);
            render_page_batch(pool, plan.pre_pages, pre_sources, components,
                options.input_dir, options.output_dir, dotenv, diag);
            if (auto res = wait_or_error(pool, diag); !res) {
                return std::unexpected(std::move(res.error()));
            }
        }

        render_page_batch(pool, plan.regular_pages, docs, components,
            options.input_dir, options.output_dir, dotenv, diag);
        render_each_pages(pool, plan, docs, components, options.input_dir,
            options.output_dir, dotenv, diag);
        render_dynamic_jobs(pool, list_jobs, docs, components,
            options.input_dir, options.output_dir, dotenv, diag);
        render_dynamic_jobs(pool, tag_jobs, docs, components, options.input_dir,
            options.output_dir, dotenv, diag);
        if (auto res = wait_or_error(pool, diag); !res) {
            return std::unexpected(std::move(res.error()));
        }

        if (!plan.post_pages.empty()) {
            const auto post_artifacts
                = build_post_artifacts(plan, docs, list_jobs, tag_jobs);
            render_page_batch(pool, plan.post_pages, post_artifacts, components,
                options.input_dir, options.output_dir, dotenv, diag);
            if (auto res = wait_or_error(pool, diag); !res) {
                return std::unexpected(std::move(res.error()));
            }
        }

        for (const StaticCopyJob& job : plan.static_jobs) {
            const auto dst = options.output_dir / job.out_rel;
            pool.enqueue([src = job.src, dst, &diag] {
                if (auto res = copy_file_overwrite(src, dst); !res) {
                    diag.record_error(std::move(res.error()));
                }
            });
        }
        if (auto res = wait_or_error(pool, diag); !res) {
            return std::unexpected(std::move(res.error()));
        }

        comp_count = components.size();
        each_count = docs.size();
        list_count = list_jobs.size();
        tag_count  = tag_jobs.size();
    }

    auto pruned
        = prune_stale_outputs(options.output_dir, plan.expected_outputs);
    if (!pruned) {
        return std::unexpected(diag.take_error(std::move(pruned.error())));
    }

    if (options.run_npm && pkg_info->has_post_script) {
        if (auto res = run_command(
                options.input_dir, { "npm", "run", "wmake:post" }, hook_env);
            !res) {
            return std::unexpected(diag.take_error(
                "wmake:post script failed: " + std::move(res.error())));
        }
    }

    BuildStats stats;
    stats.static_files  = plan.static_jobs.size();
    stats.components    = comp_count;
    stats.pre_pages     = plan.pre_pages.size();
    stats.regular_pages = plan.regular_pages.size();
    stats.each_pages    = each_count;
    stats.list_pages    = list_count;
    stats.tag_pages     = tag_count;
    stats.post_pages    = plan.post_pages.size();
    stats.pruned_files  = *pruned;
    stats.warnings      = std::move(diag.warnings);
    std::ranges::sort(stats.warnings);
    return stats;
}

} // namespace wm
