#include "core/ts_util.h"
#include "core/util.h"
#include "engine/engine_internal.h"
#include "wmake.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wm {

namespace {

    std::expected<void, std::string> emit_meta_lookup(std::string& out,
        const RenderScope& scope, TSNode open_tag, std::string_view src,
        const SourceLoc& loc, EscapeMode mode,
        std::vector<std::string>* warnings)
    {
        if (auto res
            = validate_allowed_attrs(open_tag, src, loc, "wm-meta", META_ATTRS);
            !res) {
            return res;
        }
        if (auto res = validate_bool_attr(open_tag, src, loc, "wm-meta", "raw");
            !res) {
            return res;
        }

        const auto key         = find_attribute(open_tag, src, "key");
        const auto type_attr   = find_attribute(open_tag, src, "type");
        const auto fallback    = find_attribute(open_tag, src, "default");
        const auto raw_attr    = find_attribute(open_tag, src, "raw");
        const auto format_attr = find_attribute(open_tag, src, "format");

        if (!key.has_value() || key->empty()) {
            return std::unexpected(format_error(loc, open_tag, src,
                "<wm-meta> is missing the required 'key' attribute.",
                "Pass a metadata key, e.g. <wm-meta key=\"title\" />."));
        }

        if (type_attr.has_value() && *type_attr != "comp"
            && *type_attr != "page") {
            return std::unexpected(format_error(loc, open_tag, src,
                std::format("Invalid type '{}' on <wm-meta>.", *type_attr),
                "Expected type=\"comp\" or type=\"page\" (or omit type to "
                "check both)."));
        }

        const EscapeMode effective_mode
            = (raw_attr.has_value() && *raw_attr == "true") ? ESCAPE_NONE
                                                            : mode;

        std::optional<std::string_view> resolved_val;
        const bool check_comp = !type_attr.has_value() || *type_attr == "comp";
        const bool check_page = !type_attr.has_value() || *type_attr == "page";

        if (check_comp) {
            if (const auto it = scope.comp_meta.find(*key);
                it != scope.comp_meta.end()) {
                resolved_val = it->second;
            }
        }
        if (!resolved_val.has_value() && check_page
            && scope.active_doc != nullptr) {
            if (const auto it = scope.active_doc->meta.find(*key);
                it != scope.active_doc->meta.end()) {
                resolved_val = it->second;
            }
        }

        if (!resolved_val.has_value()) {
            if (fallback.has_value()) {
                resolved_val = *fallback;
            } else {
                if (warnings != nullptr) {
                    warnings->push_back(format_loc(loc, open_tag)
                        + ": meta key '" + std::string(*key)
                        + "' is not set (add default=\"...\" or guard with "
                          "<wm-if>)");
                }
                return { };
            }
        }

        if (format_attr.has_value() && !format_attr->empty()
            && !resolved_val->empty()) {
            auto formatted = format_date(*resolved_val, *format_attr);
            if (!formatted) {
                return std::unexpected(format_error(loc, open_tag, src,
                    std::format("<wm-meta key=\"{}\" format=\"{}\">: {}", *key,
                        *format_attr, formatted.error()),
                    "Provide an ISO-8601 date (e.g. 2026-01-15) and strftime "
                    "tokens or presets 'rfc822', 'iso', 'date'."));
            }
            append_escaped(out, *formatted, effective_mode);
            return { };
        }

        append_escaped(out, *resolved_val, effective_mode);
        return { };
    }

    std::expected<void, std::string> emit_env_lookup(std::string& out,
        TSNode open_tag, std::string_view src, const SourceLoc& loc,
        EscapeMode mode, const EnvMap* dotenv,
        std::vector<std::string>* warnings)
    {
        if (auto res = validate_allowed_attrs(
                open_tag, src, loc, "wm-getenv", GETENV_ATTRS);
            !res) {
            return res;
        }
        if (auto res
            = validate_bool_attr(open_tag, src, loc, "wm-getenv", "raw");
            !res) {
            return res;
        }

        const auto key      = find_attribute(open_tag, src, "key");
        const auto fallback = find_attribute(open_tag, src, "default");
        const auto raw_attr = find_attribute(open_tag, src, "raw");

        if (!key.has_value() || key->empty()) {
            return std::unexpected(format_error(loc, open_tag, src,
                "<wm-getenv> is missing the required 'key' attribute.",
                "Pass an environment variable name, e.g. <wm-getenv "
                "key=\"SITE_URL\" />."));
        }

        const EscapeMode effective_mode
            = (raw_attr.has_value() && *raw_attr == "true") ? ESCAPE_NONE
                                                            : mode;
        bool emitted   = false;
        const auto val = lookup_env_value(*key, dotenv);
        if (val.has_value() && !val->empty()) {
            append_escaped(out, *val, effective_mode);
            emitted = true;
        }
        if (!emitted) {
            if (fallback.has_value()) {
                append_escaped(out, *fallback, effective_mode);
            } else if (warnings != nullptr) {
                warnings->push_back(format_loc(loc, open_tag) + ": env var '"
                    + std::string(*key)
                    + "' is not set (add default=\"...\" or export "
                    + std::string(*key) + ")");
            }
        }
        return { };
    }

