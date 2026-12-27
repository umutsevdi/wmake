#include "webmake.h"

#include <httplib.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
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
#include <unordered_map>
#include <utility>
#include <vector>

namespace wm {

namespace {

    constexpr std::string_view LIVE_RELOAD_PATH = "/__wm_reload";

    constexpr std::string_view DEV_WIDGET_SCRIPT_BODY = R"(
(function(){
  if(document.getElementById("__wm_dev_bar"))return;
  var host=document.createElement("div");
  host.id="__wm_dev_bar";
  host.style.cssText="position:fixed;bottom:12px;left:12px;z-index:2147483647;max-width:min(720px,calc(100vw - 24px));pointer-events:none;";
  var root=host.attachShadow({mode:"open"});
  var style=document.createElement("style");
  style.textContent=
    ":host{all:initial;}"+
    ".wrap{display:flex;flex-direction:column-reverse;align-items:flex-start;font-family:ui-monospace,SFMono-Regular,Menlo,monospace;font-size:12px;line-height:1.4;}"+
    ".pill{pointer-events:auto;display:inline-flex;align-items:center;gap:8px;padding:5px 12px;background:#18181b;color:#e4e4e7;border:1px solid #3f3f46;border-radius:999px;box-shadow:0 8px 24px rgba(0,0,0,.35);cursor:pointer;user-select:none;transition:border-color .15s,background .15s;}"+
    ".pill:hover{background:#27272a;border-color:#52525b;}"+
    ".dot{width:8px;height:8px;border-radius:50%;flex:none;}"+
    ".dot.ok{background:#4ade80;}"+
    ".dot.warn{background:#facc15;}"+
    ".dot.err{background:#f87171;}"+
    ".dot.off{background:#71717a;}"+
    ".name{font-weight:700;color:#fafafa;}"+
    ".ver{color:#71717a;}"+
    ".meta{color:#a1a1aa;}"+
    ".meta.err{color:#f87171;}"+
    ".meta.warn{color:#facc15;}"+
    ".panel{pointer-events:auto;margin-bottom:8px;width:min(680px,calc(100vw - 24px));max-height:55vh;overflow:auto;background:#18181b;color:#e4e4e7;border:1px solid #3f3f46;border-radius:8px;box-shadow:0 16px 48px rgba(0,0,0,.45);display:none;}"+
    ".panel.open{display:block;}"+
    ".panel.err{border-top:2px solid #f87171;}"+
    ".panel.warn{border-top:2px solid #facc15;}"+
    ".hdr{display:flex;align-items:center;justify-content:space-between;padding:8px 12px;border-bottom:1px solid #27272a;color:#a1a1aa;font-size:11px;}"+
    ".cls{background:none;border:0;color:#a1a1aa;cursor:pointer;font-size:15px;line-height:1;padding:0 4px;}"+
    ".cls:hover{color:#fff;}"+
    ".body{padding:10px 12px;}"+
    "pre{margin:0;white-space:pre-wrap;word-break:break-word;font-family:inherit;font-size:12px;line-height:1.5;}"+
    ".line-err{color:#fca5a5;}"+
    ".line-warn{color:#fde047;margin-bottom:4px;}"+
    ".line-warn:last-child{margin-bottom:0;}"+
    ".line-dim{color:#a1a1aa;}";
  var wrap=document.createElement("div");wrap.className="wrap";
  var pill=document.createElement("button");pill.className="pill";pill.type="button";
  var dot=document.createElement("span");dot.className="dot ok";
  var name=document.createElement("span");name.className="name";name.textContent="webmake";
  var ver=document.createElement("span");ver.className="ver";ver.textContent="v)" WEBMAKE_VERSION
                                                        R"(";
  var meta=document.createElement("span");meta.className="meta";
  pill.appendChild(dot);pill.appendChild(name);pill.appendChild(ver);pill.appendChild(meta);
  var panel=document.createElement("div");panel.className="panel";
  var hdr=document.createElement("div");hdr.className="hdr";
  var hdrText=document.createElement("span");
  var cls=document.createElement("button");cls.className="cls";cls.type="button";cls.textContent="\u00d7";
  hdr.appendChild(hdrText);hdr.appendChild(cls);
  var body=document.createElement("div");body.className="body";
  panel.appendChild(hdr);panel.appendChild(body);
  wrap.appendChild(pill);wrap.appendChild(panel);
  root.appendChild(style);root.appendChild(wrap);
  document.body.appendChild(host);

  var st={connected:true,error:"",warnings:[],open:false};
  function render(){
    var hasErr=!!st.error;
    var hasWarn=!hasErr&&st.warnings.length>0;
    dot.className="dot "+(!st.connected?"off":hasErr?"err":hasWarn?"warn":"ok");
    meta.className="meta"+(hasErr?" err":hasWarn?" warn":"");
    if(!st.connected){meta.textContent="disconnected";}
    else if(hasErr){meta.textContent="error";}
    else if(hasWarn){meta.textContent=st.warnings.length+" warning"+(st.warnings.length===1?"":"s");}
    else{meta.textContent="";}
    panel.className="panel"+(st.open?" open":"")+(hasErr?" err":hasWarn?" warn":"");
    hdrText.textContent=!st.connected?"disconnected":hasErr?"build error":hasWarn?"build warnings":"console";
    body.textContent="";
    if(hasErr){
      var p=document.createElement("pre");p.className="line-err";p.textContent=st.error;body.appendChild(p);
    }else if(hasWarn){
      st.warnings.forEach(function(w){var p=document.createElement("pre");p.className="line-warn";p.textContent=w;body.appendChild(p);});
    }else{
      var d=document.createElement("div");d.className="line-dim";
      d.textContent=st.connected?"connected \u2014 no errors or warnings":"disconnected \u2014 waiting for server...";
      body.appendChild(d);
    }
  }
  function applyStatus(data){
    st.error=data&&data.error?data.error:"";
    st.warnings=data&&Array.isArray(data.warnings)?data.warnings:[];
    if(st.error||st.warnings.length>0)st.open=true;
    render();
  }
  pill.onclick=function(){st.open=!st.open;render();};
  cls.onclick=function(){st.open=false;render();};
  window.addEventListener("keydown",function(e){if(e.key==="Escape"&&st.open){st.open=false;render();}});
)";

    constexpr std::array<std::string_view, 2> WATCH_DIRS = {
        "src",
        "static",
    };

    struct FileStamp {
        std::int64_t mtime_ns = 0;
        std::uintmax_t size   = 0;

        bool operator==(const FileStamp&) const = default;
    };

    using Snapshot = std::unordered_map<std::string, FileStamp>;

    constexpr bool is_ignored_editor_file(std::string_view name) noexcept
    {
        if (name.empty()) {
            return true;
        }
        if (name == ".DS_Store" || name.ends_with('~') || name.ends_with(".swp")
            || name.ends_with(".swo") || name.ends_with(".tmp")) {
            return true;
        }
        if (name.starts_with('#') && name.ends_with('#')) {
            return true;
        }
        return false;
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

    Snapshot take_site_snapshot(const std::filesystem::path& input_dir)
    {
        Snapshot snap;
        std::error_code ec;

        const auto pkg = input_dir / "package.json";
        if (std::filesystem::exists(pkg, ec)
            && std::filesystem::is_regular_file(pkg, ec)) {
            snap.emplace("package.json", stat_file(pkg));
        }

        for (const std::string_view dir_name : WATCH_DIRS) {
            const auto dir = input_dir / dir_name;
            if (!std::filesystem::exists(dir, ec)
                || !std::filesystem::is_directory(dir, ec)) {
                continue;
            }
            std::filesystem::recursive_directory_iterator it(dir,
                std::filesystem::directory_options::skip_permission_denied, ec);
            if (ec) {
                continue;
            }
            for (const auto& entry : it) {
                std::error_code item_ec;
                if (!entry.is_regular_file(item_ec) || item_ec) {
                    continue;
                }
                const std::string fname = entry.path().filename().string();
                if (is_ignored_editor_file(fname)) {
                    continue;
                }
                const auto rel = std::filesystem::relative(
                    entry.path(), input_dir, item_ec);
                if (item_ec) {
                    continue;
                }
                snap.emplace(rel.generic_string(), stat_file(entry.path()));
            }
        }

        return snap;
    }

    std::string json_escape_string(std::string_view text)
    {
        std::string out;
        out.reserve(text.size() + 2);
        out.push_back('"');
        for (const unsigned char ch : text) {
            switch (ch) {
            case '"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b"); break;
            case '\f': out.append("\\f"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            case '/': out.append("\\/"); break;
            default:
                if (ch < 0x20) {
                    out.append(std::format("\\u{:04x}", ch));
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
            }
        }
        out.push_back('"');
        return out;
    }

    std::string build_status_json(
        std::string_view error, const std::vector<std::string>& warnings)
    {
        std::string out = "{\"error\":";
        out.append(json_escape_string(error));
        out.append(",\"warnings\":[");
        for (std::size_t i = 0; i < warnings.size(); ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            out.append(json_escape_string(warnings[i]));
        }
        out.append("]}");
        return out;
    }

    std::string build_dev_script(bool live_reload, std::string_view error,
        const std::vector<std::string>& warnings)
    {
        std::string script = "\n<script>";
        script.append(DEV_WIDGET_SCRIPT_BODY);
        script.append("  applyStatus(");
        script.append(build_status_json(error, warnings));
        script.append(");\n");
        if (live_reload) {
            script.append(
                R"(  var lost=false,s=new EventSource("/__wm_reload");)"
                R"(s.onopen=function(){if(lost){location.reload();return;}st.connected=true;render();};)"
                R"(s.onerror=function(){lost=true;st.connected=false;render();};)"
                R"(s.onmessage=function(){location.reload();};)"
                R"(s.addEventListener("wm-status",function(e){try{applyStatus(JSON.parse(e.data));}catch(_){}});)"
                "\n");
        }
        script.append("})();</script>\n");
        return script;
    }

    std::string inject_dev_script(std::string html, bool live_reload,
        std::string_view error, const std::vector<std::string>& warnings)
    {
        if (!live_reload && error.empty() && warnings.empty()) {
            return html;
        }
        const std::string snippet
            = build_dev_script(live_reload, error, warnings);
        const std::size_t pos = html.rfind("</body>");
        if (pos != std::string::npos) {
            html.insert(pos, snippet);
            return html;
        }
        html.append(snippet);
        return html;
    }

    std::string build_fallback_error_page(std::string_view err,
        const std::vector<std::string>& warnings, bool live_reload)
    {
        return inject_dev_script(
            R"(<!DOCTYPE html><html lang="en"><head><meta charset="UTF-8"><title>webmake</title></head><body></body></html>)",
            live_reload, err, warnings);
    }

    std::optional<std::filesystem::path> resolve_output_file(
        const std::filesystem::path& output_dir, std::string_view req_path)
    {
        if (req_path.empty() || req_path.front() != '/') {
            return std::nullopt;
        }
        req_path.remove_prefix(1);

        const auto rel = std::filesystem::path(req_path).lexically_normal();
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

    struct ServeState {
        std::shared_mutex io_mutex;
        std::mutex sse_mutex;
        std::condition_variable sse_cv;
        std::atomic<std::uint64_t> generation { 0 };
        std::atomic<bool> stopping { false };
        std::atomic<bool> manual_rebuild { false };
        std::string last_error;
        std::vector<std::string> last_warnings;
    };

    void run_rebuild(
        const ServeOptions& options, ServeState& state, bool initial)
    {
        if (options.on_build_start) {
            options.on_build_start();
        }

        const auto t0 = std::chrono::steady_clock::now();
        std::expected<BuildStats, std::string> res;
        {
            BuildOptions build_opts   = options.build;
            build_opts.mode           = BUILD_SERVE;
            build_opts.include_drafts = true;
            std::unique_lock lock(state.io_mutex);
            res = build_site(build_opts);
            if (res) {
                state.last_error.clear();
                state.last_warnings = res->warnings;
            } else {
                state.last_error = res.error();
                state.last_warnings.clear();
            }
        }
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0)
                            .count();

        const std::uint64_t gen
            = state.generation.fetch_add(1, std::memory_order_acq_rel) + 1;

        ServeBuildReport report;
        report.build_number = gen;
        report.elapsed_ms   = ms;
        report.ok           = res.has_value();
        if (res) {
            report.stats = std::move(*res);
        } else {
            report.error = res.error();
        }

        if (!options.quiet) {
            if (!report.ok) {
                print_error(
                    std::format("build failed ({}ms): {}", ms, report.error));
            } else {
                for (const std::string& w : report.stats.warnings) {
                    print_warning(w);
                }
                print_ok(std::format(
                    "{} in {}ms ({} static, {} comps, {} pages, {} md, "
                    "{} lists, {} post)",
                    initial ? "built" : "rebuilt", ms,
                    report.stats.static_files, report.stats.components,
                    report.stats.regular_pages, report.stats.each_pages,
                    report.stats.list_pages, report.stats.post_pages));
            }
        }

        if (options.on_build_done) {
            options.on_build_done(report);
        }

        state.sse_cv.notify_all();
    }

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

    ServeState state;
    Snapshot last_snapshot = take_site_snapshot(options.build.input_dir);
    run_rebuild(options, state, true);

    httplib::Server server;

    server.Get(std::string(LIVE_RELOAD_PATH),
        [&state](const httplib::Request&, httplib::Response& res) {
            res.set_header("Cache-Control", "no-cache");
            res.set_header("Connection", "keep-alive");
            auto client_gen = std::make_shared<std::uint64_t>(
                state.generation.load(std::memory_order_acquire));

            res.set_chunked_content_provider("text/event-stream",
                [&state, client_gen](std::size_t, httplib::DataSink& sink) {
                    if (!sink.is_writable()
                        || state.stopping.load(std::memory_order_acquire)) {
                        return false;
                    }

                    std::unique_lock lock(state.sse_mutex);
                    state.sse_cv.wait_for(
                        lock, std::chrono::milliseconds(500), [&] {
                            return state.stopping.load(
                                       std::memory_order_acquire)
                                || state.generation.load(
                                       std::memory_order_acquire)
                                != *client_gen;
                        });

                    if (state.stopping.load(std::memory_order_acquire)
                        || !sink.is_writable()) {
                        return false;
                    }

                    const std::uint64_t current
                        = state.generation.load(std::memory_order_acquire);
                    if (current != *client_gen) {
                        *client_gen = current;
                        std::string err;
                        std::vector<std::string> warns;
                        {
                            std::shared_lock io_lock(state.io_mutex);
                            err   = state.last_error;
                            warns = state.last_warnings;
                        }
                        if (!err.empty()) {
                            const std::string payload
                                = "event: wm-status\ndata: "
                                + build_status_json(err, warns) + "\n\n";
                            return sink.write(payload.data(), payload.size());
                        }
                        constexpr std::string_view M = "data: reload\n\n";
                        return sink.write(M.data(), M.size());
                    }

                    constexpr std::string_view PING = ": ping\n\n";
                    return sink.write(PING.data(), PING.size());
                });
        });

    server.Get(R"(/.*)",
        [&options, &state](
            const httplib::Request& req, httplib::Response& res) {
            res.set_header("Cache-Control", "no-store");

            std::shared_lock lock(state.io_mutex);
            const auto file_path
                = resolve_output_file(options.build.output_dir, req.path);
            if (!file_path.has_value()) {
                if (!state.last_error.empty()) {
                    res.status = 500;
                    res.set_content(
                        build_fallback_error_page(state.last_error,
                            state.last_warnings, options.live_reload),
                        "text/html; charset=utf-8");
                } else {
                    res.status = 404;
                    res.set_content(
                        "404 Not Found\n", "text/plain; charset=utf-8");
                }
            } else {
                auto body = read_file(*file_path);
                if (!body) {
                    res.status = 500;
                    res.set_content(body.error(), "text/plain; charset=utf-8");
                } else {
                    res.status            = 200;
                    const std::string ext = file_path->extension().string();
                    const std::string_view mime = mime_for_ext(ext);
                    if (ext == ".html" || ext == ".htm") {
                        *body = inject_dev_script(std::move(*body),
                            options.live_reload, state.last_error,
                            state.last_warnings);
                    }
                    res.set_content(*body, std::string(mime));
                }
            }

            if (options.on_request) {
                options.on_request(
                    ServeRequestReport { req.method, req.path, res.status });
            }
        });

    int bound_port = 0;
    if (options.port == 0) {
        bound_port = server.bind_to_any_port(options.host);
        if (bound_port < 0) {
            return std::unexpected(
                "Failed to bind server on " + options.host + ":0");
        }
    } else {
        if (!server.bind_to_port(options.host, options.port)) {
            return std::unexpected("Failed to bind server on " + options.host
                + ":" + std::to_string(options.port));
        }
        bound_port = options.port;
    }

    std::mutex watch_mutex;
    std::condition_variable watch_cv;

    if (options.on_trigger_ready) {
        options.on_trigger_ready([&state, &watch_cv] {
            state.manual_rebuild.store(true, std::memory_order_release);
            watch_cv.notify_all();
        });
    }

    std::stop_callback on_stop(stop, [&] {
        state.stopping.store(true, std::memory_order_release);
        state.sse_cv.notify_all();
        watch_cv.notify_all();
        server.stop();
    });

    std::jthread watcher([&] {
        const auto interval = std::chrono::milliseconds(
            options.poll_ms > 0 ? options.poll_ms : 200);
        while (!state.stopping.load(std::memory_order_acquire)) {
            {
                std::unique_lock lock(watch_mutex);
                watch_cv.wait_for(lock, interval, [&] {
                    return state.stopping.load(std::memory_order_acquire)
                        || state.manual_rebuild.load(std::memory_order_acquire);
                });
            }
            if (state.stopping.load(std::memory_order_acquire)) {
                break;
            }

            const bool forced = state.manual_rebuild.exchange(
                false, std::memory_order_acq_rel);
            Snapshot current = take_site_snapshot(options.build.input_dir);
            if (forced || current != last_snapshot) {
                last_snapshot = std::move(current);
                run_rebuild(options, state, false);
            }
        }
    });

    if (!options.quiet) {
        print_ok(
            std::format("serving http://{}:{} (watching {}, Ctrl+C to stop)",
                options.host, bound_port, options.build.input_dir.string()));
    }

    if (options.on_listening) {
        options.on_listening(bound_port);
    }

    if (!stop.stop_requested()) {
        server.listen_after_bind();
    }

    state.stopping.store(true, std::memory_order_release);
    state.sse_cv.notify_all();
    watch_cv.notify_all();
    return { };
}

} // namespace wm
