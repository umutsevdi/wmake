#include "webmake.h"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace wm {

namespace {

    struct PageFile {
        std::filesystem::path abs_path;
        std::filesystem::path rel_path;
        std::filesystem::path rel_dir;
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

    std::filesystem::path normalize_dir(const std::filesystem::path& p)
    {
        return p.empty() ? std::filesystem::path(".") : p;
    }

    std::expected<std::string, std::string> read_text_file(
        const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        if (!input) {
            return std::unexpected("Failed to open file: " + path.string());
        }
        std::ostringstream buffer;
        buffer << input.rdbuf();
        return buffer.str();
    }

    std::expected<void, std::string> write_text_file(
        const std::filesystem::path& path, std::string_view contents)
    {
        std::error_code ec;
        if (path.has_parent_path()) {
            std::filesystem::create_directories(path.parent_path(), ec);
            if (ec) {
                return std::unexpected("Failed to create directory "
                    + path.parent_path().string() + ": " + ec.message());
            }
        }

        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        if (!output) {
            return std::unexpected("Failed to write file: " + path.string());
        }

        output.write(
            contents.data(), static_cast<std::streamsize>(contents.size()));
        if (!output) {
            return std::unexpected(
                "Error while writing file: " + path.string());
        }
        return { };
    }

    std::expected<void, std::string> copy_static_file(
        const std::filesystem::path& src, const std::filesystem::path& dst)
    {
        std::error_code ec;
        if (dst.has_parent_path()) {
            std::filesystem::create_directories(dst.parent_path(), ec);
            if (ec) {
                return std::unexpected("Failed to create directory "
                    + dst.parent_path().string() + ": " + ec.message());
            }
        }

        std::filesystem::copy_file(
            src, dst, std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            return std::unexpected("Failed to copy static file " + src.string()
                + ": " + ec.message());
        }
        return { };
    }

} // namespace

std::expected<BuildStats, std::string> build_site(const BuildOptions& options)
{
    std::error_code ec;
    const auto pages_dir  = options.input_dir / "pages";
    const auto static_dir = options.input_dir / "static";
    const auto comp_dir   = options.input_dir / "comp";

    if (!std::filesystem::exists(pages_dir, ec)
        || !std::filesystem::is_directory(pages_dir, ec)) {
        return std::unexpected(
            "Missing pages directory: " + pages_dir.string());
    }

    std::filesystem::create_directories(options.output_dir, ec);
    if (ec) {
        return std::unexpected(
            "Failed to create output directory: " + ec.message());
    }

    ThreadPool pool(options.threads);
    std::mutex error_mutex;
    std::string first_error;

    auto record_error = [&](std::string msg) {
        std::scoped_lock lock(error_mutex);
        if (first_error.empty()) {
            first_error = std::move(msg);
        }
    };

    BuildStats stats;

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
            const auto dst  = options.output_dir / "static" / rel;
            const auto& src = entry.path();
            ++stats.static_files;
            pool.enqueue([src, dst, &record_error] {
                if (auto res = copy_static_file(src, dst); !res) {
                    record_error(std::move(res.error()));
                }
            });
        }
    }

    std::vector<CompFile> comp_files;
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
            comp_files.push_back(
                CompFile { entry.path(), rel.generic_string(), { } });
        }
    }

    std::vector<PageFile> regular_pages;
    std::vector<PageFile> each_templates;
    std::vector<PageFile> list_templates;
    std::vector<MdFileEntry> md_entries;

    std::unordered_set<std::string> dirs_with_index;
    std::unordered_map<std::string, std::size_t> each_by_dir;
    std::unordered_set<std::string> dirs_with_list;

    for (const auto& entry :
        std::filesystem::recursive_directory_iterator(pages_dir, ec)) {
        if (!entry.is_regular_file()) {
            continue;
        }

        const auto rel = std::filesystem::relative(entry.path(), pages_dir, ec);
        if (ec) {
            return std::unexpected(
                "Failed to resolve page path: " + entry.path().string());
        }

        const auto rel_dir         = normalize_dir(rel.parent_path());
        const std::string dir_key  = rel_dir.generic_string();
        const std::string filename = rel.filename().string();
        const auto ext             = rel.extension();

        if (ext == ".html") {
            if (filename == "[each].html") {
                each_by_dir.emplace(dir_key, each_templates.size());
                each_templates.push_back(
                    PageFile { entry.path(), rel, rel_dir, { } });
            } else if (filename == "[list].html") {
                dirs_with_list.insert(dir_key);
                list_templates.push_back(
                    PageFile { entry.path(), rel, rel_dir, { } });
            } else {
                if (filename == "index.html") {
                    dirs_with_index.insert(dir_key);
                }
                regular_pages.push_back(
                    PageFile { entry.path(), rel, rel_dir, { } });
            }
        } else if (ext == ".md") {
            md_entries.push_back(MdFileEntry { entry.path(), rel_dir });
        }
    }

    for (const std::string& dir_key : dirs_with_list) {
        if (dirs_with_index.contains(dir_key)) {
            return std::unexpected(
                "Directory contains both index.html and [list].html: "
                + dir_key);
        }
    }

    for (const MdFileEntry& md : md_entries) {
        const std::string dir_key = md.rel_dir.generic_string();
        if (!each_by_dir.contains(dir_key)) {
            return std::unexpected(
                "Markdown file has no [each].html in directory '" + dir_key
                + "': " + md.abs_path.string());
        }
    }

    std::vector<MarkdownDoc> docs(md_entries.size());

    auto enqueue_load_pages = [&](std::vector<PageFile>& pages) {
        for (PageFile& page : pages) {
            pool.enqueue([&page, &record_error] {
                auto content = read_text_file(page.abs_path);
                if (!content) {
                    record_error(std::move(content.error()));
                    return;
                }
                page.contents = std::move(*content);
            });
        }
    };

    for (CompFile& comp : comp_files) {
        pool.enqueue([&comp, &record_error] {
            auto content = read_text_file(comp.abs_path);
            if (!content) {
                record_error(std::move(content.error()));
                return;
            }
            comp.contents = std::move(*content);
        });
    }

    enqueue_load_pages(regular_pages);
    enqueue_load_pages(each_templates);
    enqueue_load_pages(list_templates);

    for (std::size_t i = 0; i < md_entries.size(); ++i) {
        pool.enqueue([i, &md_entries, &docs, &pages_dir, &record_error] {
            auto doc = load_markdown_doc(md_entries[i].abs_path, pages_dir);
            if (!doc) {
                record_error(std::move(doc.error()));
                return;
            }
            docs[i] = std::move(*doc);
        });
    }

    pool.wait();
    if (!first_error.empty()) {
        return std::unexpected(std::move(first_error));
    }

    ComponentMap components;
    components.reserve(comp_files.size());
    for (CompFile& comp : comp_files) {
        components.emplace(std::move(comp.key), std::move(comp.contents));
    }

    std::ranges::sort(docs, [](const MarkdownDoc& a, const MarkdownDoc& b) {
        return a.rel_path.generic_string() < b.rel_path.generic_string();
    });

    stats.components    = components.size();
    stats.regular_pages = regular_pages.size();
    stats.each_pages    = docs.size();
    stats.list_pages    = list_templates.size();

    for (const PageFile& page : regular_pages) {
        const auto dst = options.output_dir / page.rel_path;
        pool.enqueue([&page, &docs, &components, dst, &record_error] {
            const RenderContext ctx { docs, components, page.rel_dir, nullptr };
            auto rendered = render_html_template(page.contents, ctx);
            if (!rendered) {
                record_error(page.rel_path.generic_string() + ": "
                    + std::move(rendered.error()));
                return;
            }
            if (auto res = write_text_file(dst, *rendered); !res) {
                record_error(std::move(res.error()));
            }
        });
    }

    for (const MarkdownDoc& doc : docs) {
        const std::size_t tmpl_idx
            = each_by_dir.at(doc.rel_dir.generic_string());
        const PageFile& tmpl = each_templates[tmpl_idx];

        auto out_rel = doc.rel_path;
        out_rel.replace_extension(".html");
        const auto dst = options.output_dir / out_rel;

        pool.enqueue([&tmpl, &doc, &docs, &components, dst, &record_error] {
            const RenderContext ctx { docs, components, doc.rel_dir, &doc };
            auto rendered = render_html_template(tmpl.contents, ctx);
            if (!rendered) {
                record_error(doc.rel_path.generic_string() + ": "
                    + std::move(rendered.error()));
                return;
            }
            if (auto res = write_text_file(dst, *rendered); !res) {
                record_error(std::move(res.error()));
            }
        });
    }

    for (const PageFile& page : list_templates) {
        const auto dst = page.rel_dir == "."
            ? options.output_dir / "index.html"
            : options.output_dir / page.rel_dir / "index.html";

        pool.enqueue([&page, &docs, &components, dst, &record_error] {
            const RenderContext ctx { docs, components, page.rel_dir, nullptr };
            auto rendered = render_html_template(page.contents, ctx);
            if (!rendered) {
                record_error(page.rel_path.generic_string() + ": "
                    + std::move(rendered.error()));
                return;
            }
            if (auto res = write_text_file(dst, *rendered); !res) {
                record_error(std::move(res.error()));
            }
        });
    }

    pool.wait();
    if (!first_error.empty()) {
        return std::unexpected(std::move(first_error));
    }

    return stats;
}

} // namespace wm