    std::expected<void, std::string> emit_toc(std::string& out,
        const RenderScope& scope, TSNode open_tag, std::string_view src,
        const SourceLoc& loc)
    {
        if (auto res
            = validate_allowed_attrs(open_tag, src, loc, "wm-toc", TOC_ATTRS);
            !res) {
            return res;
        }
        const auto min_res
            = validate_uint_attr(open_tag, src, loc, "wm-toc", "min", 1, 6, 2);
        if (!min_res) {
            return std::unexpected(min_res.error());
        }
        const auto max_res
            = validate_uint_attr(open_tag, src, loc, "wm-toc", "max", 1, 6, 4);
        if (!max_res) {
            return std::unexpected(max_res.error());
        }

        const int min_lvl = static_cast<int>(*min_res);
        const int max_lvl = static_cast<int>(*max_res);
        if (min_lvl > max_lvl) {
            return std::unexpected(format_error(loc, open_tag, src,
                std::format("<wm-toc> has min ({}) greater than max ({}).",
                    min_lvl, max_lvl),
                "Ensure min <= max (both between 1 and 6)."));
        }

        if (scope.active_doc == nullptr || scope.active_doc->headings.empty()) {
            return { };
        }

        std::string items;
        for (const HeadingEntry& h : scope.active_doc->headings) {
            if (h.level < min_lvl || h.level > max_lvl) {
                continue;
            }
            items.append("<li class=\"wm-toc-h");
            items.append(std::to_string(h.level));
            items.append("\"><a href=\"#");
            append_escaped(items, h.id, ESCAPE_HTML);
            items.append("\">");
            append_escaped(items, h.text, ESCAPE_HTML);
            items.append("</a></li>");
        }
        if (!items.empty()) {
            out.append("<nav class=\"wm-toc\"><ul>");
            out.append(items);
            out.append("</ul></nav>");
        }
        return { };
    }

} // namespace

RenderFrame make_frame(std::string source, std::size_t scope_id,
    std::string file_name, std::uint32_t base_line, char wrap_quote,
    EscapeMode escape_mode, FrameScope asset_scope)
{
    RenderFrame frame;
    frame.source      = mask_escaped_wm_attr_quotes(std::move(source));
    frame.file_name   = std::move(file_name);
    frame.base_line   = base_line;
    frame.scope_id    = scope_id;
    frame.wrap_quote  = wrap_quote;
    frame.escape_mode = escape_mode;
    frame.asset_scope = std::move(asset_scope);

    frame.tree = parse_html_tree(frame.source);
    if (frame.tree) {
        frame.nodes.push_back(ts_tree_root_node(frame.tree.get()));
    }
    return frame;
}

RenderFrame make_callback_frame(
    std::function<std::expected<void, std::string>(std::string&&)> cb)
{
    RenderFrame frame;
    frame.on_complete = std::move(cb);
    return frame;
}

TemplateVm::TemplateVm(const RenderContext& context, bool allow_emit)
    : m_ctx(context)
    , m_output_stack(1)
    , m_allow_emit(allow_emit)
{
}

void TemplateVm::push_root(RenderScope scope, RenderFrame frame)
{
    m_output_stack.front().reserve(frame.source.size());
    m_scopes.push_back(std::move(scope));
    m_frames.push_back(std::move(frame));
}

std::vector<EmitTask> TemplateVm::take_pending_emits() noexcept
{
    return std::move(m_pending_emits);
}

void TemplateVm::flush_verbatim(const RenderFrame& frame, std::uint32_t upto)
{
    if (upto > frame.cursor) {
        out().append(frame.source.data() + frame.cursor, upto - frame.cursor);
    }
}

std::expected<void, std::string> TemplateVm::eval_attrs_then(
    std::size_t frame_idx, TSNode open_tag,
    std::function<std::expected<void, std::string>(const EvalAttrs&)> finish)
{
    const RenderFrame& frame      = m_frames[frame_idx];
    const std::string_view source = frame.source;
    const SourceLoc loc { frame.file_name, frame.base_line };
    if (const auto err = check_subtree_attr_wm_error(open_tag, source, loc);
        err.has_value()) {
        return std::unexpected(*err);
    }

    const auto attrs = collect_attributes(open_tag, source);
    EvalAttrs local_resolved;
    local_resolved.entries.reserve(attrs.size());
    std::vector<std::pair<std::string, std::string>> dynamic_attrs;
    for (const TagAttribute& attr : attrs) {
        if (attr.value.contains(WM_TAG_PREFIX)) {
            dynamic_attrs.emplace_back(std::string(attr.name),
                unmask_escaped_wm_attr_quotes(attr.value));
        } else {
            local_resolved.entries.emplace_back(
                std::string(attr.name), std::string(attr.value));
        }
    }

    if (dynamic_attrs.empty()) {
        return finish(local_resolved);
    }

    auto resolved = std::make_shared<EvalAttrs>(std::move(local_resolved));
    const std::uint32_t tag_line
        = frame.base_line + ts_node_start_point(open_tag).row;
    const std::size_t caller_scope = frame.scope_id;
    const std::string caller_file  = frame.file_name;

    m_frames.push_back(make_callback_frame(
        [resolved, finish = std::move(finish)](
            std::string&&) mutable { return finish(*resolved); }));

    for (const auto& [attr_key, attr_val] :
        std::views::reverse(dynamic_attrs)) {
        RenderFrame attr_frame = make_frame(
            attr_val, caller_scope, caller_file, tag_line, '\0', ESCAPE_NONE);
        attr_frame.capture_output = true;
        std::string key           = attr_key;
        attr_frame.on_complete =
            [resolved, key = std::move(key)](
                std::string&& val) mutable -> std::expected<void, std::string> {
            resolved->set(std::move(key), std::move(val));
            return { };
        };
        m_frames.push_back(std::move(attr_frame));
    }
    return { };
}

