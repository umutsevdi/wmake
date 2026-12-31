#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <queue>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace wm {

struct StringHash {
    using is_transparent = void;

    [[nodiscard]] std::size_t operator()(std::string_view sv) const noexcept
    {
        return std::hash<std::string_view> { }(sv);
    }

    [[nodiscard]] std::size_t operator()(const std::string& s) const noexcept
    {
        return std::hash<std::string_view> { }(s);
    }

    [[nodiscard]] std::size_t operator()(const char* s) const noexcept
    {
        return std::hash<std::string_view> { }(s);
    }
};

template <typename V>
using StringMap
    = std::unordered_map<std::string, V, StringHash, std::equal_to<>>;
using StringSet = std::unordered_set<std::string, StringHash, std::equal_to<>>;

using ComponentMap = StringMap<std::string>;
using EnvMap       = StringMap<std::string>;
using EnvList      = std::vector<std::pair<std::string, std::string>>;
using HttpHeaders  = std::vector<std::pair<std::string, std::string>>;

struct MarkdownOptions {
    bool smart_typography = false;
    bool strip_prefix     = false;
};

struct FrontmatterResult {
    StringMap<std::string> meta;
    std::string_view body;
    std::uint32_t body_line_offset = 0;
};

struct HeadingEntry {
    int level = 1;
    std::string id;
    std::string text;
};

struct MarkdownDoc {
    std::filesystem::path rel_path;
    std::filesystem::path rel_dir;
    std::filesystem::path out_rel;
    std::string filename;
    std::string slug;
    std::string url;
    StringMap<std::string> meta;
    std::string html;
    std::vector<HeadingEntry> headings;
    bool has_highlighted_code = false;
};

struct HighlightResult {
    std::string html;
    std::string lang;
};

enum EscapeMode : std::uint8_t {
    ESCAPE_NONE,
    ESCAPE_HTML,
};

enum BuildMode : std::uint8_t {
    BUILD_PROD,
    BUILD_SERVE,
};

enum RenderPhase : std::uint8_t {
    RENDER_MAIN,
    RENDER_PRE,
    RENDER_POST,
};

struct PaginationState {
    std::size_t page_index = 0;
    std::size_t per_page   = 0;
};

struct PaginationSpec {
    std::size_t per_page    = 0;
    std::size_t total_items = 0;
};

struct EmittedFile {
    std::filesystem::path logical_rel;
    std::filesystem::path out_rel;
    std::string content;
};

struct EmittedCollector {
    std::mutex mutex;
    std::vector<EmittedFile> files;

    void add(EmittedFile file)
    {
        std::scoped_lock lock(mutex);
        files.push_back(std::move(file));
    }
};

struct RenderContext {
    const std::vector<MarkdownDoc>& docs;
    const ComponentMap& components;
    std::filesystem::path current_dir;
    const MarkdownDoc* active_doc                         = nullptr;
    std::vector<std::string>* warnings                    = nullptr;
    EscapeMode escape_mode                                = ESCAPE_HTML;
    std::string source_name                               = "";
    std::filesystem::path input_dir                       = ".";
    PaginationState pagination                            = { };
    std::uint32_t base_line                               = 0;
    const EnvMap* dotenv                                  = nullptr;
    EmittedCollector* emitted                             = nullptr;
    RenderPhase phase                                     = RENDER_MAIN;
    bool offline                                          = false;
    bool allow_exec                                       = true;
    const EnvList* exec_env                               = nullptr;
    const std::vector<std::filesystem::path>* extra_roots = nullptr;
};

struct BuildOptions {
    std::filesystem::path input_dir  = ".";
    std::filesystem::path output_dir = "out";
    std::size_t threads              = 0;
    bool run_npm                     = true;
    bool include_drafts              = false;
    BuildMode mode                   = BUILD_PROD;
    bool offline                     = false;
    bool allow_exec                  = true;
    std::vector<std::filesystem::path> extra_roots;
};

struct BuildStats {
    std::size_t static_files  = 0;
    std::size_t components    = 0;
    std::size_t pre_pages     = 0;
    std::size_t regular_pages = 0;
    std::size_t each_pages    = 0;
    std::size_t list_pages    = 0;
    std::size_t emitted_pages = 0;
    std::size_t post_pages    = 0;
    std::size_t pruned_files  = 0;
    std::vector<std::string> warnings;
};

struct BuildError {
    std::string message;
    std::vector<std::string> warnings;
};

struct TemplateFileEntry {
    std::string_view rel_path;
    std::string_view content;
};

struct TemplateEntry {
    std::string_view name;
    std::span<const TemplateFileEntry> files;
};

struct InitOptions {
    std::filesystem::path target_dir = ".";
    std::string site_title           = "My Site";
    std::string base_url             = "https://example.com";
    std::string tmpl                 = "blog";
    bool run_git_init                = false;
    bool run_npm_install             = false;
    bool force                       = false;
};

