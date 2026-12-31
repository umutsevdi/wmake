#include "core/util.h"
#include "engine/engine_internal.h"
#include "site/pipeline.h"
#include "wmake.h"

#include <algorithm>
#include <expected>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace wm {

std::expected<void, std::string> BuildContext::wait_stage(ThreadPool& pool)
{
    pool.wait();
    if (!diag.first_error.empty()) {
        return std::unexpected(std::move(diag.first_error));
    }
    return { };
}

void BuildContext::enqueue_render_write(ThreadPool& pool,
    const std::string& template_source, std::filesystem::path dst,
    RenderContext ctx, std::string note, MarkdownDoc* title_target)
{
    pool.enqueue([&template_source, dst = std::move(dst), ctx = std::move(ctx),
                     &diag = this->diag, note = std::move(note),
                     title_target]() mutable {
        std::vector<std::string> local_warnings;
        ctx.warnings  = &local_warnings;
        auto rendered = render_html_template(template_source, ctx);
        diag.record_warnings(local_warnings, note);
        if (!rendered) {
            diag.record_error(std::move(rendered.error()) + note);
            return;
        }
        if (title_target != nullptr && ctx.escape_mode == ESCAPE_HTML) {
            const auto tit = title_target->meta.find("title");
            if (tit == title_target->meta.end() || tit->second.empty()) {
                if (auto extracted = extract_html_title(*rendered);
                    extracted.has_value()) {
                    title_target->meta.insert_or_assign(
                        "title", std::move(*extracted));
                }
            }
        }
        if (auto res = write_file(dst, *rendered); !res) {
            diag.record_error(std::move(res.error()));
        }
    });
}

void BuildContext::render_page_batch(ThreadPool& pool,
    std::vector<PageFile>& pages, const std::vector<MarkdownDoc>& active_docs,
    RenderPhase phase)
{
    for (PageFile& page : pages) {
        MarkdownDoc* active
            = page.page_meta.url.empty() ? nullptr : &page.page_meta;
        const RenderContext rctx {
            .docs        = active_docs,
            .components  = components,
            .current_dir = page.rel_dir,
            .active_doc  = active,
            .escape_mode = escape_mode_for_path(page.out_rel),
            .source_name = "src/pages/" + page.rel_path.generic_string(),
            .input_dir   = options.input_dir,
            .base_line   = page.body_line_offset,
            .dotenv      = &dotenv,
            .emitted     = &emitted,
            .phase       = phase,
            .offline     = options.offline,
            .allow_exec  = options.allow_exec,
            .exec_env    = &hook_env,
            .extra_roots = &canonical_extra_roots,
        };
        enqueue_render_write(pool, page.contents,
            options.output_dir / page.out_rel, rctx, { }, active);
    }
}

std::expected<void, std::string> BuildContext::flush_emitted(
    bool record_for_post)
{
    std::vector<EmittedFile> batch;
    {
        std::scoped_lock lock(emitted.mutex);
        batch.swap(emitted.files);
    }
    for (const EmittedFile& file : batch) {
        const std::string key = file.out_rel.generic_string();
        if (!plan.expected_outputs.insert(key).second) {
            return std::unexpected(
                std::format("Duplicate output path '{}': an emitted file "
                            "collides with another page or asset.",
                    key));
        }
        if (auto res
            = write_file(options.output_dir / file.out_rel, file.content);
            !res) {
            return std::unexpected(std::move(res.error()));
        }
        if (record_for_post) {
            emitted_artifacts.push_back(
                make_file_artifact(file.logical_rel, file.out_rel));
        }
        ++emitted_count;
    }
    return { };
}

BuildStats BuildContext::into_stats()
{
    BuildStats stats;
    stats.static_files  = plan.static_jobs.size();
    stats.components    = comp_count;
    stats.pre_pages     = plan.pre_pages.size();
    stats.regular_pages = plan.regular_pages.size();
    stats.each_pages    = each_count;
    stats.list_pages    = list_count;
    stats.emitted_pages = emitted_count;
    stats.post_pages    = plan.post_pages.size();
    stats.pruned_files  = pruned_files;
    stats.warnings      = std::move(diag.warnings);
    std::ranges::sort(stats.warnings);
    return stats;
}

std::expected<BuildStats, BuildError> build_site(const BuildOptions& options)
{
    BuildContext ctx(options);

    if (auto res
        = run_stages<ValidatePathsStage, NpmPreStage, DiscoverStage>(ctx);
        !res) {
        return std::unexpected(std::move(res.error()));
    }

    {
        ThreadPool pool(options.threads);
        if (auto res = run_stages<LoadInputsStage, LoadExternalDocsStage,
                IndexContentStage, RenderPreStage, RenderMainStage,
                RenderPostStage, CopyStaticStage>(ctx, pool);
            !res) {
            return std::unexpected(std::move(res.error()));
        }
    }

    if (auto res = run_stages<PruneManifestStage, NpmPostStage>(ctx); !res) {
        return std::unexpected(std::move(res.error()));
    }

    return ctx.into_stats();
}

} // namespace wm