std::expected<void, std::string> TemplateVm::finish_if(TSNode node,
    const TagInfo& info, std::size_t frame_idx, const EvalAttrs& resolved)
{
    const RenderFrame& frame      = m_frames[frame_idx];
    const std::string_view source = frame.source;
    const SourceLoc loc { frame.file_name, frame.base_line };

    const auto cond_attr = find_attribute(info.open_tag, source, "cond");
    const auto type_attr = find_attribute(info.open_tag, source, "type");
    const auto key_attr  = find_attribute(info.open_tag, source, "key");

    const IfCond if_cond = classify_if_cond(cond_attr.value_or(""));
    const IfType if_type = (!type_attr.has_value() || type_attr->empty())
        ? IF_TYPE_AUTO
        : classify_if_type(*type_attr);

    if (if_cond == IF_COND_NONE) {
        const std::string msg = (!cond_attr.has_value() || cond_attr->empty())
            ? "<wm-if> is missing the required 'cond' attribute."
            : std::format("<wm-if> has unknown cond '{}'.", *cond_attr);
        return std::unexpected(format_error(loc, info.open_tag, source, msg,
            "Use cond=\"exist\", \"eq\", \"neq\", \"match\", \"nmatch\", "
            "\"contains\", \"ncontains\", \"gt\", \"gte\", \"lt\", or "
            "\"lte\"."));
    }
    if (if_type == IF_TYPE_NONE) {
        return std::unexpected(format_error(loc, info.open_tag, source,
            std::format(
                "<wm-if> has unknown type '{}'.", type_attr.value_or("")),
            "Use type=\"page\", \"comp\", \"env\", or \"slot\" (or "
            "omit type to check comp then page)."));
    }
    if (if_type != IF_TYPE_SLOT
        && (!key_attr.has_value() || key_attr->empty())) {
        return std::unexpected(format_error(loc, info.open_tag, source,
            "<wm-if> is missing the required 'key' attribute.",
            "Specify the key to test, e.g. <wm-if cond=\"exist\" "
            "key=\"author\">."));
    }

    const auto val_opt = resolved.find("value");
    if (if_cond != IF_COND_EXIST && !val_opt.has_value()) {
        return std::unexpected(format_error(loc, info.open_tag, source,
            std::format("<wm-if cond=\"{}\"> requires a 'value' attribute.",
                cond_attr.value_or("")),
            "Provide value=\"...\" to compare against, or use "
            "cond=\"exist\"."));
    }
    if (if_cond == IF_COND_EXIST && val_opt.has_value()
        && m_ctx.warnings != nullptr) {
        m_ctx.warnings->push_back(format_loc(loc, info.open_tag)
            + ": 'value' attribute on <wm-if cond=\"exist\"> is ignored");
    }

    const std::string_view expected = val_opt.value_or("");
    const std::string_view key_sv   = key_attr.value_or("");
    const auto actual               = lookup_if_value(
        if_type, if_cond, key_sv, m_scopes[frame.scope_id], m_ctx.dotenv);
    const std::optional<std::string_view> actual_sv = actual.has_value()
        ? std::optional<std::string_view>(*actual)
        : std::nullopt;
    if (!actual.has_value() && if_type != IF_TYPE_SLOT
        && (if_cond == IF_COND_NEQ || if_cond == IF_COND_NMATCH
            || if_cond == IF_COND_NCONTAINS)
        && m_ctx.warnings != nullptr) {
        m_ctx.warnings->push_back(std::format(
            "{}: <wm-if cond=\"{}\"> key '{}' is not set and evaluates to true "
            "(guard with <wm-if cond=\"exist\" key=\"{}\">)",
            format_loc(loc, info.open_tag), cond_attr.value_or(""), key_sv,
            key_sv));
    }
    const bool matched = eval_if_cond(if_cond, actual_sv, expected);

    if (!info.close_tag.has_value()) {
        if (const auto err = check_subtree_attr_wm_error(node, source, loc);
            err.has_value()) {
            return std::unexpected(*err);
        }
        return std::unexpected(format_error(loc, info.open_tag, source,
            "<wm-if> has no closing </wm-if> tag.",
            "Wrap conditional content between <wm-if ...> and </wm-if>."));
    }

    const std::uint32_t body_start = ts_node_end_byte(info.open_tag);
    const std::uint32_t body_end   = ts_node_start_byte(*info.close_tag);
    const std::uint32_t body_line
        = frame.base_line + ts_node_end_point(info.open_tag).row;

    std::optional<TSNode> else_node;
    const std::uint32_t if_children = ts_node_child_count(node);
    for (std::uint32_t i = 0; i < if_children; ++i) {
        const TSNode ch = ts_node_child(node, i);
        if (std::string_view(ts_node_type(ch)) == "element") {
            const TagInfo ch_info = inspect_element(ch, source);
            if (classify_tag(ch_info.name) == TAG_ELSE) {
                if (auto res = validate_allowed_attrs(
                        ch_info.open_tag, source, loc, "wm-else", NO_ATTRS);
                    !res) {
                    return res;
                }
                else_node = ch;
                break;
            }
        }
    }

    const std::size_t scope_id   = frame.scope_id;
    const std::string file_name  = frame.file_name;
    const EscapeMode escape_mode = frame.escape_mode;
    FrameScope child_scope       = inherit_frame_scope(frame, node);

    if (matched && body_end >= body_start) {
        std::string body;
        if (else_node.has_value()) {
            const std::uint32_t else_start = ts_node_start_byte(*else_node);
            const std::uint32_t else_end   = ts_node_end_byte(*else_node);
            if (else_start > body_start) {
                body.append(
                    source.data() + body_start, else_start - body_start);
            }
            if (body_end > else_end) {
                body.append(source.data() + else_end, body_end - else_end);
            }
        } else {
            body.assign(source.data() + body_start, body_end - body_start);
        }
        if (!body.empty()) {
            m_frames.push_back(make_frame(std::move(body), scope_id, file_name,
                body_line, '\0', escape_mode, std::move(child_scope)));
        }
    } else if (!matched && else_node.has_value()) {
        const TagInfo else_info = inspect_element(*else_node, source);
        if (else_info.close_tag.has_value()) {
            const std::uint32_t es = ts_node_end_byte(else_info.open_tag);
            const std::uint32_t ee = ts_node_start_byte(*else_info.close_tag);
            const std::uint32_t else_line
                = frame.base_line + ts_node_end_point(else_info.open_tag).row;
            if (ee > es) {
                std::string else_body(source.data() + es, ee - es);
                m_frames.push_back(
                    make_frame(std::move(else_body), scope_id, file_name,
                        else_line, '\0', escape_mode, std::move(child_scope)));
            }
        }
    }

    return { };
}

