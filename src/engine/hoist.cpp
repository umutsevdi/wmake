#include "core/ts_util.h"
#include "core/util.h"
#include "engine/engine_internal.h"
#include "wmake.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wm {

namespace {

    std::size_t find_tag_ci(
        std::string_view haystack, std::string_view needle_lower) noexcept
    {
        auto it = std::ranges::search(
            haystack, needle_lower, [](char a, char b) noexcept {
                return ascii_tolower(static_cast<unsigned char>(a)) == b;
            });
        if (it.empty()) {
            return std::string_view::npos;
        }
        return static_cast<std::size_t>(it.begin() - haystack.begin());
    }

    std::size_t rfind_tag_ci(
        std::string_view haystack, std::string_view needle_lower) noexcept
    {
        auto it = std::ranges::find_end(
            haystack, needle_lower, [](char a, char b) noexcept {
                return ascii_tolower(static_cast<unsigned char>(a)) == b;
            });
        if (it.empty()) {
            return std::string_view::npos;
        }
        return static_cast<std::size_t>(it.begin() - haystack.begin());
    }

} // namespace

FrameScope detect_file_scope(const TSTree* tree, std::string_view src,
    std::string_view file_name, EscapeMode escape_mode)
{
    FrameScope scope;
    if (tree == nullptr || escape_mode != ESCAPE_HTML || file_name.empty()) {
        return scope;
    }

    std::vector<TSNode> stack;
    stack.push_back(ts_tree_root_node(tree));
    while (!stack.empty()) {
        const TSNode n = stack.back();
        stack.pop_back();
        const std::string_view t = ts_node_type(n);

        if (t == "style_element" && !has_ancestor_tag(n, src, "svg")) {
            const TagInfo info = inspect_element(n, src);
            if (!has_attr_name(info.open_tag, src, "global")
                && !has_attr_name(info.open_tag, src, "inline")) {
                scope.stamp_scope = true;
            }
            continue;
        }
        if (t == "script_element" && !has_ancestor_tag(n, src, "head")) {
            const TagInfo info = inspect_element(n, src);
            if (is_executable_script_type(info.open_tag, src)
                && has_attr_name(info.open_tag, src, "scoped")
                && !has_attr_name(info.open_tag, src, "inline")
                && !has_attr_name(info.open_tag, src, "src")) {
                scope.stamp_root = true;
            }
            continue;
        }
        if (scope.stamp_scope && scope.stamp_root) {
            break;
        }

        const std::uint32_t cc = ts_node_child_count(n);
        for (std::uint32_t i = cc; i > 0; --i) {
            stack.push_back(ts_node_child(n, i - 1));
        }
    }

    if (scope.stamp_scope || scope.stamp_root) {
        scope.id = make_scope_id(file_name);
    }
    return scope;
}

FrameScope inherit_frame_scope(const RenderFrame& parent, TSNode container_node)
{
    FrameScope child = parent.asset_scope;
    if (!child.in_head
        && has_ancestor_tag(container_node, parent.source, "head")) {
        child.in_head = true;
    }
    if (child.at_root_level
        && has_visual_html_ancestor(container_node, parent.source)) {
        child.at_root_level = false;
    }
    return child;
}

void TemplateVm::add_hoisted_style(std::string key, std::string tag)
{
    if (m_seen_styles.insert(std::move(key)).second) {
        m_hoisted_styles.push_back(std::move(tag));
    }
}

void TemplateVm::add_hoisted_script(std::string key, std::string tag)
{
    if (m_seen_scripts.insert(std::move(key)).second) {
        m_hoisted_scripts.push_back(std::move(tag));
    }
}