struct InitResult {
    std::size_t files_created = 0;
    bool git_initialized      = false;
    bool npm_installed        = false;
};

struct ServeBuildReport {
    std::uint64_t build_number = 0;
    std::int64_t elapsed_ms    = 0;
    bool ok                    = true;
    BuildStats stats;
    std::string error;
};

struct ServeRequestReport {
    std::string method;
    std::string path;
    int status = 200;
};

struct ServeOptions {
    BuildOptions build;
    std::string host                                            = "127.0.0.1";
    std::uint16_t port                                          = 8080;
    std::size_t poll_ms                                         = 200;
    bool live_reload                                            = true;
    bool quiet                                                  = false;
    std::function<void(int)> on_listening                       = { };
    std::function<void()> on_build_start                        = { };
    std::function<void(const ServeBuildReport&)> on_build_done  = { };
    std::function<void(const ServeRequestReport&)> on_request   = { };
    std::function<void(std::function<void()>)> on_trigger_ready = { };
};

class ThreadPool {
public:
    explicit ThreadPool(std::size_t thread_count = 0);
    ~ThreadPool();

    ThreadPool(const ThreadPool&)            = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;
    ThreadPool(ThreadPool&&)                 = delete;
    ThreadPool& operator=(ThreadPool&&)      = delete;

    void enqueue(std::function<void()> task);
    void wait();

private:
    void worker_loop();

    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::condition_variable m_done_cv;
    std::queue<std::function<void()>> m_tasks;
    std::size_t m_pending = 0;
    bool m_stopping       = false;
    std::vector<std::jthread> m_workers;
};

constexpr bool glob_match(
    std::string_view pattern, std::string_view text) noexcept
{
    std::size_t p      = 0;
    std::size_t t      = 0;
    std::size_t star_p = std::string_view::npos;
    std::size_t star_t = 0;

    while (t < text.size()) {
        if (p < pattern.size()
            && (pattern[p] == '?' || pattern[p] == text[t])) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star_p = p++;
            star_t = t;
        } else if (star_p != std::string_view::npos) {
            p = star_p + 1;
            t = ++star_t;
        } else {
            return false;
        }
    }

    while (p < pattern.size() && pattern[p] == '*') {
        ++p;
    }

    return p == pattern.size();
}

constexpr bool glob_match_any(
    std::string_view patterns, std::string_view text) noexcept
{
    while (!patterns.empty()) {
        const std::size_t comma = patterns.find(',');
        std::string_view part   = comma == std::string_view::npos
            ? patterns
            : patterns.substr(0, comma);

        while (!part.empty() && (part.front() == ' ' || part.front() == '\t')) {
            part.remove_prefix(1);
        }
        while (!part.empty() && (part.back() == ' ' || part.back() == '\t')) {
            part.remove_suffix(1);
        }

        if (!part.empty() && glob_match(part, text)) {
            return true;
        }

        if (comma == std::string_view::npos) {
            break;
        }
        patterns.remove_prefix(comma + 1);
    }

    return false;
}

constexpr int natural_compare(std::string_view a, std::string_view b) noexcept
{
    auto is_digit  = [](char c) noexcept { return c >= '0' && c <= '9'; };
    std::size_t ia = 0;
    std::size_t ib = 0;

    while (ia < a.size() && ib < b.size()) {
        if (is_digit(a[ia]) && is_digit(b[ib])) {
            const std::size_t start_a = ia;
            const std::size_t start_b = ib;
            while (ia < a.size() && is_digit(a[ia])) {
                ++ia;
            }
            while (ib < b.size() && is_digit(b[ib])) {
                ++ib;
            }

            std::size_t za = start_a;
            std::size_t zb = start_b;
            while (za < ia && a[za] == '0') {
                ++za;
            }
            while (zb < ib && b[zb] == '0') {
                ++zb;
            }

            const std::size_t len_a = ia - za;
            const std::size_t len_b = ib - zb;
            if (len_a != len_b) {
                return len_a < len_b ? -1 : 1;
            }
            for (std::size_t k = 0; k < len_a; ++k) {
                if (a[za + k] != b[zb + k]) {
                    return a[za + k] < b[zb + k] ? -1 : 1;
                }
            }
        } else {
            const auto ca = static_cast<unsigned char>(a[ia]);
            const auto cb = static_cast<unsigned char>(b[ib]);
            if (ca != cb) {
                return ca < cb ? -1 : 1;
            }
            ++ia;
            ++ib;
        }
    }

    if (ia != a.size() || ib != b.size()) {
        return ia < a.size() ? 1 : -1;
    }
    if (a != b) {
        return a < b ? -1 : 1;
    }
    return 0;
}