std::expected<void, std::string> TemplateVm::handle_if(
    TSNode node, const TagInfo& info, std::size_t frame_idx)
{
    const RenderFrame& frame      = m_frames[frame_idx];
    const std::string_view source = frame.source;
    const SourceLoc loc { frame.file_name, frame.base_line };
    if (auto res
        = validate_allowed_attrs(info.open_tag, source, loc, "wm-if", IF_ATTRS);
        !res) {
        return res;
    }
    return eval_attrs_then(frame_idx, info.open_tag,
        [this, node, info, frame_idx](const EvalAttrs& resolved) {
            return finish_if(node, info, frame_idx, resolved);
        });
}

std::expected<void, std::string> TemplateVm::finish_comp(TSNode node,
    const TagInfo& info, std::size_t frame_idx, const EvalAttrs& resolved_attrs)
{
    const RenderFrame& frame      = m_frames[frame_idx];
    const std::string_view source = frame.source;
    const SourceLoc loc { frame.file_name, frame.base_line };
    const auto src_val = resolved_attrs.find("src");
    if (!src_val.has_value() || src_val->empty()) {
        return std::unexpected(format_error(loc, info.open_tag, source,
            "<wm-comp> is missing the required 'src' attribute.",
            "Pass a component path under src/comp/, e.g. <wm-comp "
            "src=\"/base.html\">."));
    }

    const auto resolved = resolve_component(m_ctx.components, *src_val);
    if (!resolved.has_value()) {
        const auto norm = normalize_comp_key(*src_val);
        std::string expected_path;
        if (norm.has_value()) {
            expected_path = "src/comp/" + *norm;
            if (!std::filesystem::path(*norm).has_extension()) {
                expected_path.append(".html");
            }
        }
        const std::string msg  = expected_path.empty()
            ? std::format("Component not found: '{}'.", *src_val)
            : std::format("Component not found: '{}' (expected {}).", *src_val,
                  expected_path);
        const std::string hint = expected_path.empty()
            ? "Check the src=\"...\" path; components live under src/comp/."
            : std::format("Create {} or check the path passed to src=\"...\".",
                  expected_path);
        return std::unexpected(
            format_error(loc, info.open_tag, source, msg, hint));
    }

    const auto& [comp_key, comp_html] = *resolved;
    const auto& parent_stack          = m_scopes[frame.scope_id].comp_stack;
    if (std::ranges::contains(parent_stack, comp_key)) {
        std::string chain;
        for (const std::string& item : parent_stack) {
            chain.append(item);
            chain.append(" -> ");
        }
        chain.append(comp_key);
        return std::unexpected(format_error(loc, info.open_tag, source,
            std::format("Circular component include: {}.", chain),
            "Remove one of the nested <wm-comp> calls to break the cycle."));
    }

    RenderScope child_scope;
    child_scope.current_dir      = m_scopes[frame.scope_id].current_dir;
    child_scope.active_doc       = m_scopes[frame.scope_id].active_doc;
    child_scope.json_root        = m_scopes[frame.scope_id].json_root;
    child_scope.active_json      = m_scopes[frame.scope_id].active_json;
    child_scope.slot_scope       = frame.scope_id;
    child_scope.slot_file        = frame.file_name;
    child_scope.slot_asset_scope = inherit_frame_scope(frame, node);
    child_scope.comp_stack       = parent_stack;
    child_scope.comp_stack.push_back(comp_key);

    for (const auto& [k, v] : resolved_attrs.entries) {
        if (k == "src") {
            continue;
        }
        child_scope.comp_meta.emplace(k, v);
    }

    if (info.close_tag.has_value()) {
        const std::uint32_t body_start = ts_node_end_byte(info.open_tag);
        const std::uint32_t body_end   = ts_node_start_byte(*info.close_tag);
        child_scope.slot_base_line
            = frame.base_line + ts_node_end_point(info.open_tag).row;

        std::vector<std::pair<std::uint32_t, std::uint32_t>> slot_ranges;
        const std::uint32_t child_count = ts_node_child_count(node);
        for (std::uint32_t i = 0; i < child_count; ++i) {
            const TSNode ch = ts_node_child(node, i);
            if (std::string_view(ts_node_type(ch)) != "element") {
                continue;
            }
            const TagInfo ch_info = inspect_element(ch, source);
            if (classify_tag(ch_info.name) != TAG_SLOT) {
                continue;
            }
            if (auto res = validate_allowed_attrs(
                    ch_info.open_tag, source, loc, "wm-slot", SLOT_ATTRS);
                !res) {
                return res;
            }
            const auto slot_name
                = find_attribute(ch_info.open_tag, source, "name");
            if (!slot_name.has_value() || slot_name->empty()) {
                return std::unexpected(
                    format_error(loc, ch_info.open_tag, source,
                        "<wm-slot> is missing the required 'name' attribute.",
                        "Provide a slot name, e.g. <wm-slot "
                        "name=\"head\">...</wm-slot>."));
            }
            if (!ch_info.close_tag.has_value()) {
                if (const auto err
                    = check_subtree_attr_wm_error(ch, source, loc);
                    err.has_value()) {
                    return std::unexpected(*err);
                }
                return std::unexpected(format_error(loc, ch_info.open_tag,
                    source, "<wm-slot> has no closing </wm-slot> tag.",
                    "Wrap slot content between <wm-slot name=\"...\"> "
                    "and </wm-slot>."));
            }
            const std::uint32_t ss = ts_node_end_byte(ch_info.open_tag);
            const std::uint32_t se = ts_node_start_byte(*ch_info.close_tag);
            if (se >= ss) {
                auto& entry = child_scope.named_slots[std::string(*slot_name)];
                if (entry.html.empty()) {
                    entry.base_line = frame.base_line
                        + ts_node_end_point(ch_info.open_tag).row;
                }
                entry.html.append(source.data() + ss, se - ss);
            }
            slot_ranges.emplace_back(
                ts_node_start_byte(ch), ts_node_end_byte(ch));
        }

        if (body_end >= body_start) {
            std::uint32_t cursor = body_start;
            for (const auto& [rs, re] : slot_ranges) {
                if (rs > cursor) {
                    child_scope.slot_html.append(
                        source.data() + cursor, rs - cursor);
                }
                cursor = re;
            }
            if (body_end > cursor) {
                child_scope.slot_html.append(
                    source.data() + cursor, body_end - cursor);
            }
        }
    }

    const EscapeMode escape_mode = frame.escape_mode;
    const bool in_head
        = frame.asset_scope.in_head || has_ancestor_tag(node, source, "head");
    const std::size_t child_id = m_scopes.size();
    m_scopes.push_back(std::move(child_scope));
    RenderFrame comp_frame = make_frame(
        *comp_html, child_id, "src/comp/" + comp_key, 0, '\0', escape_mode);
    comp_frame.asset_scope = detect_file_scope(comp_frame.tree.get(),
        comp_frame.source, comp_frame.file_name, escape_mode);
    if (in_head) {
        comp_frame.asset_scope.in_head = true;
    }
    m_frames.push_back(std::move(comp_frame));
    return { };
}