void TemplateVm::handle_style_element(TSNode node, std::size_t frame_idx)
{
    const RenderFrame& frame   = m_frames[frame_idx];
    const std::string_view src = frame.source;
    const TagInfo info         = inspect_element(node, src);
    const bool is_inline       = has_attr_name(info.open_tag, src, "inline");
    const bool is_global       = has_attr_name(info.open_tag, src, "global");
    std::string raw_body(extract_raw_text_child(node, src));

    constexpr std::array<std::string_view, 2> STRIP_STYLE = {
        "global",
        "inline",
    };

    const std::string scope_id
        = (!is_inline && !is_global) ? frame.asset_scope.id : std::string { };
    const std::string extra_attr = !scope_id.empty()
        ? ("data-wm-scope=\"" + scope_id + "\"")
        : std::string { };
    const std::string open_str   = rebuild_open_tag(
        info.open_tag, src, "style", STRIP_STYLE, extra_attr);
    const std::string file_name  = frame.file_name;
    const std::size_t scope_slot = frame.scope_id;
    const std::uint32_t bl
        = frame.base_line + ts_node_end_point(info.open_tag).row;

    auto emit_style = [this, is_inline, scope_id, open_str, file_name](
                          std::string&& css_body) {
        std::string final_css = !scope_id.empty()
            ? scope_css(css_body, scope_id)
            : std::move(css_body);
        std::string full_tag;
        full_tag.reserve(open_str.size() + final_css.size() + 10);
        full_tag.append(open_str);
        full_tag.append(final_css);
        full_tag.append("</style>");
        if (is_inline) {
            out().append(full_tag);
        } else {
            std::string key = file_name;
            key.push_back('\0');
            key.append(full_tag);
            add_hoisted_style(std::move(key), std::move(full_tag));
        }
    };

    if (raw_body.contains(WM_TAG_PREFIX)) {
        m_frames.push_back(make_callback_frame(
            [emit = std::move(emit_style)](
                std::string&& css_body) -> std::expected<void, std::string> {
                emit(std::move(css_body));
                return { };
            }));
        RenderFrame cap = make_frame(
            std::move(raw_body), scope_slot, file_name, bl, '\0', ESCAPE_NONE);
        cap.capture_output = true;
        m_frames.push_back(std::move(cap));
    } else {
        emit_style(std::move(raw_body));
    }
}

std::expected<void, std::string> TemplateVm::handle_script_element(
    TSNode node, std::size_t frame_idx)
{
    const RenderFrame& frame   = m_frames[frame_idx];
    const std::string_view src = frame.source;
    const TagInfo info         = inspect_element(node, src);

    const bool is_inline = has_attr_name(info.open_tag, src, "inline");
    const bool is_scoped = has_attr_name(info.open_tag, src, "scoped");
    const bool inside_head
        = frame.asset_scope.in_head || has_ancestor_tag(node, src, "head");
    const auto lang_attr = find_attr_ci(info.open_tag, src, "lang");
    const bool is_ts     = lang_attr.has_value()
        && (ascii_iequals(*lang_attr, "ts")
            || ascii_iequals(*lang_attr, "typescript"));
    const auto type_attr = find_attr_ci(info.open_tag, src, "type");
    const bool is_module
        = type_attr.has_value() && ascii_iequals(*type_attr, "module");
    const bool has_src = has_attr_name(info.open_tag, src, "src");

    constexpr std::array<std::string_view, 3> STRIP_SCRIPT = {
        "lang",
        "scoped",
        "inline",
    };

    const bool stay_in_place = is_inline || inside_head;

    if (has_src) {
        if (stay_in_place) {
            const std::string open_str
                = rebuild_open_tag(info.open_tag, src, "script", STRIP_SCRIPT);
            out().append(open_str);
            out().append("</script>");
            return { };
        }
        const auto src_val = find_attr_ci(info.open_tag, src, "src");
        const std::string_view open_raw = ts_node_text(info.open_tag, src);
        if (open_raw.contains(WM_TAG_PREFIX)) {
            return eval_attrs_then(frame_idx, info.open_tag,
                [this](const EvalAttrs& resolved)
                    -> std::expected<void, std::string> {
                    std::string tag = "<script";
                    std::string ext_src;
                    for (const auto& [k, v] : resolved.entries) {
                        if (ascii_iequals(k, "inline")
                            || ascii_iequals(k, "scoped")
                            || ascii_iequals(k, "lang")) {
                            continue;
                        }
                        if (ascii_iequals(k, "src")) {
                            ext_src = v;
                        }
                        tag.push_back(' ');
                        tag.append(k);
                        if (!v.empty()) {
                            tag.append("=\"");
                            append_escaped(tag, v, ESCAPE_HTML);
                            tag.push_back('"');
                        }
                    }
                    tag.append("></script>");
                    std::string key = "ext";
                    key.push_back('\0');
                    key.append(ext_src.empty() ? tag : ext_src);
                    add_hoisted_script(std::move(key), std::move(tag));
                    return { };
                });
        }
        std::string tag
            = rebuild_open_tag(info.open_tag, src, "script", STRIP_SCRIPT);
        tag.append("</script>");
        std::string key = "ext";
        key.push_back('\0');
        key.append(src_val.has_value() ? std::string(*src_val) : tag);
        add_hoisted_script(std::move(key), std::move(tag));
        return { };
    }

    std::string raw_body(extract_raw_text_child(node, src));
    const std::string open_str
        = rebuild_open_tag(info.open_tag, src, "script", STRIP_SCRIPT);
    const std::string file_name  = frame.file_name;
    const std::string scope_id   = frame.asset_scope.id;
    const std::size_t scope_slot = frame.scope_id;
    const std::uint32_t open_line
        = frame.base_line + ts_node_start_point(info.open_tag).row + 1;
    const TSPoint open_end       = ts_node_end_point(info.open_tag);
    const std::uint32_t bl       = frame.base_line + open_end.row;
    const std::uint32_t body_col = open_end.column;

    auto emit_script
        = [this, stay_in_place, is_ts, is_scoped, is_module, open_str,
              file_name, scope_id, open_line, bl, body_col](
              std::string&& body) -> std::expected<void, std::string> {
        std::string js_body = std::move(body);
        if (is_ts) {
            auto stripped = strip_typescript(js_body);
            if (!stripped) {
                return std::unexpected(std::format(
                    "{}:{}:1: {}", file_name, open_line, stripped.error()));
            }
            js_body = std::move(*stripped);
        }

        if (m_ctx.warnings != nullptr) {
            if (const auto diag = check_script_js(js_body); diag.has_value()) {
                const std::uint32_t ln = bl + diag->line + 1;
                const std::uint32_t col
                    = (diag->line == 0 ? body_col : 0U) + diag->col + 1;
                const std::string loc      = file_name.empty()
                    ? std::format("line {}:{}", ln, col)
                    : std::format("{}:{}:{}", file_name, ln, col);
                const std::string_view msg = is_ts
                    ? std::string_view(
                          "<script lang=\"ts\"> produced invalid JavaScript "
                          "syntax")
                    : std::string_view(diag->message);
                m_ctx.warnings->push_back(std::format("{}: {}", loc, msg));
            }
        }

        std::string wrapped;
        if (stay_in_place || (is_module && !is_scoped)) {
            wrapped = std::move(js_body);
        } else if (is_scoped && !scope_id.empty()) {
            wrapped = "\ndocument.querySelectorAll('[data-wm-" + scope_id
                + "-root]').forEach((root) => {\n" + js_body + "\n});\n";
        } else {
            wrapped = "\n(() => {\n" + js_body + "\n})();\n";
        }

        std::string full_tag;
        full_tag.reserve(open_str.size() + wrapped.size() + 10);
        full_tag.append(open_str);
        full_tag.append(wrapped);
        full_tag.append("</script>");

        if (stay_in_place) {
            out().append(full_tag);
        } else {
            std::string key = file_name;
            key.push_back('\0');
            key.append(full_tag);
            add_hoisted_script(std::move(key), std::move(full_tag));
        }
        return { };
    };

    if (raw_body.contains(WM_TAG_PREFIX)) {
        m_frames.push_back(make_callback_frame(std::move(emit_script)));
        RenderFrame cap = make_frame(
            std::move(raw_body), scope_slot, file_name, bl, '\0', ESCAPE_NONE);
        cap.capture_output = true;
        m_frames.push_back(std::move(cap));
        return { };
    }
    return emit_script(std::move(raw_body));
}

