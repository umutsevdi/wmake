#pragma once

#include "core/json.h"
#include "wmake.h"

#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wm {

inline constexpr std::string_view DEV_WIDGET_SCRIPT_BODY = R"WM(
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

struct DevStatus {
    std::string error;
    std::vector<std::string> warnings;
    std::int64_t elapsed_ms = 0;
    std::vector<ServeRequestReport> requests;
};

[[nodiscard]] inline std::string build_status_json(const DevStatus& st)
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
        out.append(std::format("{{\"status\":{},\"method\":{},\"path\":{}}}",
            st.requests[i].status, json_escape_string(st.requests[i].method),
            json_escape_string(st.requests[i].path)));
    }
    out.append("]}");
    return out;
}

[[nodiscard]] inline std::string build_dev_script(
    bool live_reload, const DevStatus& status)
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

[[nodiscard]] inline std::string inject_dev_script(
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

[[nodiscard]] inline std::string build_fallback_error_page(
    const DevStatus& status, bool live_reload)
{
    return inject_dev_script(
        R"(<!DOCTYPE html><html lang="en"><head><meta charset="UTF-8"><title>wmake</title></head><body></body></html>)",
        live_reload, status);
}

} // namespace wm