std::expected<void, std::string> TemplateVm::handle_comp(
    TSNode node, const TagInfo& info, std::size_t frame_idx)
{
    return eval_attrs_then(frame_idx, info.open_tag,
        [this, node, info, frame_idx](const EvalAttrs& resolved) {
            return finish_comp(node, info, frame_idx, resolved);
        });
}

std::expected<void, std::string> TemplateVm::finish_fetch(
    const TagInfo& info, std::size_t frame_idx, const EvalAttrs& resolved)
{
    const RenderFrame& frame      = m_frames[frame_idx];
    const std::string_view source = frame.source;
    const SourceLoc loc { frame.file_name, frame.base_line };
    const auto src_val = resolved.find("src");
    if (!src_val.has_value() || src_val->empty()) {
        return std::unexpected(format_error(loc, info.open_tag, source,
            "<wm-fetch> is missing the required 'src' attribute.",
            "Provide a file path relative to the site root or an "
            "http(s):// URL."));
    }

    const auto fallback    = find_attribute(info.open_tag, source, "default");
    const auto esc_attr    = find_attribute(info.open_tag, source, "escape");
    const auto strip_attr  = find_attribute(info.open_tag, source, "strip");
    const auto headers_val = resolved.find("headers");
    const auto cached_res  = validate_uint_attr(info.open_tag, source, loc,
        "wm-fetch", "cached", 0, std::size_t { 315360000 }, 0);
    if (!cached_res) {
        return std::unexpected(cached_res.error());
    }
    HttpHeaders headers;
    if (headers_val.has_value() && !headers_val->empty()) {
        auto parsed = parse_http_headers(*headers_val);
        if (!parsed) {
            return std::unexpected(format_error(loc, info.open_tag, source,
                std::format("<wm-fetch> {}", parsed.error()),
                "Pass semicolon-separated 'Name: Value' pairs, e.g. "
                "headers=\"Accept: application/json\"."));
        }
        headers = std::move(*parsed);
    }
    const EscapeMode mode = (esc_attr.has_value() && *esc_attr == "true")
        ? ESCAPE_HTML
        : ESCAPE_NONE;

    const std::span<const std::filesystem::path> extra_roots
        = m_ctx.extra_roots != nullptr
        ? std::span<const std::filesystem::path>(*m_ctx.extra_roots)
        : std::span<const std::filesystem::path> { };

    auto fetched = load_resource_text(*src_val, m_ctx.input_dir, loc,
        info.open_tag, source, "wm-fetch", *cached_res, m_ctx.offline, headers,
        extra_roots);

    if (!fetched) {
        if (fetched.error().contains("escapes the site root directory")) {
            return std::unexpected(std::move(fetched.error()));
        }
        if (fallback.has_value()) {
            append_escaped(out(), *fallback, mode);
            return { };
        }
        return std::unexpected(format_error(loc, info.open_tag, source,
            std::format("<wm-fetch> failed to load '{}': {}", *src_val,
                fetched.error()),
            "Check the file path or URL, or add default=\"...\" as a "
            "fallback."));
    }

    std::string_view body = *fetched;
    if (strip_attr.has_value() && *strip_attr == "frontmatter") {
        body = parse_frontmatter(body).body;
    }

    append_escaped(out(), body, mode);
    return { };
}

std::expected<void, std::string> TemplateVm::handle_fetch(
    const TagInfo& info, std::size_t frame_idx)
{
    const RenderFrame& frame      = m_frames[frame_idx];
    const std::string_view source = frame.source;
    const SourceLoc loc { frame.file_name, frame.base_line };
    if (auto res = validate_allowed_attrs(
            info.open_tag, source, loc, "wm-fetch", FETCH_ATTRS);
        !res) {
        return res;
    }
    if (auto res
        = validate_bool_attr(info.open_tag, source, loc, "wm-fetch", "escape");
        !res) {
        return res;
    }
    if (const auto strip_attr = find_attribute(info.open_tag, source, "strip");
        strip_attr.has_value() && *strip_attr != "frontmatter") {
        return std::unexpected(format_error(loc, info.open_tag, source,
            std::format(
                "Invalid value '{}' for 'strip' on <wm-fetch>.", *strip_attr),
            "Expected strip=\"frontmatter\"."));
    }
    return eval_attrs_then(frame_idx, info.open_tag,
        [this, info, frame_idx](const EvalAttrs& resolved) {
            return finish_fetch(info, frame_idx, resolved);
        });
}