void TemplateVm::inject_hoisted_assets(std::string& result) const
{
    if (m_ctx.escape_mode != ESCAPE_HTML) {
        return;
    }
    if (m_needs_syntax_css || !m_hoisted_styles.empty()) {
        const std::size_t head_pos = find_tag_ci(result, "</head>");
        if (head_pos != std::string_view::npos) {
            std::string head_block;
            if (m_needs_syntax_css) {
                head_block.append("<style data-wm-syntax>");
                head_block.append(syntax_default_stylesheet());
                head_block.append("</style>\n");
            }
            for (const std::string& tag : m_hoisted_styles) {
                head_block.append(tag);
                head_block.push_back('\n');
            }
            result.insert(head_pos, head_block);
        } else if (!m_hoisted_styles.empty()) {
            std::string prefix;
            for (const std::string& tag : m_hoisted_styles) {
                prefix.append(tag);
                prefix.push_back('\n');
            }
            result.insert(0, prefix);
        }
    }

    if (!m_hoisted_scripts.empty()) {
        std::string body_block;
        for (const std::string& tag : m_hoisted_scripts) {
            body_block.append(tag);
            body_block.push_back('\n');
        }
        const std::size_t body_pos = rfind_tag_ci(result, "</body>");
        if (body_pos != std::string_view::npos) {
            result.insert(body_pos, body_block);
        } else {
            result.append(body_block);
        }
    }
}

} // namespace wm
