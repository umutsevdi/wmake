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
#include <unordered_map>
#include <utility>
#include <vector>

namespace wm {

namespace {

    constexpr std::string_view LIVE_RELOAD_PATH = "/__wm_reload";
    constexpr std::size_t MAX_CONSOLE_REQUESTS  = 8;

    constexpr std::string_view DEV_WIDGET_SCRIPT_BODY = R"WM(
(function(){
  if(document.getElementById("__wm_dev_bar"))return;
  var host=document.createElement("div");
  host.id="__wm_dev_bar";
  host.style.cssText="position:fixed;bottom:14px;left:14px;z-index:2147483647;max-width:min(860px,calc(100vw - 28px));pointer-events:none;";
  var root=host.attachShadow({mode:"open"});
  var style=document.createElement("style");
  style.textContent=
    ":host{all:initial;color-scheme:dark;}"+
    "*{box-sizing:border-box;}"+
    ".box{pointer-events:auto;display:inline-flex;flex-direction:column;background:rgba(16,16,20,.96);backdrop-filter:blur(12px);color:#e4e4e7;border:1px solid #2e2e36;border-radius:20px;box-shadow:0 10px 30px rgba(0,0,0,.42);font-family:ui-monospace,'JetBrains Mono',SFMono-Regular,Menlo,Consolas,monospace;font-size:14px;line-height:1.5;-webkit-font-smoothing:antialiased;overflow:hidden;transition:border-color .15s,border-radius .15s;}"+
    ".box.open{display:flex;width:fit-content;min-width:min(360px,calc(100vw - 28px));max-width:min(860px,calc(100vw - 28px));border-radius:10px;box-shadow:0 20px 56px rgba(0,0,0,.58);}"+
    ".box.err{border-color:rgba(248,113,113,.45);}"+
    ".box.warn{border-color:rgba(250,204,21,.4);}"+
    ".drawer{display:none;max-height:min(60vh,480px);overflow-y:auto;overflow-x:hidden;scrollbar-width:thin;scrollbar-color:#32323a transparent;padding:14px 16px;flex-direction:column;gap:14px;border-bottom:1px solid #24242b;}"+
    ".drawer>div{min-width:0;}"+
    ".box.open .drawer{display:flex;animation:wmIn .12s ease-out;}"+
    "@keyframes wmIn{from{opacity:0;transform:translateY(4px);}to{opacity:1;transform:translateY(0);}}"+
    ".drawer::-webkit-scrollbar,.err-code::-webkit-scrollbar{width:5px;height:5px;}"+
    ".drawer::-webkit-scrollbar-track,.err-code::-webkit-scrollbar-track{background:transparent;}"+
    ".drawer::-webkit-scrollbar-thumb,.err-code::-webkit-scrollbar-thumb{background:#32323a;border-radius:3px;}"+
    ".bar{display:flex;align-items:center;justify-content:space-between;gap:12px;width:100%;padding:8px 15px;background:none;border:0;color:inherit;font:inherit;cursor:pointer;user-select:none;text-align:left;transition:background .12s;}"+
    ".bar:hover{background:rgba(255,255,255,.04);}"+
    ".bar-l{display:flex;align-items:center;gap:9px;min-width:0;}"+
    ".dot{width:9px;height:9px;border-radius:50%;flex:none;}"+
    ".dot.ok{background:#4ade80;box-shadow:0 0 8px rgba(74,222,128,.45);}"+
    ".dot.warn{background:#facc15;box-shadow:0 0 8px rgba(250,204,21,.45);}"+
    ".dot.err{background:#f87171;box-shadow:0 0 8px rgba(248,113,113,.5);}"+
    ".dot.off{background:#71717a;}"+
    ".name{color:#a1a1aa;font-weight:300;letter-spacing:-0.03em;}"+
    ".name b{color:#fafafa;font-weight:800;}"+
    ".name u{text-decoration:none;border-bottom:1.5px solid #2dd4bf;padding-bottom:1px;}"+
    ".ver{color:#71717a;font-size:13px;}"+
    ".meta{color:#a1a1aa;font-size:13px;}"+
    ".meta.err{color:#f87171;}"+
    ".meta.warn{color:#facc15;}"+
    ".bar-r{display:none;color:#71717a;font-size:17px;line-height:1;padding:0 2px;}"+
    ".box.open .bar-r{display:inline;}"+
    ".bar:hover .bar-r{color:#e4e4e7;}"+
    ".sec-t{font-size:12px;font-weight:600;color:#71717a;margin-bottom:6px;display:flex;align-items:center;justify-content:space-between;}"+
    ".cp{background:none;color:#a1a1aa;border:1px solid #32323a;border-radius:4px;padding:2px 8px;font:inherit;font-size:11.5px;cursor:pointer;}"+
    ".cp:hover{background:#27272a;color:#fff;}"+
    ".diag-list{display:grid;grid-template-columns:auto 1fr;column-gap:14px;row-gap:5px;padding-left:10px;align-items:baseline;font-size:13px;line-height:1.5;}"+
    ".diag-list.warn{border-left:2px solid #facc15;}"+
    ".err-box{border-left:2px solid #f87171;padding-left:11px;display:flex;flex-direction:column;gap:6px;min-width:0;font-size:13px;line-height:1.5;}"+
    ".err-loc{color:#fda4af;font-size:12px;}"+
    ".err-msg{color:#fecaca;margin:0;white-space:pre-wrap;word-break:break-word;font-family:inherit;}"+
    ".err-code{margin:0;padding:6px 9px;border-radius:6px;background:rgba(255,255,255,.04);overflow-x:auto;scrollbar-width:thin;scrollbar-color:#32323a transparent;font-family:inherit;font-size:12.5px;line-height:1.45;color:#a1a1aa;}"+
    ".err-code .hl{color:#fca5a5;font-weight:600;}"+
    ".err-hint{color:#5eead4;font-size:12.5px;}"+
    ".loc{color:#a1a1aa;white-space:nowrap;}"+
    ".diag-list.warn .loc{color:#fde68a;}"+
    ".msg{margin:0;white-space:pre-wrap;word-break:break-word;font-family:inherit;font-size:inherit;line-height:inherit;min-width:0;}"+
    ".msg.full{grid-column:1 / -1;}"+
    ".diag-list.warn .msg{color:#fef08a;}"+
    ".reqs{display:flex;flex-direction:column;gap:3px;}"+
    ".req{display:flex;align-items:center;gap:10px;padding:2px 0;font-size:13px;}"+
    ".st{min-width:30px;font-weight:700;}"+
    ".st.s2{color:#4ade80;}"+
    ".st.s4{color:#facc15;}"+
    ".st.s5{color:#f87171;}"+
    ".mth{color:#71717a;min-width:32px;}"+
    ".pth{color:#d4d4d8;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;}"+
    ".empty{color:#71717a;font-size:13px;}";

  function splitDiag(msg){
    var m=/^([^\s:][^:\n]*:\d+:\d+):\s*([\s\S]*)$/.exec(msg);
    return m?{loc:m[1],text:m[2]}:{loc:"",text:msg};
  }
  function renderError(raw){
    var lines=raw.split("\n");
    var head=splitDiag(lines[0]||"");
    var codeLines=[],hint="";
    for(var i=1;i<lines.length;i++){
      if(lines[i].indexOf("  hint:")===0){hint=lines[i].trim();}
      else{codeLines.push(lines[i]);}
    }
    var b=document.createElement("div");b.className="err-box";
    if(head.loc){var l=document.createElement("div");l.className="err-loc";l.textContent=head.loc;b.appendChild(l);}
    var m=document.createElement("pre");m.className="err-msg";m.textContent=head.text;b.appendChild(m);
    if(codeLines.length>0){
      var pre=document.createElement("pre");pre.className="err-code";
      codeLines.forEach(function(ln,idx){
        if(idx>0)pre.appendChild(document.createTextNode("\n"));
        if(ln.indexOf("> ")===0||/^\s+\|\s+\^+$/.test(ln)){
          var sp=document.createElement("span");sp.className="hl";sp.textContent=ln;pre.appendChild(sp);
        }else{pre.appendChild(document.createTextNode(ln));}
      });
      b.appendChild(pre);
    }
    if(hint){var h=document.createElement("div");h.className="err-hint";h.textContent=hint;b.appendChild(h);}
    return b;
  }

  var box=document.createElement("div");box.className="box";
  var drawer=document.createElement("div");drawer.className="drawer";
  var bar=document.createElement("button");bar.className="bar";bar.type="button";
  var barL=document.createElement("span");barL.className="bar-l";
  var dot=document.createElement("span");dot.className="dot ok";
  var name=document.createElement("span");name.className="name";
  var nu=document.createElement("u");nu.textContent="w";
  var nm=document.createElement("b");nm.textContent="M";nu.appendChild(nm);
  var nr=document.createElement("b");nr.textContent="ake";
  name.appendChild(nu);name.appendChild(nr);
  var ver=document.createElement("span");ver.className="ver";ver.textContent="v)WM" WMAKE_VERSION
                                                        R"WM(";
  var meta=document.createElement("span");meta.className="meta";
  barL.appendChild(dot);barL.appendChild(name);barL.appendChild(ver);barL.appendChild(meta);
  var barR=document.createElement("span");barR.className="bar-r";barR.textContent="\u00d7";
  bar.appendChild(barL);bar.appendChild(barR);

  box.appendChild(drawer);box.appendChild(bar);
  root.appendChild(style);root.appendChild(box);
  document.body.appendChild(host);

  var st={connected:true,error:"",warnings:[],ms:0,requests:[],open:false};
  function render(){
    var hasErr=!!st.error;
    var hasWarn=st.warnings.length>0;
    var clsState=!st.connected?"off":hasErr?"err":hasWarn?"warn":"ok";
    dot.className="dot "+clsState;
    meta.className="meta"+(hasErr?" err":hasWarn?" warn":"");
    if(!st.connected){meta.textContent="offline";}
    else if(hasErr){meta.textContent="error"+(st.ms?" \u00b7 "+st.ms+"ms":"");}
    else if(hasWarn){meta.textContent=st.warnings.length+" warning"+(st.warnings.length===1?"":"s")+(st.ms?" \u00b7 "+st.ms+"ms":"");}
    else{meta.textContent=st.ms?st.ms+"ms":"";}
    box.className="box"+(st.open?" open":"")+(hasErr?" err":hasWarn?" warn":"");

    drawer.textContent="";
    if(hasErr){
      var s=document.createElement("div");
      var t=document.createElement("div");t.className="sec-t";
      var lb=document.createElement("span");lb.textContent="Error";
      var cp=document.createElement("button");cp.className="cp";cp.type="button";cp.textContent="Copy";
      cp.onclick=function(e){
        e.stopPropagation();
        if(navigator.clipboard){navigator.clipboard.writeText(st.error).then(function(){cp.textContent="Copied";setTimeout(function(){cp.textContent="Copy";},1200);});}
      };
      t.appendChild(lb);t.appendChild(cp);s.appendChild(t);
      s.appendChild(renderError(st.error));
      drawer.appendChild(s);
    }
    if(hasWarn){
      var sw=document.createElement("div");
      var tw=document.createElement("div");tw.className="sec-t";
      var lbw=document.createElement("span");lbw.textContent="Warnings ("+st.warnings.length+")";
      tw.appendChild(lbw);sw.appendChild(tw);
      var dlw=document.createElement("div");dlw.className="diag-list warn";
      st.warnings.forEach(function(w){
        var d=splitDiag(w);
        if(d.loc){var l=document.createElement("span");l.className="loc";l.textContent=d.loc;dlw.appendChild(l);}
        var p=document.createElement("pre");p.className="msg"+(d.loc?"":" full");p.textContent=d.text;dlw.appendChild(p);
      });
      sw.appendChild(dlw);drawer.appendChild(sw);
    }

    if(st.requests&&st.requests.length>0){
      var sr=document.createElement("div");
      var tr=document.createElement("div");tr.className="sec-t";
      var lbr=document.createElement("span");lbr.textContent="Requests";
      tr.appendChild(lbr);sr.appendChild(tr);
      var list=document.createElement("div");list.className="reqs";
      st.requests.forEach(function(r){
        var row=document.createElement("div");row.className="req";
        var code=document.createElement("span");
        code.className="st "+(r.status>=500?"s5":r.status>=400?"s4":"s2");
        code.textContent=String(r.status);
        var mth=document.createElement("span");mth.className="mth";mth.textContent=r.method;
        var pth=document.createElement("span");pth.className="pth";pth.textContent=r.path;
        row.appendChild(code);row.appendChild(mth);row.appendChild(pth);
        list.appendChild(row);
      });
      sr.appendChild(list);drawer.appendChild(sr);
    }else if(!hasErr&&!hasWarn){
      var em=document.createElement("div");em.className="empty";
      em.textContent=st.connected?"No errors or warnings":"Waiting for dev server...";
      drawer.appendChild(em);
    }
  }
  function applyStatus(data){
    st.error=data&&data.error?data.error:"";
    st.warnings=data&&Array.isArray(data.warnings)?data.warnings:[];
    st.ms=data&&typeof data.ms==="number"?data.ms:st.ms;
    st.requests=data&&Array.isArray(data.requests)?data.requests:st.requests;
    if(st.error||st.warnings.length>0)st.open=true;
    render();
  }
  bar.onclick=function(){st.open=!st.open;render();};
  window.addEventListener("keydown",function(e){if(e.key==="Escape"&&st.open){st.open=false;render();}});
)WM";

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

    void scan_watch_dir(const std::filesystem::path& input_dir,
        const std::filesystem::path& dir, Snapshot& snap)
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
            const std::string fname = entry.path().filename().string();
            if (is_ignored_editor_file(fname)) {
                continue;
            }
            const auto rel
                = std::filesystem::relative(entry.path(), input_dir, item_ec);
            if (item_ec) {
                continue;
            }
            snap.emplace(rel.generic_string(), stat_file(entry.path()));
        }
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