std::expected<void, std::string> TemplateVm::finish_exec(
    const TagInfo& info, std::size_t frame_idx, const EvalAttrs& resolved)
{
    const RenderFrame& frame      = m_frames[frame_idx];
    const std::string_view source = frame.source;
    const SourceLoc loc { frame.file_name, frame.base_line };

    if (!m_ctx.allow_exec) {
        return std::unexpected(format_error(loc, info.open_tag, source,
            "<wm-exec> is disabled (--no-exec).",
            "Remove --no-exec to allow build-time command execution."));
    }

    const auto cmd_val = resolved.find("cmd");
    if (!cmd_val.has_value() || cmd_val->empty()) {
        return std::unexpected(format_error(loc, info.open_tag, source,
            "<wm-exec> is missing the required 'cmd' attribute.",
            "Pass a shell command, e.g. <wm-exec cmd=\"git rev-parse --short "
            "HEAD\" />."));
    }

    const auto fallback   = find_attribute(info.open_tag, source, "default");
    const auto esc_attr   = find_attribute(info.open_tag, source, "escape");
    const auto strip_attr = find_attribute(info.open_tag, source, "strip");
    const auto trim_attr  = find_attribute(info.open_tag, source, "trim");
    const auto cached_res = validate_uint_attr(info.open_tag, source, loc,
        "wm-exec", "cached", 0, std::size_t { 315360000 }, 0);
    if (!cached_res) {
        return std::unexpected(cached_res.error());
    }

    const EscapeMode mode = (esc_attr.has_value() && *esc_attr == "true")
        ? ESCAPE_HTML
        : ESCAPE_NONE;
    const bool trim_nl    = !trim_attr.has_value() || *trim_attr == "true";

    EnvList env;
    if (m_ctx.exec_env != nullptr) {
        env = *m_ctx.exec_env;
    } else if (m_ctx.dotenv != nullptr) {
        for (const auto& [k, v] : *m_ctx.dotenv) {
            if (!get_env(k).has_value()) {
                env.emplace_back(k, v);
            }
        }
    }
    if (const MarkdownDoc* doc = m_scopes[frame.scope_id].active_doc;
        doc != nullptr) {
        if (!doc->url.empty()) {
            env.emplace_back("WMAKE_URL", doc->url);
        }
        if (!doc->slug.empty()) {
            env.emplace_back("WMAKE_SLUG", doc->slug);
        }
    }

    auto res = exec_shell_cached(*cmd_val, m_ctx.input_dir, env,
        m_ctx.input_dir / ".wmake-cache", *cached_res, m_ctx.offline);
    if (!res) {
        if (fallback.has_value()) {
            append_escaped(out(), *fallback, mode);
            return { };
        }
        return std::unexpected(format_error(loc, info.open_tag, source,
            std::format("<wm-exec> failed for '{}': {}", *cmd_val, res.error()),
            "Fix the command or add default=\"...\" as a fallback."));
    }

    std::string_view body = *res;
    if (strip_attr.has_value() && *strip_attr == "frontmatter") {
        body = parse_frontmatter(body).body;
    }
    if (trim_nl) {
        while (!body.empty() && (body.back() == '\n' || body.back() == '\r')) {
            body.remove_suffix(1);
        }
    }

    append_escaped(out(), body, mode);
    return { };
}

std::expected<void, std::string> TemplateVm::handle_exec(
    const TagInfo& info, std::size_t frame_idx)
{
    const RenderFrame& frame      = m_frames[frame_idx];
    const std::string_view source = frame.source;
    const SourceLoc loc { frame.file_name, frame.base_line };
    if (auto res = validate_allowed_attrs(
            info.open_tag, source, loc, "wm-exec", EXEC_ATTRS);
        !res) {
        return res;
    }
    if (auto res
        = validate_bool_attr(info.open_tag, source, loc, "wm-exec", "escape");
        !res) {
        return res;
    }
    if (auto res
        = validate_bool_attr(info.open_tag, source, loc, "wm-exec", "trim");
        !res) {
        return res;
    }
    if (const auto strip_attr = find_attribute(info.open_tag, source, "strip");
        strip_attr.has_value() && *strip_attr != "frontmatter") {
        return std::unexpected(format_error(loc, info.open_tag, source,
            std::format(
                "Invalid value '{}' for 'strip' on <wm-exec>.", *strip_attr),
            "Expected strip=\"frontmatter\"."));
    }
    return eval_attrs_then(frame_idx, info.open_tag,
        [this, info, frame_idx](const EvalAttrs& resolved) {
            return finish_exec(info, frame_idx, resolved);
        });
}

