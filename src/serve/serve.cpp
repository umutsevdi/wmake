#include "serve/dev_widget.h"
#include "site/pipeline.h"
#include "wmake.h"

#include <httplib.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace wm {

namespace {

    constexpr std::string_view LIVE_RELOAD_PATH = "/__wm_reload";
    constexpr std::size_t MAX_CONSOLE_REQUESTS  = 8;

    constexpr std::array<std::string_view, 2> WATCH_DIRS = {
        "src",
        "static",
    };

    struct FileStamp {
        std::int64_t mtime_ns = 0;
        std::uintmax_t size   = 0;

        bool operator==(const FileStamp&) const = default;
    };

    using Snapshot = StringMap<FileStamp>;

    constexpr bool is_ignored_editor_file(std::string_view name) noexcept
    {
        if (name.empty()) {
            return true;
        }
        if (name == ".DS_Store" || name.ends_with('~') || name.ends_with(".swp")
            || name.ends_with(".swo") || name.ends_with(".tmp")) {
            return true;
        }
        return name.starts_with('#') && name.ends_with('#');
    }

    constexpr std::string_view mime_for_ext(std::string_view ext) noexcept
    {
        if (ext == ".html" || ext == ".htm") {
            return "text/html; charset=utf-8";
        }
        if (ext == ".css") {
            return "text/css; charset=utf-8";
        }
        if (ext == ".js" || ext == ".mjs") {
            return "application/javascript; charset=utf-8";
        }
        if (ext == ".json") {
            return "application/json; charset=utf-8";
        }
        if (ext == ".xml") {
            return "application/xml; charset=utf-8";
        }
        if (ext == ".svg") {
            return "image/svg+xml";
        }
        if (ext == ".png") {
            return "image/png";
        }
        if (ext == ".jpg" || ext == ".jpeg") {
            return "image/jpeg";
        }
        if (ext == ".gif") {
            return "image/gif";
        }
        if (ext == ".webp") {
            return "image/webp";
        }
        if (ext == ".ico") {
            return "image/x-icon";
        }
        if (ext == ".woff") {
            return "font/woff";
        }
        if (ext == ".woff2") {
            return "font/woff2";
        }
        if (ext == ".txt") {
            return "text/plain; charset=utf-8";
        }
        return "application/octet-stream";
    }

    FileStamp stat_file(const std::filesystem::path& path)
    {
        std::error_code ec;
        const auto wt         = std::filesystem::last_write_time(path, ec);
        const std::int64_t ns = ec
            ? 0
            : std::chrono::duration_cast<std::chrono::nanoseconds>(
                  wt.time_since_epoch())
                  .count();
        const auto sz         = std::filesystem::file_size(path, ec);
        return FileStamp { ns, ec ? 0 : sz };
    }

    class SiteWatcher {
    public:
        explicit SiteWatcher(std::filesystem::path input_dir,
            std::vector<std::filesystem::path> extra_roots = { })
            : m_input_dir(std::move(input_dir))
            , m_extra_roots(std::move(extra_roots))
        {
            refresh();
        }

        void refresh() { m_last = take_snapshot(); }

        [[nodiscard]] bool has_changed() const
        {
            return take_snapshot() != m_last;
        }

    private:
        void scan_dir(const std::filesystem::path& dir, Snapshot& snap) const
        {
            std::error_code ec;
            if (!std::filesystem::exists(dir, ec)
                || !std::filesystem::is_directory(dir, ec)) {
                return;
            }
            std::filesystem::recursive_directory_iterator it(dir,
                std::filesystem::directory_options::skip_permission_denied, ec);
            if (ec) {
                return;
            }
            for (const auto& entry : it) {
                std::error_code item_ec;
                if (!entry.is_regular_file(item_ec) || item_ec) {
                    continue;
                }
                if (is_ignored_editor_file(entry.path().filename().string())) {
                    continue;
                }
                const auto rel = std::filesystem::relative(
                    entry.path(), m_input_dir, item_ec);
                const std::string key = (!item_ec && !rel.empty())
                    ? rel.generic_string()
                    : entry.path().generic_string();
                snap.emplace(key, stat_file(entry.path()));
            }
        }