        const auto dotenv = input_dir / ".env";
        if (std::filesystem::exists(dotenv, ec)
            && std::filesystem::is_regular_file(dotenv, ec)) {
            snap.emplace(".env", stat_file(dotenv));
        }

        for (const std::string_view dir_name : WATCH_DIRS) {
            scan_watch_dir(input_dir, input_dir / dir_name, snap);
        }

        const auto canonical_in
            = std::filesystem::weakly_canonical(input_dir, ec);
        const auto pages_dir = input_dir / "src" / "pages";
        if (!ec && std::filesystem::exists(pages_dir, ec)
            && std::filesystem::is_directory(pages_dir, ec)) {
            std::filesystem::recursive_directory_iterator pit(pages_dir,
                std::filesystem::directory_options::skip_permission_denied, ec);
            if (!ec) {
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
                    std::string_view rel(sit->second);
                    while (!rel.empty()
                        && (rel.front() == '/' || rel.front() == '\\')) {
                        rel.remove_prefix(1);
                    }
                    const auto rel_path
                        = std::filesystem::path(rel).lexically_normal();
                    const auto candidate = std::filesystem::weakly_canonical(
                        canonical_in / rel_path, item_ec);
                    if (!item_ec && is_path_within(candidate, canonical_in)) {
                        scan_watch_dir(input_dir, candidate, snap);
                    }
                }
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

    struct DevStatus {
        std::string error;
        std::vector<std::string> warnings;
        std::int64_t elapsed_ms = 0;
        std::vector<ServeRequestReport> requests;
    };

    std::string build_status_json(const DevStatus& st)
    {
        std::string out = "{\"error\":";
        out.append(json_escape_string(st.error));
        out.append(",\"warnings\":[");
        for (std::size_t i = 0; i < st.warnings.size(); ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            out.append(json_escape_string(st.warnings[i]));
        }
        out.append(std::format(R"(],"ms":{},"requests":[)", st.elapsed_ms));
        for (std::size_t i = 0; i < st.requests.size(); ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            out.append(
                std::format("{{\"status\":{},\"method\":{},\"path\":{}}}",
                    st.requests[i].status,
                    json_escape_string(st.requests[i].method),
                    json_escape_string(st.requests[i].path)));
        }
        out.append("]}");
        return out;
    }

    std::string build_dev_script(bool live_reload, const DevStatus& status)
    {
        std::string script = "\n<script>";
        script.append(DEV_WIDGET_SCRIPT_BODY);
        script.append("  applyStatus(");
        script.append(build_status_json(status));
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

    std::string inject_dev_script(
        std::string html, bool live_reload, const DevStatus& status)
    {
        if (!live_reload && status.error.empty() && status.warnings.empty()) {
            return html;
        }
        const std::string snippet = build_dev_script(live_reload, status);
        const std::size_t pos     = html.rfind("</body>");
        if (pos != std::string::npos) {
            html.insert(pos, snippet);
            return html;
        }
        html.append(snippet);
        return html;
    }

    std::string build_fallback_error_page(
        const DevStatus& status, bool live_reload)
    {
        return inject_dev_script(
            R"(<!DOCTYPE html><html lang="en"><head><meta charset="UTF-8"><title>wmake</title></head><body></body></html>)",
            live_reload, status);
    }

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

    struct ServeState {
        std::shared_mutex io_mutex;
        std::mutex req_mutex;
        std::mutex sse_mutex;
        std::condition_variable sse_cv;
        std::atomic<std::uint64_t> generation { 0 };
        std::atomic<bool> stopping { false };
        std::atomic<bool> manual_rebuild { false };
        std::string last_error;
        std::vector<std::string> last_warnings;
        std::int64_t last_elapsed_ms = 0;
        std::deque<ServeRequestReport> recent_requests;
    };

    void record_request(ServeState& state, const ServeRequestReport& req)
    {
        std::scoped_lock lock(state.req_mutex);
        state.recent_requests.push_back(req);
        while (state.recent_requests.size() > MAX_CONSOLE_REQUESTS) {
            state.recent_requests.pop_front();
        }
    }

    DevStatus snapshot_dev_status_locked(ServeState& state)
    {
        DevStatus st;
        st.error      = state.last_error;
        st.warnings   = state.last_warnings;
        st.elapsed_ms = state.last_elapsed_ms;
        {
            std::scoped_lock req_lock(state.req_mutex);
            st.requests.assign(
                state.recent_requests.begin(), state.recent_requests.end());
        }
        return st;
    }

    void run_rebuild(
        const ServeOptions& options, ServeState& state, bool initial)
    {
        if (options.on_build_start) {
            options.on_build_start();
        }

        const auto t0 = std::chrono::steady_clock::now();
        std::expected<BuildStats, BuildError> res;
        std::int64_t ms   = 0;
        std::uint64_t gen = 0;
        {
            BuildOptions build_opts   = options.build;
            build_opts.mode           = BUILD_SERVE;
            build_opts.include_drafts = true;
            std::unique_lock lock(state.io_mutex);
            res = build_site(build_opts);
            ms  = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0)
                     .count();
            gen = state.generation.fetch_add(1, std::memory_order_acq_rel) + 1;
            state.last_elapsed_ms = ms;
            if (res) {
                state.last_error.clear();
                state.last_warnings = res->warnings;
            } else {
                state.last_error    = res.error().message;
                state.last_warnings = res.error().warnings;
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

        if (!options.quiet) {
            for (const std::string& w : report.stats.warnings) {
                print_warning(w);
            }
            if (!report.ok) {
                print_error(
                    std::format("build failed ({}ms): {}", ms, report.error));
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
    std::mutex watch_mutex;
    std::condition_variable watch_cv;

    run_rebuild(options, state, true);
    Snapshot last_snapshot = take_site_snapshot(options.build.input_dir);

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
                        DevStatus status;
                        {
                            std::shared_lock io_lock(state.io_mutex);
                            status = snapshot_dev_status_locked(state);
                        }
                        if (!status.error.empty()) {
                            const std::string payload
                                = "event: wm-status\ndata: "
                                + build_status_json(status) + "\n\n";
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
                    res.status             = 500;
                    const DevStatus status = snapshot_dev_status_locked(state);
                    res.set_content(
                        build_fallback_error_page(status, options.live_reload),
                        "text/html; charset=utf-8");
                } else {
                    res.status = 404;
                    res.set_content(
                        "404 Not Found\n", "text/plain; charset=utf-8");
                }
            } else if (auto body = read_file(*file_path); !body) {
                res.status = 500;
                res.set_content(body.error(), "text/plain; charset=utf-8");
            } else {
                res.status                  = 200;
                const std::string ext       = file_path->extension().string();
                const std::string_view mime = mime_for_ext(ext);
                if (ext == ".html" || ext == ".htm") {
                    const DevStatus status = snapshot_dev_status_locked(state);
                    *body                  = inject_dev_script(
                        std::move(*body), options.live_reload, status);
                }
                res.set_content(*body, std::string(mime));
            }

            const ServeRequestReport req_report { req.method, req.path,
                res.status };
            record_request(state, req_report);
            if (options.on_request) {
                options.on_request(req_report);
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
                run_rebuild(options, state, false);
                last_snapshot = take_site_snapshot(options.build.input_dir);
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