std::expected<std::string, std::string> TemplateVm::run()
{
    while (!m_frames.empty()) {
        const std::size_t frame_idx = m_frames.size() - 1;
        RenderFrame& frame          = m_frames[frame_idx];

        if (frame.capture_output && !frame.capture_started) {
            frame.capture_started = true;
            m_output_stack.emplace_back();
        }

        if (frame.nodes.empty()) {
            flush_verbatim(
                frame, static_cast<std::uint32_t>(frame.source.size()));
            if (frame.wrap_quote != '\0') {
                out().push_back(frame.wrap_quote);
            }

            std::string captured;
            if (frame.capture_output) {
                captured = std::move(m_output_stack.back());
                m_output_stack.pop_back();
            }
            auto cb = std::move(frame.on_complete);
            m_frames.pop_back();
            if (cb) {
                if (auto res = cb(std::move(captured)); !res) {
                    return std::unexpected(std::move(res.error()));
                }
            }
            continue;
        }

        const TSNode node = frame.nodes.back();
        frame.nodes.pop_back();

        const std::uint32_t start   = ts_node_start_byte(node);
        const std::uint32_t end     = ts_node_end_byte(node);
        const std::string_view type = ts_node_type(node);
        const SourceLoc loc { frame.file_name, frame.base_line };

        if (type == "element") {
            const TagInfo info = inspect_element(node, frame.source);
            const TagKind kind = classify_tag(info.name);

            if (kind == TAG_NONE && info.name.starts_with("wm-")) {
                const auto suggestion = closest_match(info.name, ALL_WM_TAGS);
                std::string msg = std::format("Unknown tag <{}>.", info.name);
                if (suggestion.has_value()) {
                    msg.append(std::format(" Did you mean <{}>?", *suggestion));
                }
                return std::unexpected(format_error(loc, info.open_tag,
                    frame.source, msg,
                    std::format("Valid tags: {}.", join_names(ALL_WM_TAGS))));
            }
            if (kind == TAG_ELSE) {
                return std::unexpected(format_error(loc, info.open_tag,
                    frame.source, "<wm-else> can only be used inside <wm-if>.",
                    "Place <wm-else>...</wm-else> directly inside a "
                    "<wm-if> block."));
            }
            if (kind == TAG_SLOT) {
                return std::unexpected(
                    format_error(loc, info.open_tag, frame.source,
                        "<wm-slot> can only be used directly inside <wm-comp>.",
                        "Place <wm-slot name=\"...\">...</wm-slot> as a "
                        "direct child of <wm-comp>."));
            }

            if (kind != TAG_NONE) {
                flush_verbatim(frame, start);
                frame.cursor = end;

                switch (kind) {
                case TAG_MD:
                    if (auto res = validate_allowed_attrs(info.open_tag,
                            frame.source, loc, "wm-md", NO_ATTRS);
                        !res) {
                        return std::unexpected(std::move(res.error()));
                    }
                    if (const MarkdownDoc* doc
                        = m_scopes[frame.scope_id].active_doc;
                        doc != nullptr) {
                        out().append(doc->html);
                        if (doc->has_highlighted_code) {
                            m_needs_syntax_css = true;
                        }
                    }
                    break;
                case TAG_TOC:
                    if (auto res = emit_toc(out(), m_scopes[frame.scope_id],
                            info.open_tag, frame.source, loc);
                        !res) {
                        return std::unexpected(std::move(res.error()));
                    }
                    break;
                case TAG_META:
                    if (auto res
                        = emit_meta_lookup(out(), m_scopes[frame.scope_id],
                            info.open_tag, frame.source, loc, frame.escape_mode,
                            m_ctx.warnings);
                        !res) {
                        return std::unexpected(std::move(res.error()));
                    }
                    break;
                case TAG_GETENV:
                    if (auto res = emit_env_lookup(out(), info.open_tag,
                            frame.source, loc, frame.escape_mode, m_ctx.dotenv,
                            m_ctx.warnings);
                        !res) {
                        return std::unexpected(std::move(res.error()));
                    }
                    break;
                case TAG_FETCH:
                    if (auto res = handle_fetch(info, frame_idx); !res) {
                        return std::unexpected(std::move(res.error()));
                    }
                    break;
                case TAG_EXEC:
                    if (auto res = handle_exec(info, frame_idx); !res) {
                        return std::unexpected(std::move(res.error()));
                    }
                    break;
                case TAG_COMP_BODY: {
                    if (auto res = validate_allowed_attrs(info.open_tag,
                            frame.source, loc, "wm-comp-body", SLOT_ATTRS);
                        !res) {
                        return std::unexpected(std::move(res.error()));
                    }
                    const auto slot_name
                        = find_attribute(info.open_tag, frame.source, "name");
                    const auto& cur_scope = m_scopes[frame.scope_id];
                    FrameScope slot_scope = cur_scope.slot_asset_scope;
                    if (frame.asset_scope.in_head
                        || has_ancestor_tag(node, frame.source, "head")) {
                        slot_scope.in_head = true;
                    }
                    const EscapeMode escape_mode = frame.escape_mode;
                    if (slot_name.has_value() && !slot_name->empty()) {
                        const auto it = cur_scope.named_slots.find(*slot_name);
                        if (it != cur_scope.named_slots.end()
                            && !it->second.html.empty()) {
                            m_frames.push_back(make_frame(it->second.html,
                                cur_scope.slot_scope, cur_scope.slot_file,
                                it->second.base_line, '\0', escape_mode,
                                std::move(slot_scope)));
                        }
                    } else if (!cur_scope.slot_html.empty()) {
                        m_frames.push_back(make_frame(cur_scope.slot_html,
                            cur_scope.slot_scope, cur_scope.slot_file,
                            cur_scope.slot_base_line, '\0', escape_mode,
                            std::move(slot_scope)));
                    }
                    break;
                }
                case TAG_IF:
                    if (auto res = handle_if(node, info, frame_idx); !res) {
                        return std::unexpected(std::move(res.error()));
                    }
                    break;
                case TAG_COMP:
                    if (auto res = handle_comp(node, info, frame_idx); !res) {
                        return std::unexpected(std::move(res.error()));
                    }
                    break;
                case TAG_ITER:
                    if (auto res = handle_iter(node, info, frame_idx); !res) {
                        return std::unexpected(std::move(res.error()));
                    }
                    break;
                case TAG_EMIT:
                    if (auto res = handle_emit(node, info, frame_idx); !res) {
                        return std::unexpected(std::move(res.error()));
                    }
                    break;
                default: break;
                }
                continue;
            }
        }

        if (frame.escape_mode == ESCAPE_HTML && frame.wrap_quote == '\0'
            && type == "style_element"
            && !has_ancestor_tag(node, frame.source, "svg")) {
            flush_verbatim(frame, start);
            frame.cursor = end;
            handle_style_element(node, frame_idx);
            continue;
        }

        if (frame.escape_mode == ESCAPE_HTML && frame.wrap_quote == '\0'
            && type == "script_element") {
            const TagInfo sinfo = inspect_element(node, frame.source);
            if (is_executable_script_type(sinfo.open_tag, frame.source)) {
                flush_verbatim(frame, start);
                frame.cursor = end;
                if (auto res = handle_script_element(node, frame_idx); !res) {
                    return std::unexpected(std::move(res.error()));
                }
                continue;
            }
        }

        if ((frame.asset_scope.stamp_scope || frame.asset_scope.stamp_root)
            && !frame.asset_scope.id.empty() && (type == ">" || type == "/>")) {
            const TSNode parent = ts_node_parent(node);
            if (!ts_node_is_null(parent)) {
                const std::string_view pt = ts_node_type(parent);
                if (pt == "start_tag" || pt == "self_closing_tag") {
                    const TSNode elem = ts_node_parent(parent);
                    if (!ts_node_is_null(elem)
                        && std::string_view(ts_node_type(elem)) == "element") {
                        const TagInfo einfo
                            = inspect_element(elem, frame.source);
                        if (!is_non_visual_tag(einfo.name)) {
                            flush_verbatim(frame, start);
                            if (frame.asset_scope.stamp_scope) {
                                out().append(" data-wm-");
                                out().append(frame.asset_scope.id);
                            }
                            if (frame.asset_scope.stamp_root
                                && frame.asset_scope.at_root_level
                                && !has_visual_html_ancestor(
                                    elem, frame.source)) {
                                out().append(" data-wm-");
                                out().append(frame.asset_scope.id);
                                out().append("-root");
                            }
                            frame.cursor = start;
                        }
                    }
                }
            }
        }

        if (type == "quoted_attribute_value") {
            const std::string_view raw = ts_node_text(node, frame.source);
            if (raw.size() >= 2 && raw.contains(WM_TAG_PREFIX)) {
                const std::string_view inner = raw.substr(1, raw.size() - 2);
                if (const auto bad_tag = extract_unclosed_wm_tag(inner);
                    bad_tag.has_value()) {
                    return std::unexpected(format_error(loc, node, frame.source,
                        std::format("Unclosed <{}> tag inside attribute value "
                                    "(likely a quote collision).",
                            *bad_tag),
                        std::format(
                            "Use single quotes inside double-quoted "
                            "attributes (or escape inner quotes as \\\" "
                            "/ \\'), e.g. attr=\"...<{} ...>...\".",
                            *bad_tag)));
                }
                flush_verbatim(frame, start);
                frame.cursor     = end;
                const char quote = raw.front();
                const std::uint32_t bl
                    = frame.base_line + ts_node_start_point(node).row;
                const std::size_t scope_id   = frame.scope_id;
                const std::string file_name  = frame.file_name;
                const EscapeMode escape_mode = frame.escape_mode;
                std::string inner_str = unmask_escaped_wm_attr_quotes(inner);
                out().push_back(quote);
                m_frames.push_back(make_frame(std::move(inner_str), scope_id,
                    file_name, bl, quote, escape_mode));
                continue;
            }
        }

        if (type == "raw_text") {
            const std::string_view raw = ts_node_text(node, frame.source);
            if (raw.contains(WM_TAG_PREFIX)) {
                flush_verbatim(frame, start);
                frame.cursor = end;
                const std::uint32_t bl
                    = frame.base_line + ts_node_start_point(node).row;
                const std::size_t scope_id   = frame.scope_id;
                const std::string file_name  = frame.file_name;
                const EscapeMode escape_mode = frame.escape_mode;
                std::string raw_str(raw);
                m_frames.push_back(make_frame(std::move(raw_str), scope_id,
                    file_name, bl, '\0', escape_mode));
                continue;
            }
        }

        const std::uint32_t child_count = ts_node_child_count(node);
        for (std::uint32_t i = child_count; i > 0; --i) {
            frame.nodes.push_back(ts_node_child(node, i - 1));
        }
    }

    std::string result = std::move(m_output_stack.front());
    inject_hoisted_assets(result);
    return result;
}

