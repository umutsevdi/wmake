#pragma once

#include "wmake.h"

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wm {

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
    StringMap<std::string> frontmatter;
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
    std::vector<PageFile> post_pages;
    std::vector<MdFileEntry> md_entries;
    StringSet dirs_with_index;
    StringSet dirs_with_list;
    StringMap<std::size_t> each_by_dir;
    StringSet expected_outputs;
};

struct DynamicPageJob {
    const PageFile* tmpl = nullptr;
    std::filesystem::path out_rel;
    MarkdownDoc page_meta;
    PaginationState pagination;
};

struct PackageInfo {
    bool has_deps        = false;
    bool has_pre_script  = false;
    bool has_post_script = false;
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

    [[nodiscard]] BuildError take_error(std::string msg)
    {
        std::ranges::sort(warnings);
        return BuildError { std::move(msg), std::move(warnings) };
    }
};

struct BuildContext {
    explicit BuildContext(const BuildOptions& opts)
        : options(opts)
        , pages_dir(opts.input_dir / "src" / "pages")
    {
    }

    const BuildOptions& options;
    std::filesystem::path pages_dir;
    std::filesystem::path canonical_in;
    std::filesystem::path canonical_out;
    std::vector<std::filesystem::path> canonical_extra_roots;

    EnvMap dotenv;
    EnvList hook_env;
    PackageInfo pkg_info;
    SitePlan plan;

    std::vector<MarkdownDoc> docs;
    ComponentMap components;
    StringMap<std::string> pager_sort_by_dir;
    std::vector<DynamicPageJob> list_jobs;
    EmittedCollector emitted;
    std::vector<MarkdownDoc> emitted_artifacts;
    BuildDiagnostics diag;

    std::size_t comp_count    = 0;
    std::size_t each_count    = 0;
    std::size_t list_count    = 0;
    std::size_t emitted_count = 0;
    std::size_t pruned_files  = 0;

    [[nodiscard]] std::expected<void, std::string> wait_stage(ThreadPool& pool);
    void enqueue_render_write(ThreadPool& pool,
        const std::string& template_source, std::filesystem::path dst,
        RenderContext ctx, std::string note = { },
        MarkdownDoc* title_target = nullptr);
    void render_page_batch(ThreadPool& pool, std::vector<PageFile>& pages,
        const std::vector<MarkdownDoc>& active_docs,
        RenderPhase phase = RENDER_MAIN);
    [[nodiscard]] std::expected<void, std::string> flush_emitted(
        bool record_for_post);
    [[nodiscard]] BuildStats into_stats();
};

template <typename S>
concept SyncStage = requires(S& stage, BuildContext& ctx) {
    { S::NAME } -> std::convertible_to<std::string_view>;
    { stage.run(ctx) } -> std::same_as<std::expected<void, std::string>>;
};

template <typename S>
concept ParallelStage
    = requires(S& stage, BuildContext& ctx, ThreadPool& pool) {
          { S::NAME } -> std::convertible_to<std::string_view>;
          {
              stage.run(ctx, pool)
          } -> std::same_as<std::expected<void, std::string>>;
      };

template <typename S>
concept PipelineStage = SyncStage<S> || ParallelStage<S>;

template <SyncStage... Stages>
[[nodiscard]] std::expected<void, BuildError> run_stages(BuildContext& ctx)
{
    std::expected<void, BuildError> status;
    auto run_one = [&]<SyncStage Stage>() -> bool {
        Stage stage;
        if (auto res = stage.run(ctx); !res) {
            status
                = std::unexpected(ctx.diag.take_error(std::move(res.error())));
            return false;
        }
        return true;
    };
    (run_one.template operator()<Stages>() && ...);
    return status;
}

template <PipelineStage... Stages>
[[nodiscard]] std::expected<void, BuildError> run_stages(
    BuildContext& ctx, ThreadPool& pool)
{
    std::expected<void, BuildError> status;
    auto run_one = [&]<PipelineStage Stage>() -> bool {
        Stage stage;
        std::expected<void, std::string> res;
        if constexpr (ParallelStage<Stage>) {
            res = stage.run(ctx, pool);
        } else {
            res = stage.run(ctx);
        }
        if (!res) {
            status
                = std::unexpected(ctx.diag.take_error(std::move(res.error())));
            return false;
        }
        return true;
    };
    (run_one.template operator()<Stages>() && ...);
    return status;
}

// Concrete build pipeline stages (implemented in src/site/stages.cpp)
struct ValidatePathsStage {
    static constexpr std::string_view NAME = "validate_paths";
    [[nodiscard]] std::expected<void, std::string> run(BuildContext& ctx);
};

struct NpmPreStage {
    static constexpr std::string_view NAME = "npm_pre";
    [[nodiscard]] std::expected<void, std::string> run(BuildContext& ctx);
};

struct DiscoverStage {
    static constexpr std::string_view NAME = "discover";
    [[nodiscard]] std::expected<void, std::string> run(BuildContext& ctx);
};

struct LoadInputsStage {
    static constexpr std::string_view NAME = "load_inputs";
    [[nodiscard]] std::expected<void, std::string> run(
        BuildContext& ctx, ThreadPool& pool);
};

struct LoadExternalDocsStage {
    static constexpr std::string_view NAME = "load_external_docs";
    [[nodiscard]] std::expected<void, std::string> run(
        BuildContext& ctx, ThreadPool& pool);
};

struct IndexContentStage {
    static constexpr std::string_view NAME = "index_content";
    [[nodiscard]] std::expected<void, std::string> run(BuildContext& ctx);
};

struct RenderPreStage {
    static constexpr std::string_view NAME = "render_pre";
    [[nodiscard]] std::expected<void, std::string> run(
        BuildContext& ctx, ThreadPool& pool);
};

struct RenderMainStage {
    static constexpr std::string_view NAME = "render_main";
    [[nodiscard]] std::expected<void, std::string> run(
        BuildContext& ctx, ThreadPool& pool);
};

struct RenderPostStage {
    static constexpr std::string_view NAME = "render_post";
    [[nodiscard]] std::expected<void, std::string> run(
        BuildContext& ctx, ThreadPool& pool);
};

struct CopyStaticStage {
    static constexpr std::string_view NAME = "copy_static";
    [[nodiscard]] std::expected<void, std::string> run(
        BuildContext& ctx, ThreadPool& pool);
};

struct PruneManifestStage {
    static constexpr std::string_view NAME = "prune_manifest";
    [[nodiscard]] std::expected<void, std::string> run(BuildContext& ctx);
};

struct NpmPostStage {
    static constexpr std::string_view NAME = "npm_post";
    [[nodiscard]] std::expected<void, std::string> run(BuildContext& ctx);
};

// Shared by serve/watcher to watch decoupled [each].html `src:` directories
[[nodiscard]] std::vector<std::filesystem::path> scan_decoupled_each_dirs(
    const std::filesystem::path& input_dir,
    const std::filesystem::path& canonical_in,
    std::span<const std::filesystem::path> extra_roots = { });

[[nodiscard]] MarkdownDoc make_file_artifact(
    const std::filesystem::path& logical_rel,
    const std::filesystem::path& out_rel);

} // namespace wm