        [[nodiscard]] Snapshot take_snapshot() const
        {
            Snapshot snap;
            std::error_code ec;

            for (const std::string_view root_file :
                { "package.json", ".env" }) {
                const auto p = m_input_dir / root_file;
                if (std::filesystem::exists(p, ec)
                    && std::filesystem::is_regular_file(p, ec)) {
                    snap.emplace(std::string(root_file), stat_file(p));
                }
            }

            for (const std::string_view dir_name : WATCH_DIRS) {
                scan_dir(m_input_dir / dir_name, snap);
            }

            const auto canonical_in
                = std::filesystem::weakly_canonical(m_input_dir, ec);
            if (!ec) {
                std::vector<std::filesystem::path> canon_extra;
                for (const auto& r : m_extra_roots) {
                    std::error_code rec;
                    const auto resolved = r.is_absolute()
                        ? std::filesystem::weakly_canonical(r, rec)
                        : std::filesystem::weakly_canonical(
                              canonical_in / r, rec);
                    if (!rec) {
                        canon_extra.push_back(resolved);
                    }
                }
                for (const auto& extra_dir : scan_decoupled_each_dirs(
                         m_input_dir, canonical_in, canon_extra)) {
                    scan_dir(extra_dir, snap);
                }
            }
            return snap;
        }

        std::filesystem::path m_input_dir;
        std::vector<std::filesystem::path> m_extra_roots;
        Snapshot m_last;
    };

    std::optional<std::filesystem::path> resolve_output_file(
        const std::filesystem::path& output_dir, std::string_view req_path)
    {
        if (req_path.empty() || req_path.front() != '/') {
            return std::nullopt;
        }
        req_path.remove_prefix(1);

        const auto rel = std::filesystem::path(req_path).lexically_normal();
        if (rel == ".wmake-manifest") {
            return std::nullopt;
        }
        for (const auto& part : rel) {
            if (part == "..") {
                return std::nullopt;
            }
        }

        auto candidate = rel.empty() || rel == "." ? output_dir / "index.html"
                                                   : output_dir / rel;

        std::error_code ec;
        if (std::filesystem::is_directory(candidate, ec) && !ec) {
            auto index = candidate / "index.html";
            if (std::filesystem::is_regular_file(index, ec) && !ec) {
                return index;
            }
            return std::nullopt;
        }

        if (std::filesystem::is_regular_file(candidate, ec) && !ec) {
            return candidate;
        }

        if (!candidate.has_extension()) {
            const auto with_html = candidate.string() + ".html";
            if (std::filesystem::is_regular_file(with_html, ec) && !ec) {
                return std::filesystem::path(with_html);
            }
        }

        return std::nullopt;
    }

    class DevServer {
    public:
        explicit DevServer(const ServeOptions& options)
            : m_options(options)
        {
        }

        [[nodiscard]] std::expected<void, std::string> run(
            const std::stop_token& stop)
        {
            run_rebuild(true);
            SiteWatcher watcher(
                m_options.build.input_dir, m_options.build.extra_roots);

            httplib::Server server;
            register_routes(server);

            int bound_port = 0;
            if (m_options.port == 0) {
                bound_port = server.bind_to_any_port(m_options.host);
                if (bound_port < 0) {
                    return std::unexpected(
                        "Failed to bind server on " + m_options.host + ":0");
                }
            } else {
                if (!server.bind_to_port(m_options.host, m_options.port)) {
                    return std::unexpected("Failed to bind server on "
                        + m_options.host + ":"
                        + std::to_string(m_options.port));
                }
                bound_port = m_options.port;
            }

            if (m_options.on_trigger_ready) {
                m_options.on_trigger_ready([this] {
                    m_manual_rebuild.store(true, std::memory_order_release);
                    m_watch_cv.notify_all();
                });
            }

            const std::stop_callback on_stop(stop, [&] {
                m_stopping.store(true, std::memory_order_release);
                m_sse_cv.notify_all();
                m_watch_cv.notify_all();
                server.stop();
            });

            std::jthread watch_thread([&] {
                const auto interval = std::chrono::milliseconds(
                    m_options.poll_ms > 0 ? m_options.poll_ms : 200);
                while (!m_stopping.load(std::memory_order_acquire)) {
                    {
                        std::unique_lock lock(m_watch_mutex);
                        m_watch_cv.wait_for(lock, interval, [&] {
                            return m_stopping.load(std::memory_order_acquire)
                                || m_manual_rebuild.load(
                                    std::memory_order_acquire);
                        });
                    }
                    if (m_stopping.load(std::memory_order_acquire)) {
                        break;
                    }

                    const bool forced = m_manual_rebuild.exchange(
                        false, std::memory_order_acq_rel);
                    if (forced || watcher.has_changed()) {
                        run_rebuild(false);
                        watcher.refresh();
                    }
                }
            });

            if (!m_options.quiet) {
                print_ok(std::format(
                    "serving http://{}:{} (watching {}, Ctrl+C to stop)",
                    m_options.host, bound_port,
                    m_options.build.input_dir.string()));
            }

            if (m_options.on_listening) {
                m_options.on_listening(bound_port);
            }

            if (!stop.stop_requested()) {
                server.listen_after_bind();
            }

            m_stopping.store(true, std::memory_order_release);
            m_sse_cv.notify_all();
            m_watch_cv.notify_all();
            return { };
        }