std::expected<std::string, std::string> render_html_template(
    std::string_view html, const RenderContext& ctx)
{
    TemplateVm vm(ctx, true);

    RenderScope root_scope;
    root_scope.current_dir = ctx.current_dir;
    root_scope.active_doc  = ctx.active_doc;
    RenderFrame root_frame = make_frame(std::string(html), 0, ctx.source_name,
        ctx.base_line, '\0', ctx.escape_mode);
    root_frame.asset_scope = detect_file_scope(root_frame.tree.get(),
        root_frame.source, root_frame.file_name, ctx.escape_mode);
    vm.push_root(std::move(root_scope), std::move(root_frame));

    auto rendered = vm.run();
    if (!rendered) {
        return rendered;
    }

    for (EmitTask& task : vm.take_pending_emits()) {
        RenderContext emit_ctx = ctx;
        emit_ctx.current_dir   = task.scope.current_dir;
        emit_ctx.active_doc
            = task.page_doc.has_value() ? &(*task.page_doc) : nullptr;
        emit_ctx.escape_mode = task.escape_mode;
        emit_ctx.source_name = task.file_name;
        emit_ctx.base_line   = task.base_line;
        emit_ctx.pagination  = { };

        TemplateVm emit_vm(emit_ctx, false);

        RenderScope emit_scope = std::move(task.scope);
        emit_scope.active_doc  = emit_ctx.active_doc;
        RenderFrame emit_frame = make_frame(std::move(task.body_html), 0,
            task.file_name, task.base_line, '\0', task.escape_mode);
        emit_frame.asset_scope = detect_file_scope(emit_frame.tree.get(),
            emit_frame.source, emit_frame.file_name, task.escape_mode);
        emit_vm.push_root(std::move(emit_scope), std::move(emit_frame));

        auto emit_res = emit_vm.run();
        if (!emit_res) {
            return std::unexpected(std::move(emit_res.error()));
        }
        if (ctx.emitted != nullptr) {
            ctx.emitted->add(EmittedFile { std::move(task.logical_rel),
                std::move(task.out_rel), std::move(*emit_res) });
        }
    }

    return rendered;
}

} // namespace wm