[[nodiscard]] std::expected<std::string, std::string> read_file(
    const std::filesystem::path& path);

[[nodiscard]] std::expected<void, std::string> write_file(
    const std::filesystem::path& path, std::string_view contents);

[[nodiscard]] std::expected<void, std::string> copy_file_overwrite(
    const std::filesystem::path& src, const std::filesystem::path& dst);

[[nodiscard]] bool is_path_within(
    const std::filesystem::path& child, const std::filesystem::path& parent);

[[nodiscard]] std::optional<std::string> get_env(std::string_view key);

[[nodiscard]] bool is_interactive_tty() noexcept;

[[nodiscard]] std::string format_brand();

void print_error(std::string_view message);
void print_warning(std::string_view message);
void print_ok(std::string_view message);
void write_stdout_raw(std::string_view data);

[[nodiscard]] std::expected<std::string, std::string> run_command_capture(
    const std::filesystem::path& cwd, const std::vector<std::string>& args,
    const EnvList& env = { });

[[nodiscard]] std::expected<void, std::string> run_command(
    const std::filesystem::path& cwd, const std::vector<std::string>& args,
    const EnvList& env = { });

[[nodiscard]] std::expected<std::string, std::string> fetch_url(
    std::string_view url, const HttpHeaders& headers = { });

[[nodiscard]] std::expected<std::string, std::string> fetch_url_cached(
    std::string_view url, const std::filesystem::path& cache_dir,
    std::size_t max_age_seconds, bool offline,
    const HttpHeaders& headers = { });

[[nodiscard]] std::expected<std::string, std::string> exec_shell_cached(
    std::string_view cmd, const std::filesystem::path& cwd, const EnvList& env,
    const std::filesystem::path& cache_dir, std::size_t max_age_seconds,
    bool offline);

[[nodiscard]] std::expected<HttpHeaders, std::string> parse_http_headers(
    std::string_view raw);

[[nodiscard]] std::expected<std::string, std::string> format_date(
    std::string_view input, std::string_view fmt);

[[nodiscard]] std::string slugify(std::string_view text);

[[nodiscard]] std::vector<std::string> split_delimited(
    std::string_view raw, std::string_view sep = ",");

[[nodiscard]] std::filesystem::path clean_html_out_rel(
    const std::filesystem::path& page_rel);

[[nodiscard]] std::string clean_out_url(const std::filesystem::path& out_rel);

[[nodiscard]] FrontmatterResult parse_frontmatter(std::string_view raw);

[[nodiscard]] EnvMap parse_dotenv(std::string_view raw);

[[nodiscard]] std::expected<void, std::string> validate_route_frontmatter(
    const StringMap<std::string>& meta, std::string_view source_label);

[[nodiscard]] bool syntax_language_supported(std::string_view lang);

[[nodiscard]] std::vector<std::string_view> syntax_supported_languages();

[[nodiscard]] std::optional<HighlightResult> highlight_code_html(
    std::string_view code, std::string_view lang);

[[nodiscard]] std::string_view syntax_default_stylesheet() noexcept;

[[nodiscard]] std::string make_scope_id(std::string_view source_name);

[[nodiscard]] std::string scope_css(
    std::string_view css, std::string_view scope_id);

[[nodiscard]] std::expected<std::string, std::string> strip_typescript(
    std::string_view ts_code);

enum ScriptDiagKind : std::uint8_t {
    SCRIPT_DIAG_TS_WITHOUT_LANG,
    SCRIPT_DIAG_SYNTAX_ERROR,
};

struct ScriptDiagnostic {
    ScriptDiagKind kind = SCRIPT_DIAG_SYNTAX_ERROR;
    std::uint32_t line  = 0;
    std::uint32_t col   = 0;
    std::string message;
};

[[nodiscard]] std::optional<ScriptDiagnostic> check_script_js(
    std::string_view js_code);

[[nodiscard]] std::expected<MarkdownDoc, std::string> load_markdown_doc(
    const std::filesystem::path& abs_path,
    const std::filesystem::path& pages_root,
    const std::filesystem::path& route_dir = { },
    MarkdownOptions md_opts                = { });

[[nodiscard]] PaginationSpec inspect_pagination(
    std::string_view html, const RenderContext& ctx);

[[nodiscard]] std::expected<std::string, std::string> render_html_template(
    std::string_view html, const RenderContext& ctx);

[[nodiscard]] std::expected<BuildStats, BuildError> build_site(
    const BuildOptions& options);

[[nodiscard]] std::expected<void, std::string> serve_site(
    const ServeOptions& options, const std::stop_token& stop = { });

[[nodiscard]] std::span<const TemplateEntry> embedded_templates() noexcept;

[[nodiscard]] std::string_view embedded_skill() noexcept;

[[nodiscard]] std::expected<InitResult, std::string> init_project(
    const InitOptions& options);

} // namespace wm