    private:
        void record_request(const ServeRequestReport& req)
        {
            std::scoped_lock lock(m_req_mutex);
            m_recent_requests.push_back(req);
            while (m_recent_requests.size() > MAX_CONSOLE_REQUESTS) {
                m_recent_requests.pop_front();
            }
        }

        [[nodiscard]] DevStatus snapshot_dev_status_locked()
        {
            DevStatus st;
            st.error      = m_last_error;
            st.warnings   = m_last_warnings;
            st.elapsed_ms = m_last_elapsed_ms;
            {
                std::scoped_lock req_lock(m_req_mutex);
                st.requests.assign(
                    m_recent_requests.begin(), m_recent_requests.end());
            }
            return st;
        }

        void run_rebuild(bool initial)
        {
            if (m_options.on_build_start) {
                m_options.on_build_start();
            }

            const auto t0 = std::chrono::steady_clock::now();
            std::expected<BuildStats, BuildError> res;
            std::int64_t ms   = 0;
            std::uint64_t gen = 0;
            {
                BuildOptions build_opts   = m_options.build;
                build_opts.mode           = BUILD_SERVE;
                build_opts.include_drafts = true;
                std::unique_lock lock(m_io_mutex);
                res = build_site(build_opts);
                ms  = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - t0)
                         .count();
                gen = m_generation.fetch_add(1, std::memory_order_acq_rel) + 1;
                m_last_elapsed_ms = ms;
                if (res) {
                    m_last_error.clear();
                    m_last_warnings = res->warnings;
                } else {
                    m_last_error    = res.error().message;
                    m_last_warnings = res.error().warnings;
                }
            }

            ServeBuildReport report;
            report.build_number = gen;
            report.elapsed_ms   = ms;
            report.ok           = res.has_value();
            if (res) {
                report.stats = std::move(*res);
            } else {
                report.error          = std::move(res.error().message);
                report.stats.warnings = std::move(res.error().warnings);
            }

            if (!m_options.quiet) {
                for (const std::string& w : report.stats.warnings) {
                    print_warning(w);
                }
                if (!report.ok) {
                    print_error(std::format(
                        "build failed ({}ms): {}", ms, report.error));
                } else {
                    print_ok(std::format(
                        "{} in {}ms ({} static, {} comps, {} pages, {} md, "
                        "{} lists, {} post)",
                        initial ? "built" : "rebuilt", ms,
                        report.stats.static_files, report.stats.components,
                        report.stats.regular_pages, report.stats.each_pages,
                        report.stats.list_pages, report.stats.post_pages));
                }
            }

            if (m_options.on_build_done) {
                m_options.on_build_done(report);
            }

            m_sse_cv.notify_all();
        }

