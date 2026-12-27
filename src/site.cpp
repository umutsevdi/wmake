#include "webmake.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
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

    constexpr std::string_view PRE_SUFFIX  = "[pre]";
    constexpr std::string_view POST_SUFFIX = "[post]";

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
    };

    struct CompFile {
        std::filesystem::path abs_path;
        std::string key;
        std::string contents;
    };

    struct MdFileEntry {
        std::filesystem::path abs_path;
        std::filesystem::path rel_dir;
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

    MarkdownDoc make_file_artifact(const std::filesystem::path& rel_path)
    {
        MarkdownDoc doc;
        doc.rel_path = rel_path;
        doc.rel_dir  = normalize_dir(rel_path.parent_path());
        doc.filename = rel_path.filename().string();
        doc.slug     = rel_path.stem().string();
        doc.url      = "/" + rel_path.generic_string();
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

    void skip_json_value(std::string_view s, std::size_t& i) noexcept
    {
        skip_json_ws(s, i);
        if (i >= s.size()) {
            return;
        }
        if (s[i] == '"') {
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
            return;
        }
        if (s[i] == '{' || s[i] == '[') {
            int depth      = 0;
            bool in_string = false;
            while (i < s.size()) {
                const char ch = s[i++];
                if (in_string) {
                    if (ch == '\\' && i < s.size()) {
                        ++i;
                    } else if (ch == '"') {
                        in_string = false;
                    }
                    continue;
                }
                if (ch == '"') {
                    in_string = true;
                } else if (ch == '{' || ch == '[') {
                    ++depth;
                } else if (ch == '}' || ch == ']') {
                    --depth;
                    if (depth == 0) {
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
                        if (key == "webmake:pre") {
                            info.has_pre_script = true;
                        } else if (key == "webmake:post") {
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
            if (auto res = run_command(options.input_dir,
                    { "npm", "run", "webmake:pre" }, hook_env);
                !res) {
                return std::unexpected(
                    "webmake:pre script failed: " + std::move(res.error()));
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
                const auto out_rel         = rel_dir == "."
                    ? std::filesystem::path(out_name)
                    : rel_dir / out_name;

                PageFile pf { entry.path(), rel, rel_dir, out_rel, { } };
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
                    plan.each_templates.push_back(
                        PageFile { entry.path(), rel, rel_dir, rel, { } });
                } else if (filename == "[list].html") {
                    plan.dirs_with_list.insert(dir_key);
                    const auto out_rel = rel_dir == "."
                        ? std::filesystem::path("index.html")
                        : rel_dir / "index.html";
                    plan.list_templates.push_back(
                        PageFile { entry.path(), rel, rel_dir, out_rel, { } });
                } else if (filename == "[tag].html") {
                    plan.tag_templates.push_back(
                        PageFile { entry.path(), rel, rel_dir, rel, { } });
                } else {
                    if (filename == "index.html") {
                        plan.dirs_with_index.insert(dir_key);
                    }
                    plan.regular_pages.push_back(
                        PageFile { entry.path(), rel, rel_dir, rel, { } });
                }
            } else if (ext == ".md") {
                plan.md_entries.push_back(
                    MdFileEntry { entry.path(), rel_dir });
            }
        }

        return plan;
    }

    std::expected<void, std::string> validate_plan(SitePlan& plan)
    {
        for (const std::string& dir_key : plan.dirs_with_list) {
            if (plan.dirs_with_index.contains(dir_key)) {
                return std::unexpected(
                    "Directory contains both index.html and [list].html: "
                    + dir_key);
            }
        }

        for (const MdFileEntry& md : plan.md_entries) {
            const std::string dir_key = md.rel_dir.generic_string();
            if (!plan.each_by_dir.contains(dir_key)) {
                return std::unexpected(
                    "Markdown file has no [each].html in directory '" + dir_key
                    + "': " + md.abs_path.string());
            }
        }

        auto register_output = [&](const std::filesystem::path& out_rel)
            -> std::expected<void, std::string> {
            const std::string key = out_rel.generic_string();
            if (!plan.expected_outputs.insert(key).second) {
                return std::unexpected("Duplicate output path: " + key);
            }
            return { };
        };

        for (const PageFile& p : plan.pre_pages) {
            if (auto res = register_output(p.out_rel); !res) {
                return res;
            }
        }
        for (const PageFile& p : plan.regular_pages) {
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
                page.contents = std::move(*content);
            });
        }
    }

    void render_page_batch(ThreadPool& pool, const std::vector<PageFile>& pages,
        const std::vector<MarkdownDoc>& docs, const ComponentMap& components,
        const std::filesystem::path& input_dir,
        const std::filesystem::path& output_dir, BuildDiagnostics& diag)
    {
        for (const PageFile& page : pages) {
            const auto dst = output_dir / page.out_rel;
            const EscapeMode mode
                = escape_mode_for_ext(page.out_rel.extension().string());
            pool.enqueue([&page, &docs, &components, &input_dir, dst, mode,
                             &diag] {
                std::vector<std::string> local_warnings;
                const RenderContext ctx { docs, components, page.rel_dir,
                    nullptr, &local_warnings, mode,
                    "src/pages/" + page.rel_path.generic_string(), input_dir };
                auto rendered = render_html_template(page.contents, ctx);
                diag.record_warnings(local_warnings);
                if (!rendered) {
                    diag.record_error(std::move(rendered.error()));
                    return;
                }
                if (auto res = write_file(dst, *rendered); !res) {
                    diag.record_error(std::move(res.error()));
                }
            });
        }
    }

    void render_each_pages(ThreadPool& pool, const SitePlan& plan,
        const std::vector<MarkdownDoc>& docs, const ComponentMap& components,
        const std::filesystem::path& input_dir,
        const std::filesystem::path& output_dir, BuildDiagnostics& diag)
    {
        for (const MarkdownDoc& doc : docs) {
            const std::size_t tmpl_idx
                = plan.each_by_dir.at(doc.rel_dir.generic_string());
            const PageFile& tmpl = plan.each_templates[tmpl_idx];

            auto out_rel = doc.rel_path;
            out_rel.replace_extension(".html");
            const auto dst = output_dir / out_rel;

            pool.enqueue([&tmpl, &doc, &docs, &components, &input_dir, dst,
                             &diag] {
                std::vector<std::string> local_warnings;
                const RenderContext ctx { docs, components, doc.rel_dir, &doc,
                    &local_warnings, ESCAPE_HTML,
                    "src/pages/" + tmpl.rel_path.generic_string(), input_dir };
                auto rendered = render_html_template(tmpl.contents, ctx);
                const std::string md_note
                    = " (src/pages/" + doc.rel_path.generic_string() + ")";
                diag.record_warnings(local_warnings, md_note);
                if (!rendered) {
                    diag.record_error(std::move(rendered.error()) + md_note);
                    return;
                }
                if (auto res = write_file(dst, *rendered); !res) {
                    diag.record_error(std::move(res.error()));
                }
            });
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
            sources.push_back(make_file_artifact(page.rel_path));
        }
        std::ranges::sort(
            sources, [](const MarkdownDoc& a, const MarkdownDoc& b) {
                return a.rel_path.generic_string()
                    < b.rel_path.generic_string();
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
            lower.push_back(static_cast<char>(std::tolower(ch)));
        }
        return lower == "true" || lower == "yes" || lower == "1";
    }

    void populate_prev_next(std::vector<MarkdownDoc>& docs)
    {
        std::unordered_map<std::string, std::vector<std::size_t>> by_dir;
        for (std::size_t i = 0; i < docs.size(); ++i) {
            by_dir[docs[i].rel_dir.generic_string()].push_back(i);
        }

        for (auto& [dir, indices] : by_dir) {
            std::ranges::sort(indices, [&](std::size_t a, std::size_t b) {
                const auto ita            = docs[a].meta.find("date");
                const auto itb            = docs[b].meta.find("date");
                const std::string_view da = ita != docs[a].meta.end()
                    ? std::string_view(ita->second)
                    : std::string_view { };
                const std::string_view db = itb != docs[b].meta.end()
                    ? std::string_view(itb->second)
                    : std::string_view { };
                if (da != db) {
                    return da < db;
                }
                return docs[a].rel_path.generic_string()
                    < docs[b].rel_path.generic_string();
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
        const ComponentMap& components, const std::filesystem::path& input_dir)
    {
        std::vector<DynamicPageJob> jobs;
        for (const PageFile& page : plan.list_templates) {
            const RenderContext inspect_ctx { docs, components, page.rel_dir,
                nullptr, nullptr, ESCAPE_HTML,
                "src/pages/" + page.rel_path.generic_string(), input_dir };
            const PaginationSpec spec
                = inspect_pagination(page.contents, inspect_ctx);

            const std::size_t total_pages = spec.per_page > 0
                ? std::max<std::size_t>(
                      1, (spec.total_items + spec.per_page - 1) / spec.per_page)
                : 1;

            const auto page_rel_for = [&](std::size_t p) {
                const std::string fname
                    = p == 0 ? "index.html" : (std::to_string(p + 1) + ".html");
                return page.rel_dir == "." ? std::filesystem::path(fname)
                                           : page.rel_dir / fname;
            };

            for (std::size_t p = 0; p < total_pages; ++p) {
                const auto out_rel = page_rel_for(p);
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
                job.page_meta  = make_file_artifact(out_rel);
                job.page_meta.meta["page_num"]   = std::to_string(p + 1);
                job.page_meta.meta["page_count"] = std::to_string(total_pages);
                if (p > 0) {
                    job.page_meta.meta["prev_page_url"]
                        = "/" + page_rel_for(p - 1).generic_string();
                }
                if (p + 1 < total_pages) {
                    job.page_meta.meta["next_page_url"]
                        = "/" + page_rel_for(p + 1).generic_string();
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

        struct TagSummary {
            std::string display;
            std::size_t count = 0;
        };
        std::unordered_map<std::string, TagSummary> tag_map;
        for (const MarkdownDoc& doc : docs) {
            const auto it = doc.meta.find("tags");
            if (it == doc.meta.end()) {
                continue;
            }
            std::unordered_set<std::string> seen_in_doc;
            for (const std::string& raw : split_tags(it->second)) {
                const std::string s = slugify(raw);
                if (s.empty() || !seen_in_doc.insert(s).second) {
                    continue;
                }
                auto& entry = tag_map[s];
                if (entry.display.empty()) {
                    entry.display = raw;
                }
                ++entry.count;
            }
        }

        std::vector<std::string> sorted_slugs;
        sorted_slugs.reserve(tag_map.size());
        for (const auto& [s, summary] : tag_map) {
            sorted_slugs.push_back(s);
        }
        std::ranges::sort(sorted_slugs);

        for (const PageFile& tmpl : plan.tag_templates) {
            for (const std::string& slug : sorted_slugs) {
                const auto& summary   = tag_map.at(slug);
                const auto out_rel    = tmpl.rel_dir == "."
                    ? std::filesystem::path(slug + ".html")
                    : tmpl.rel_dir / (slug + ".html");
                const std::string key = out_rel.generic_string();
                if (!plan.expected_outputs.insert(key).second) {
                    return std::unexpected("Duplicate output path: " + key);
                }

                DynamicPageJob job;
                job.tmpl                        = &tmpl;
                job.out_rel                     = out_rel;
                job.tag_filter                  = slug;
                job.page_meta                   = make_file_artifact(out_rel);
                job.page_meta.meta["tag"]       = summary.display;
                job.page_meta.meta["tag_count"] = std::to_string(summary.count);
                jobs.push_back(std::move(job));
            }
        }
        return jobs;
    }

    void render_dynamic_jobs(ThreadPool& pool,
        const std::vector<DynamicPageJob>& jobs,
        const std::vector<MarkdownDoc>& docs, const ComponentMap& components,
        const std::filesystem::path& input_dir,
        const std::filesystem::path& output_dir, BuildDiagnostics& diag)
    {
        for (const DynamicPageJob& job : jobs) {
            const auto dst = output_dir / job.out_rel;
            pool.enqueue([&job, &docs, &components, &input_dir, dst, &diag] {
                std::vector<std::string> local_warnings;
                const RenderContext ctx { docs, components, job.tmpl->rel_dir,
                    &job.page_meta, &local_warnings, ESCAPE_HTML,
                    "src/pages/" + job.tmpl->rel_path.generic_string(),
                    input_dir, job.pagination, job.tag_filter };
                auto rendered = render_html_template(job.tmpl->contents, ctx);
                diag.record_warnings(local_warnings);
                if (!rendered) {
                    diag.record_error(std::move(rendered.error()));
                    return;
                }
                if (auto res = write_file(dst, *rendered); !res) {
                    diag.record_error(std::move(res.error()));
                }
            });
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
            out_doc.rel_path.replace_extension(".html");
            out_doc.filename = out_doc.rel_path.filename().string();
            artifacts.push_back(std::move(out_doc));
        }
        for (const PageFile& page : plan.regular_pages) {
            artifacts.push_back(make_file_artifact(page.out_rel));
        }
        for (const DynamicPageJob& job : list_jobs) {
            artifacts.push_back(job.page_meta);
        }
        for (const DynamicPageJob& job : tag_jobs) {
            artifacts.push_back(job.page_meta);
        }
        for (const PageFile& page : plan.pre_pages) {
            artifacts.push_back(make_file_artifact(page.out_rel));
        }
        for (const StaticCopyJob& job : plan.static_jobs) {
            artifacts.push_back(make_file_artifact(job.out_rel));
        }

        std::ranges::sort(
            artifacts, [](const MarkdownDoc& a, const MarkdownDoc& b) {
                return a.rel_path.generic_string()
                    < b.rel_path.generic_string();
            });
        return artifacts;
    }

    std::expected<std::size_t, std::string> prune_stale_outputs(
        const std::filesystem::path& output_dir,
        const std::unordered_set<std::string>& expected_outputs)
    {
        std::error_code ec;
        std::vector<std::filesystem::path> stale_files;
        std::vector<std::filesystem::path> dirs;

        for (const auto& entry :
            std::filesystem::recursive_directory_iterator(output_dir, ec)) {
            if (ec) {
                return std::unexpected(
                    "Failed scanning output directory for cleanup: "
                    + ec.message());
            }
            if (entry.is_directory()) {
                dirs.push_back(entry.path());
                continue;
            }
            if (!entry.is_regular_file()) {
                continue;
            }
            const auto rel
                = std::filesystem::relative(entry.path(), output_dir, ec);
            if (!ec && !expected_outputs.contains(rel.generic_string())) {
                stale_files.push_back(entry.path());
            }
        }

        std::size_t pruned = 0;
        for (const auto& file : stale_files) {
            std::filesystem::remove(file, ec);
            if (ec) {
                return std::unexpected("Failed to remove stale file "
                    + file.string() + ": " + ec.message());
            }
            ++pruned;
        }

        std::ranges::sort(dirs,
            [](const std::filesystem::path& a, const std::filesystem::path& b) {
                return a.native().size() > b.native().size();
            });

        for (const auto& dir : dirs) {
            if (std::filesystem::is_empty(dir, ec) && !ec) {
                std::filesystem::remove(dir, ec);
            }
        }

        return pruned;
    }

} // namespace

std::expected<BuildStats, std::string> build_site(const BuildOptions& options)
{
    std::error_code ec;
    const auto pages_dir = options.input_dir / "src" / "pages";

    if (!std::filesystem::exists(pages_dir, ec)
        || !std::filesystem::is_directory(pages_dir, ec)) {
        return std::unexpected(
            "Missing pages directory: " + pages_dir.string());
    }

    const auto canonical_in
        = std::filesystem::weakly_canonical(options.input_dir, ec);
    const auto canonical_out
        = std::filesystem::weakly_canonical(options.output_dir, ec);
    if (!ec && canonical_in == canonical_out) {
        return std::unexpected(
            "Output directory cannot be the same as input directory");
    }

    const EnvList hook_env = {
        { "WEBMAKE_INPUT", canonical_in.string() },
        { "WEBMAKE_OUT", canonical_out.string() },
        { "WEBMAKE_MODE", options.mode == BUILD_SERVE ? "serve" : "build" },
    };

    auto pkg_info = run_npm_pre_phase(options, hook_env);
    if (!pkg_info) {
        return std::unexpected(std::move(pkg_info.error()));
    }

    std::filesystem::create_directories(options.output_dir, ec);
    if (ec) {
        return std::unexpected(
            "Failed to create output directory: " + ec.message());
    }

    auto plan_res = discover_site(options.input_dir);
    if (!plan_res) {
        return std::unexpected(std::move(plan_res.error()));
    }
    SitePlan plan = std::move(*plan_res);

    if (auto valid = validate_plan(plan); !valid) {
        return std::unexpected(std::move(valid.error()));
    }

    ThreadPool pool(options.threads);
    BuildDiagnostics diag;

    for (const StaticCopyJob& job : plan.static_jobs) {
        const auto dst = options.output_dir / job.out_rel;
        pool.enqueue([src = job.src, dst, &diag] {
            if (auto res = copy_file_overwrite(src, dst); !res) {
                diag.record_error(std::move(res.error()));
            }
        });
    }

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

    enqueue_load_pages(pool, plan.pre_pages, diag);
    enqueue_load_pages(pool, plan.regular_pages, diag);
    enqueue_load_pages(pool, plan.each_templates, diag);
    enqueue_load_pages(pool, plan.list_templates, diag);
    enqueue_load_pages(pool, plan.tag_templates, diag);
    enqueue_load_pages(pool, plan.post_pages, diag);

    std::vector<MarkdownDoc> docs(plan.md_entries.size());
    for (std::size_t i = 0; i < plan.md_entries.size(); ++i) {
        pool.enqueue([i, &plan, &docs, &pages_dir, &diag] {
            auto doc
                = load_markdown_doc(plan.md_entries[i].abs_path, pages_dir);
            if (!doc) {
                diag.record_error(std::move(doc.error()));
                return;
            }
            docs[i] = std::move(*doc);
        });
    }

    pool.wait();
    if (!diag.first_error.empty()) {
        return std::unexpected(std::move(diag.first_error));
    }

    if (!options.include_drafts) {
        std::erase_if(docs, is_draft_doc);
    }

    for (const MarkdownDoc& doc : docs) {
        auto out_rel = doc.rel_path;
        out_rel.replace_extension(".html");
        const std::string key = out_rel.generic_string();
        if (!plan.expected_outputs.insert(key).second) {
            return std::unexpected("Duplicate output path: " + key);
        }
    }

    ComponentMap components;
    components.reserve(plan.comp_files.size());
    for (CompFile& comp : plan.comp_files) {
        components.emplace(std::move(comp.key), std::move(comp.contents));
    }

    std::ranges::sort(docs, [](const MarkdownDoc& a, const MarkdownDoc& b) {
        return a.rel_path.generic_string() < b.rel_path.generic_string();
    });

    populate_prev_next(docs);

    auto list_jobs_res
        = build_list_jobs(plan, docs, components, options.input_dir);
    if (!list_jobs_res) {
        return std::unexpected(std::move(list_jobs_res.error()));
    }
    const auto list_jobs = std::move(*list_jobs_res);

    auto tag_jobs_res = build_tag_jobs(plan, docs);
    if (!tag_jobs_res) {
        return std::unexpected(std::move(tag_jobs_res.error()));
    }
    const auto tag_jobs = std::move(*tag_jobs_res);

    if (!plan.pre_pages.empty()) {
        const auto pre_sources = build_pre_sources(plan, docs);
        render_page_batch(pool, plan.pre_pages, pre_sources, components,
            options.input_dir, options.output_dir, diag);
        pool.wait();
        if (!diag.first_error.empty()) {
            return std::unexpected(std::move(diag.first_error));
        }
    }

    render_page_batch(pool, plan.regular_pages, docs, components,
        options.input_dir, options.output_dir, diag);
    render_each_pages(pool, plan, docs, components, options.input_dir,
        options.output_dir, diag);
    render_dynamic_jobs(pool, list_jobs, docs, components, options.input_dir,
        options.output_dir, diag);
    render_dynamic_jobs(pool, tag_jobs, docs, components, options.input_dir,
        options.output_dir, diag);
    pool.wait();
    if (!diag.first_error.empty()) {
        return std::unexpected(std::move(diag.first_error));
    }

    if (!plan.post_pages.empty()) {
        const auto post_artifacts
            = build_post_artifacts(plan, docs, list_jobs, tag_jobs);
        render_page_batch(pool, plan.post_pages, post_artifacts, components,
            options.input_dir, options.output_dir, diag);
        pool.wait();
        if (!diag.first_error.empty()) {
            return std::unexpected(std::move(diag.first_error));
        }
    }

    auto pruned
        = prune_stale_outputs(options.output_dir, plan.expected_outputs);
    if (!pruned) {
        return std::unexpected(std::move(pruned.error()));
    }

    if (options.run_npm && pkg_info->has_post_script) {
        if (auto res = run_command(
                options.input_dir, { "npm", "run", "webmake:post" }, hook_env);
            !res) {
            return std::unexpected(
                "webmake:post script failed: " + std::move(res.error()));
        }
    }

    BuildStats stats;
    stats.static_files  = plan.static_jobs.size();
    stats.components    = components.size();
    stats.pre_pages     = plan.pre_pages.size();
    stats.regular_pages = plan.regular_pages.size();
    stats.each_pages    = docs.size();
    stats.list_pages    = list_jobs.size();
    stats.tag_pages     = tag_jobs.size();
    stats.post_pages    = plan.post_pages.size();
    stats.pruned_files  = *pruned;
    stats.warnings      = std::move(diag.warnings);
    std::ranges::sort(stats.warnings);
    return stats;
}

} // namespace wm