        void register_routes(httplib::Server& server)
        {
            server.Get(std::string(LIVE_RELOAD_PATH),
                [this](const httplib::Request&, httplib::Response& res) {
                    res.set_header("Cache-Control", "no-cache");
                    res.set_header("Connection", "keep-alive");
                    auto client_gen = std::make_shared<std::uint64_t>(
                        m_generation.load(std::memory_order_acquire));

                    res.set_chunked_content_provider("text/event-stream",
                        [this, client_gen](
                            std::size_t, httplib::DataSink& sink) {
                            if (!sink.is_writable()
                                || m_stopping.load(std::memory_order_acquire)) {
                                return false;
                            }

                            std::unique_lock lock(m_sse_mutex);
                            m_sse_cv.wait_for(
                                lock, std::chrono::milliseconds(500), [&] {
                                    return m_stopping.load(
                                               std::memory_order_acquire)
                                        || m_generation.load(
                                               std::memory_order_acquire)
                                        != *client_gen;
                                });

                            if (m_stopping.load(std::memory_order_acquire)
                                || !sink.is_writable()) {
                                return false;
                            }

                            const std::uint64_t current
                                = m_generation.load(std::memory_order_acquire);
                            if (current != *client_gen) {
                                *client_gen = current;
                                DevStatus status;
                                {
                                    std::shared_lock io_lock(m_io_mutex);
                                    status = snapshot_dev_status_locked();
                                }
                                if (!status.error.empty()) {
                                    const std::string payload
                                        = "event: wm-status\ndata: "
                                        + build_status_json(status) + "\n\n";
                                    return sink.write(
                                        payload.data(), payload.size());
                                }
                                constexpr std::string_view M
                                    = "data: reload\n\n";
                                return sink.write(M.data(), M.size());
                            }

                            constexpr std::string_view PING = ": ping\n\n";
                            return sink.write(PING.data(), PING.size());
                        });
                });

            server.Get(R"(/.*)",
                [this](const httplib::Request& req, httplib::Response& res) {
                    res.set_header("Cache-Control", "no-store");

                    std::shared_lock lock(m_io_mutex);
                    const auto file_path = resolve_output_file(
                        m_options.build.output_dir, req.path);
                    if (!file_path.has_value()) {
                        if (!m_last_error.empty()) {
                            res.status = 500;
                            const DevStatus status
                                = snapshot_dev_status_locked();
                            res.set_content(build_fallback_error_page(
                                                status, m_options.live_reload),
                                "text/html; charset=utf-8");
                        } else {
                            res.status            = 404;
                            const auto custom_404 = resolve_output_file(
                                m_options.build.output_dir, "/404.html");
                            if (custom_404.has_value()) {
                                if (auto body = read_file(*custom_404); body) {
                                    const DevStatus status
                                        = snapshot_dev_status_locked();
                                    *body = inject_dev_script(std::move(*body),
                                        m_options.live_reload, status);
                                    res.set_content(
                                        *body, "text/html; charset=utf-8");
                                } else {
                                    res.set_content("404 Not Found\n",
                                        "text/plain; charset=utf-8");
                                }
                            } else {
                                res.set_content("404 Not Found\n",
                                    "text/plain; charset=utf-8");
                            }
                        }
                    } else if (auto body = read_file(*file_path); !body) {
                        res.status = 500;
                        res.set_content(
                            body.error(), "text/plain; charset=utf-8");
                    } else {
                        res.status            = 200;
                        const std::string ext = file_path->extension().string();
                        const std::string_view mime = mime_for_ext(ext);
                        if (ext == ".html" || ext == ".htm") {
                            const DevStatus status
                                = snapshot_dev_status_locked();
                            *body = inject_dev_script(std::move(*body),
                                m_options.live_reload, status);
                        }
                        res.set_content(*body, std::string(mime));
                    }

                    const ServeRequestReport req_report { req.method, req.path,
                        res.status };
                    record_request(req_report);
                    if (m_options.on_request) {
                        m_options.on_request(req_report);
                    }
                });
        }

        const ServeOptions& m_options;
        std::shared_mutex m_io_mutex;
        std::mutex m_req_mutex;
        std::mutex m_sse_mutex;
        std::condition_variable m_sse_cv;
        std::mutex m_watch_mutex;
        std::condition_variable m_watch_cv;
        std::atomic<std::uint64_t> m_generation { 0 };
        std::atomic<bool> m_stopping { false };
        std::atomic<bool> m_manual_rebuild { false };
        std::string m_last_error;
        std::vector<std::string> m_last_warnings;
        std::int64_t m_last_elapsed_ms = 0;
        std::deque<ServeRequestReport> m_recent_requests;
    };

} // namespace

std::expected<void, std::string> serve_site(
    const ServeOptions& options, const std::stop_token& stop)
{
    std::error_code ec;
    const auto pages_dir = options.build.input_dir / "src" / "pages";
    if (!std::filesystem::exists(pages_dir, ec)
        || !std::filesystem::is_directory(pages_dir, ec)) {
        return std::unexpected(
            "Missing pages directory: " + pages_dir.string());
    }

    DevServer server(options);
    return server.run(stop);
}

} // namespace wm
