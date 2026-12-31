#include "core/json.h"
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
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wm {

namespace {

    std::expected<SortMissingMode, std::string> parse_missing_mode(
        TSNode open_tag, std::string_view source, const SourceLoc& loc)
    {
        const auto attr = find_attribute(open_tag, source, "missing");
        if (!attr.has_value() || attr->empty()) {
            return MISSING_WARN;
        }
        if (const auto parsed = classify_missing_mode(*attr);
            parsed.has_value()) {
            return *parsed;
        }
        const auto suggestion = closest_match(*attr, ITER_MISSING_MODES);
        std::string msg       = std::format(
            "Invalid value '{}' for 'missing' on <wm-iter>.", *attr);
        if (suggestion.has_value()) {
            msg.append(std::format(" Did you mean '{}'?", *suggestion));
        }
        return std::unexpected(format_error(loc, open_tag, source, msg,
            std::format(
                "Expected one of: {}.", join_names(ITER_MISSING_MODES))));
    }

} // namespace

std::expected<void, std::string> TemplateVm::finish_iter_split(TSNode node,
    const TagInfo& info, std::size_t frame_idx, const EvalAttrs& resolved)
{
    const RenderFrame& frame      = m_frames[frame_idx];
    const std::string_view source = frame.source;
    const SourceLoc loc { frame.file_name, frame.base_line };

    const auto limit_res = validate_uint_attr(info.open_tag, source, loc,
        "wm-iter", "limit", 0, std::size_t { 1000000 }, 0);
    if (!limit_res) {
        return std::unexpected(limit_res.error());
    }
    const auto require_res = validate_uint_attr(info.open_tag, source, loc,
        "wm-iter", "require", 0, std::size_t { 1000000 }, 0);
    if (!require_res) {
        return std::unexpected(require_res.error());
    }

    const auto key_val = resolved.find("key");
    if (!key_val.has_value() || key_val->empty()) {
        return std::unexpected(format_error(loc, info.open_tag, source,
            "<wm-iter type=\"split\"> is missing the required 'key' attribute.",
            "Provide the metadata key to split, e.g. <wm-iter "
            "type=\"split\" key=\"tags\">...</wm-iter>."));
    }

    std::string_view sort_attr;
    if (const auto sit = resolved.find("sort");
        sit.has_value() && !sit->empty()) {
        sort_attr = *sit;
        if (!std::ranges::contains(ITER_SPLIT_SORTS, sort_attr)) {
            const auto suggestion = closest_match(sort_attr, ITER_SPLIT_SORTS);
            std::string msg       = std::format(
                "Invalid sort '{}' on <wm-iter type=\"split\">.", sort_attr);
            if (suggestion.has_value()) {
                msg.append(std::format(" Did you mean '{}'?", *suggestion));
            }
            return std::unexpected(format_error(loc, info.open_tag, source, msg,
                std::format(
                    "Expected one of: {}.", join_names(ITER_SPLIT_SORTS))));
        }
    }

    if (!info.close_tag.has_value()) {
        if (const auto err = check_subtree_attr_wm_error(node, source, loc);
            err.has_value()) {
            return std::unexpected(*err);
        }
        return std::unexpected(format_error(loc, info.open_tag, source,
            "<wm-iter> has no closing </wm-iter> tag.",
            "Place repeated content between <wm-iter ...> and </wm-iter>."));
    }
    const std::uint32_t body_start = ts_node_end_byte(info.open_tag);
    const std::uint32_t body_end   = ts_node_start_byte(*info.close_tag);
    if (body_end < body_start) {
        return { };
    }

    const std::string_view sep = resolved.find("sep").value_or(",");

    const RenderScope& cur_scope = m_scopes[frame.scope_id];
    std::optional<std::string_view> raw_val;
    if (const auto cit = cur_scope.comp_meta.find(*key_val);
        cit != cur_scope.comp_meta.end()) {
        raw_val = cit->second;
    } else if (cur_scope.active_doc != nullptr) {
        if (const auto pit = cur_scope.active_doc->meta.find(*key_val);
            pit != cur_scope.active_doc->meta.end()) {
            raw_val = pit->second;
        }
    }

    std::vector<GroupEntry> items;
    if (raw_val.has_value() && !raw_val->empty()) {
        for (const std::string& part : split_delimited(*raw_val, sep)) {
            items.push_back(GroupEntry { part, slugify(part), 1 });
        }
    }

    if (sort_attr == "value") {
        std::ranges::stable_sort(
            items, [](const GroupEntry& a, const GroupEntry& b) {
                return natural_compare(a.value, b.value) < 0;
            });
    } else if (sort_attr == "-value") {
        std::ranges::stable_sort(
            items, [](const GroupEntry& a, const GroupEntry& b) {
                return natural_compare(a.value, b.value) > 0;
            });
    } else if (sort_attr == "slug") {
        std::ranges::stable_sort(
            items, [](const GroupEntry& a, const GroupEntry& b) {
                return a.slug < b.slug;
            });
    } else if (sort_attr == "-slug") {
        std::ranges::stable_sort(
            items, [](const GroupEntry& a, const GroupEntry& b) {
                return a.slug > b.slug;
            });
    }

    if (*require_res > 0 && items.size() < *require_res) {
        return std::unexpected(format_error(loc, info.open_tag, source,
            std::format("<wm-iter type=\"split\"> matched {} item{}, but "
                        "require=\"{}\" was specified.",
                items.size(), items.size() == 1 ? "" : "s", *require_res),
            "Check the metadata key or lower require=\"...\"."));
    }

    if (*limit_res > 0 && items.size() > *limit_res) {
        items.resize(*limit_res);
    }

    const std::uint32_t body_line
        = frame.base_line + ts_node_end_point(info.open_tag).row;
    const std::string body(source.data() + body_start, body_end - body_start);
    const std::size_t base_scope_id = frame.scope_id;
    const std::string file_name     = frame.file_name;
    const EscapeMode escape_mode    = frame.escape_mode;
    const FrameScope child_scope    = inherit_frame_scope(frame, node);

    const std::size_t total = items.size();
    for (std::size_t rev = total; rev > 0; --rev) {
        const std::size_t idx         = rev - 1;
        const GroupEntry& item        = items[idx];
        RenderScope iter_scope        = m_scopes[base_scope_id];
        iter_scope.comp_meta["value"] = item.value;
        iter_scope.comp_meta["slug"]  = item.slug;
        bind_loop_meta(iter_scope.comp_meta, idx, total);
        const std::size_t iter_id = m_scopes.size();
        m_scopes.push_back(std::move(iter_scope));
        m_frames.push_back(make_frame(body, iter_id, file_name, body_line, '\0',
            escape_mode, child_scope));
    }
    return { };
}

std::expected<void, std::string> TemplateVm::finish_iter_json(TSNode node,
    const TagInfo& info, std::size_t frame_idx, const EvalAttrs& resolved)
{
    const RenderFrame& frame      = m_frames[frame_idx];
    const std::string_view source = frame.source;
    const SourceLoc loc { frame.file_name, frame.base_line };

    const auto limit_res = validate_uint_attr(info.open_tag, source, loc,
        "wm-iter", "limit", 0, std::size_t { 1000000 }, 0);
    if (!limit_res) {
        return std::unexpected(limit_res.error());
    }
    const auto require_res = validate_uint_attr(info.open_tag, source, loc,
        "wm-iter", "require", 0, std::size_t { 1000000 }, 0);
    if (!require_res) {
        return std::unexpected(require_res.error());
    }
    const auto cached_res = validate_uint_attr(info.open_tag, source, loc,
        "wm-iter", "cached", 0, std::size_t { 315360000 }, 0);
    if (!cached_res) {
        return std::unexpected(cached_res.error());
    }
    const auto missing_res = parse_missing_mode(info.open_tag, source, loc);
    if (!missing_res) {
        return std::unexpected(missing_res.error());
    }
    const SortMissingMode missing_mode = *missing_res;

    if (!info.close_tag.has_value()) {
        if (const auto err = check_subtree_attr_wm_error(node, source, loc);
            err.has_value()) {
            return std::unexpected(*err);
        }
        return std::unexpected(format_error(loc, info.open_tag, source,
            "<wm-iter> has no closing </wm-iter> tag.",
            "Place repeated content between <wm-iter ...> and </wm-iter>."));
    }

    const std::uint32_t body_start = ts_node_end_byte(info.open_tag);
    const std::uint32_t body_end   = ts_node_start_byte(*info.close_tag);
    if (body_end < body_start) {
        return { };
    }

    std::shared_ptr<const JsonValue> root_owner;
    const JsonValue* base_val = nullptr;

    const auto src_val = resolved.find("src");
    if (src_val.has_value() && !src_val->empty()) {
        HttpHeaders headers;
        if (const auto hval = resolved.find("headers");
            hval.has_value() && !hval->empty()) {
            auto parsed_h = parse_http_headers(*hval);
            if (!parsed_h) {
                return std::unexpected(format_error(loc, info.open_tag, source,
                    std::format("<wm-iter type=\"json\"> {}", parsed_h.error()),
                    "Pass semicolon-separated 'Name: Value' pairs, e.g. "
                    "headers=\"Accept: application/vnd.github+json\"."));
            }
            headers = std::move(*parsed_h);
        }
        const std::span<const std::filesystem::path> extra_roots
            = m_ctx.extra_roots != nullptr
            ? std::span<const std::filesystem::path>(*m_ctx.extra_roots)
            : std::span<const std::filesystem::path> { };

        auto fetched = load_resource_text(*src_val, m_ctx.input_dir, loc,
            info.open_tag, source, "wm-iter", *cached_res, m_ctx.offline,
            headers, extra_roots);
        if (!fetched) {
            if (fetched.error().contains("escapes the site root directory")) {
                return std::unexpected(std::move(fetched.error()));
            }
            return std::unexpected(format_error(loc, info.open_tag, source,
                std::format("<wm-iter type=\"json\"> failed to load '{}': {}",
                    *src_val, fetched.error()),
                "Check the JSON file path or URL."));
        }
        auto parsed = parse_json(*fetched);
        if (!parsed) {
            return std::unexpected(format_error(loc, info.open_tag, source,
                std::format("<wm-iter type=\"json\"> failed to parse '{}': {}",
                    *src_val, parsed.error()),
                "Ensure the source contains valid JSON."));
        }
        root_owner = std::make_shared<const JsonValue>(std::move(*parsed));
        base_val   = root_owner.get();
    } else {
        const auto& cur_scope = m_scopes[frame.scope_id];
        if (cur_scope.active_json == nullptr) {
            return std::unexpected(format_error(loc, info.open_tag, source,
                "<wm-iter type=\"json\"> is missing the required 'src' "
                "attribute.",
                "Pass src=\"data/items.json\" (or nest inside an outer "
                "<wm-iter type=\"json\"> with key=\"...\")."));
        }
        root_owner = cur_scope.json_root;
        base_val   = cur_scope.active_json;
    }

    const JsonValue* target_val = base_val;
    const auto key_val          = resolved.find("key");
    if (key_val.has_value() && !key_val->empty()) {
        target_val = resolve_json_path(base_val, *key_val);
        if (target_val == nullptr || target_val->kind == JsonValue::JSON_NULL) {
            if (*require_res > 0) {
                return std::unexpected(format_error(loc, info.open_tag, source,
                    std::format("<wm-iter type=\"json\"> key '{}' is missing "
                                "or null, but require=\"{}\" was specified.",
                        *key_val, *require_res),
                    "Check the JSON source or lower require=\"...\"."));
            }
            return { };
        }
        if (target_val->kind != JsonValue::JSON_ARRAY) {
            return std::unexpected(format_error(loc, info.open_tag, source,
                std::format(
                    "JSON value at key '{}' is not an array.", *key_val),
                "Point key=\"...\" at a JSON array field."));
        }
    } else if (target_val->kind != JsonValue::JSON_ARRAY) {
        return std::unexpected(format_error(loc, info.open_tag, source,
            "JSON root is not an array.",
            "Pass key=\"...\" to select a nested array field."));
    }

    auto filter_res = parse_iter_filter(info.open_tag, source, loc, resolved);
    if (!filter_res) {
        return std::unexpected(std::move(filter_res.error()));
    }
    const IterFilter& filter = *filter_res;

    std::vector<const JsonValue*> items;
    items.reserve(target_val->array_val.size());
    for (const JsonValue& elem : target_val->array_val) {
        if (filter.active()) {
            std::optional<std::string> actual_str;
            if (filter.key == "value") {
                actual_str = json_scalar_to_string(elem);
            } else if (const JsonValue* fv
                = resolve_json_path(&elem, filter.key);
                fv != nullptr) {
                if (fv->kind == JsonValue::JSON_ARRAY) {
                    std::string joined;
                    for (const JsonValue& arr_elem : fv->array_val) {
                        const auto s = json_scalar_to_string(arr_elem);
                        if (s.has_value()) {
                            if (!joined.empty()) {
                                joined.append(
                                    filter.sep.empty() ? "," : filter.sep);
                            }
                            joined.append(*s);
                        }
                    }
                    if (!joined.empty()) {
                        actual_str = std::move(joined);
                    }
                } else {
                    actual_str = json_scalar_to_string(*fv);
                }
            }
            const std::optional<std::string_view> actual_sv
                = actual_str.has_value()
                ? std::optional<std::string_view>(*actual_str)
                : std::nullopt;
            if (!eval_if_cond(
                    filter.cond, actual_sv, filter.value, filter.sep)) {
                continue;
            }
        }
        items.push_back(&elem);
    }

    const auto sort_val = resolved.find("sort");
    if (sort_val.has_value() && !sort_val->empty()) {
        const std::string_view sort_attr = *sort_val;
        const bool descending            = sort_attr.front() == '-';
        const std::string_view sort_key
            = descending ? sort_attr.substr(1) : sort_attr;

        auto extract_key
            = [&](const JsonValue* elem) -> std::optional<std::string> {
            if (sort_key == "value") {
                return json_scalar_to_string(*elem);
            }
            const JsonValue* fv = resolve_json_path(elem, sort_key);
            return fv != nullptr ? json_scalar_to_string(*fv) : std::nullopt;
        };

        if (missing_mode == MISSING_SKIP) {
            std::erase_if(items, [&](const JsonValue* elem) {
                const auto v = extract_key(elem);
                return !v.has_value() || v->empty();
            });
        } else if (missing_mode == MISSING_WARN) {
            std::size_t missing = 0;
            for (const JsonValue* elem : items) {
                const auto v = extract_key(elem);
                if (!v.has_value() || v->empty()) {
                    ++missing;
                }
            }
            if (missing > 0 && !items.empty() && m_ctx.warnings != nullptr) {
                m_ctx.warnings->push_back(std::format(
                    "{}: sort key '{}' is missing on {}/{} matched items (pass "
                    "missing=\"last\" to silence)",
                    format_loc(loc, info.open_tag), sort_key, missing,
                    items.size()));
            }
        }

        const bool missing_first = (missing_mode == MISSING_FIRST);
        std::ranges::stable_sort(
            items, [&](const JsonValue* a, const JsonValue* b) {
                const auto va    = extract_key(a);
                const auto vb    = extract_key(b);
                const bool has_a = va.has_value() && !va->empty();
                const bool has_b = vb.has_value() && !vb->empty();
                if (has_a != has_b) {
                    return missing_first ? !has_a : has_a;
                }
                if (!has_a) {
                    return false;
                }
                const int cmp = natural_compare(*va, *vb);
                return descending ? (cmp > 0) : (cmp < 0);
            });
    }

    if (*require_res > 0 && items.size() < *require_res) {
        return std::unexpected(format_error(loc, info.open_tag, source,
            std::format("<wm-iter type=\"json\"> matched {} item{}, but "
                        "require=\"{}\" was specified.",
                items.size(), items.size() == 1 ? "" : "s", *require_res),
            "Check the JSON data, filter, or lower require=\"...\"."));
    }

    if (*limit_res > 0 && items.size() > *limit_res) {
        items.resize(*limit_res);
    }

    const std::uint32_t body_line
        = frame.base_line + ts_node_end_point(info.open_tag).row;
    const std::string body(source.data() + body_start, body_end - body_start);
    const std::size_t base_scope_id = frame.scope_id;
    const std::string file_name     = frame.file_name;
    const EscapeMode escape_mode    = frame.escape_mode;
    const FrameScope child_scope    = inherit_frame_scope(frame, node);

    const std::size_t total = items.size();
    for (std::size_t rev = total; rev > 0; --rev) {
        const std::size_t idx  = rev - 1;
        const JsonValue* item  = items[idx];
        RenderScope iter_scope = m_scopes[base_scope_id];
        iter_scope.json_root   = root_owner;
        iter_scope.active_json = item;
        flatten_json_item(*item, iter_scope.comp_meta);
        bind_loop_meta(iter_scope.comp_meta, idx, total);
        const std::size_t iter_id = m_scopes.size();
        m_scopes.push_back(std::move(iter_scope));
        m_frames.push_back(make_frame(body, iter_id, file_name, body_line, '\0',
            escape_mode, child_scope));
    }
    return { };
}

std::expected<void, std::string> TemplateVm::finish_iter_files(TSNode node,
    const TagInfo& info, std::size_t frame_idx, const EvalAttrs& resolved)
{
    const RenderFrame& frame      = m_frames[frame_idx];
    const std::string_view source = frame.source;
    const SourceLoc loc { frame.file_name, frame.base_line };

    if (auto res = validate_uint_attr(
            info.open_tag, source, loc, "wm-iter", "depth", 0, 64, 1);
        !res) {
        return std::unexpected(res.error());
    }
    const auto limit_res = validate_uint_attr(info.open_tag, source, loc,
        "wm-iter", "limit", 0, std::size_t { 1000000 }, 0);
    if (!limit_res) {
        return std::unexpected(limit_res.error());
    }
    const auto require_res = validate_uint_attr(info.open_tag, source, loc,
        "wm-iter", "require", 0, std::size_t { 1000000 }, 0);
    if (!require_res) {
        return std::unexpected(require_res.error());
    }
    const auto per_page_res = validate_uint_attr(info.open_tag, source, loc,
        "wm-iter", "paginate", 1, std::size_t { 1000000 }, 0);
    if (!per_page_res) {
        return std::unexpected(per_page_res.error());
    }
    const auto missing_res = parse_missing_mode(info.open_tag, source, loc);
    if (!missing_res) {
        return std::unexpected(missing_res.error());
    }
    const SortMissingMode missing_mode = *missing_res;

    auto filter_res = parse_iter_filter(info.open_tag, source, loc, resolved);
    if (!filter_res) {
        return std::unexpected(std::move(filter_res.error()));
    }
    const IterFilter& filter = *filter_res;

    if (!info.close_tag.has_value()) {
        if (const auto err = check_subtree_attr_wm_error(node, source, loc);
            err.has_value()) {
            return std::unexpected(*err);
        }
        return std::unexpected(format_error(loc, info.open_tag, source,
            "<wm-iter> has no closing </wm-iter> tag.",
            "Place repeated content between <wm-iter ...> and </wm-iter>."));
    }
    const std::uint32_t body_start = ts_node_end_byte(info.open_tag);
    const std::uint32_t body_end   = ts_node_start_byte(*info.close_tag);
    if (body_end < body_start) {
        return { };
    }

    const auto src_override = resolved.find("src");

    const std::uint32_t body_line
        = frame.base_line + ts_node_end_point(info.open_tag).row;
    const std::string body(source.data() + body_start, body_end - body_start);
    const std::size_t base_scope_id = frame.scope_id;
    const std::string file_name     = frame.file_name;
    const EscapeMode escape_mode    = frame.escape_mode;
    const FrameScope child_scope    = inherit_frame_scope(frame, node);

    const auto group_val = resolved.find("group");
    if (group_val.has_value() && !group_val->empty()) {
        std::string_view sort_attr;
        if (const auto sit = resolved.find("sort");
            sit.has_value() && !sit->empty()) {
            sort_attr = *sit;
            if (!std::ranges::contains(ITER_GROUP_SORTS, sort_attr)) {
                const auto suggestion
                    = closest_match(sort_attr, ITER_GROUP_SORTS);
                std::string msg = std::format(
                    "Invalid sort '{}' on grouped <wm-iter>.", sort_attr);
                if (suggestion.has_value()) {
                    msg.append(std::format(" Did you mean '{}'?", *suggestion));
                }
                return std::unexpected(
                    format_error(loc, info.open_tag, source, msg,
                        std::format("Expected one of: {}.",
                            join_names(ITER_GROUP_SORTS))));
            }
        }

        const std::string_view sep = resolved.find("sep").value_or(",");

        const auto docs_matched
            = select_iter_docs(m_ctx.docs, m_scopes[base_scope_id].current_dir,
                info.open_tag, source, filter, { }, src_override, &loc,
                m_ctx.warnings, false, m_ctx.phase, missing_mode);
        if (*require_res > 0) {
            const auto all_groups = group_iter_docs(
                docs_matched, *group_val, sep, sort_attr, *limit_res, { }, 0);
            if (all_groups.size() < *require_res) {
                return std::unexpected(format_error(loc, info.open_tag, source,
                    std::format("<wm-iter group=\"{}\"> matched {} group{}, "
                                "but require=\"{}\" was specified.",
                        *group_val, all_groups.size(),
                        all_groups.size() == 1 ? "" : "s", *require_res),
                    "Check the collection, filter, or lower require=\"...\"."));
            }
        }
        const auto groups = group_iter_docs(docs_matched, *group_val, sep,
            sort_attr, *limit_res, m_ctx.pagination, *per_page_res);
        if (groups.empty() && m_ctx.warnings != nullptr) {
            const std::string_view phase_root
                = (m_ctx.phase == RENDER_POST) ? "out/" : "src/pages/";
            m_ctx.warnings->push_back(std::format(
                "{}: <wm-iter group=\"{}\"> matched 0 groups (relative to {})",
                format_loc(loc, info.open_tag), *group_val, phase_root));
        }

        const std::size_t total = groups.size();
        for (std::size_t rev = total; rev > 0; --rev) {
            const std::size_t idx         = rev - 1;
            const GroupEntry& item        = groups[idx];
            RenderScope iter_scope        = m_scopes[base_scope_id];
            iter_scope.comp_meta["value"] = item.value;
            iter_scope.comp_meta["slug"]  = item.slug;
            iter_scope.comp_meta["item_count"]
                = std::to_string(item.item_count);
            bind_loop_meta(iter_scope.comp_meta, idx, total);
            const std::size_t iter_id = m_scopes.size();
            m_scopes.push_back(std::move(iter_scope));
            m_frames.push_back(make_frame(body, iter_id, file_name, body_line,
                '\0', escape_mode, child_scope));
        }
        return { };
    }

    if (*require_res > 0) {
        const auto all_matched
            = select_iter_docs(m_ctx.docs, m_scopes[base_scope_id].current_dir,
                info.open_tag, source, filter, { }, src_override, nullptr,
                nullptr, true, m_ctx.phase, missing_mode);
        if (all_matched.size() < *require_res) {
            return std::unexpected(format_error(loc, info.open_tag, source,
                std::format("<wm-iter> matched {} item{}, but require=\"{}\" "
                            "was specified.",
                    all_matched.size(), all_matched.size() == 1 ? "" : "s",
                    *require_res),
                "Check src, accept, where filter, or lower require=\"...\"."));
        }
    }

    const auto matched
        = select_iter_docs(m_ctx.docs, m_scopes[base_scope_id].current_dir,
            info.open_tag, source, filter, m_ctx.pagination, src_override, &loc,
            m_ctx.warnings, true, m_ctx.phase, missing_mode);

    const std::size_t total = matched.size();
    for (std::size_t rev = total; rev > 0; --rev) {
        const std::size_t idx  = rev - 1;
        RenderScope iter_scope = m_scopes[base_scope_id];
        iter_scope.active_doc  = matched[idx];
        iter_scope.comp_meta.erase("slug");
        iter_scope.comp_meta.erase("url");
        bind_loop_meta(iter_scope.comp_meta, idx, total);
        const std::size_t iter_id = m_scopes.size();
        m_scopes.push_back(std::move(iter_scope));
        m_frames.push_back(make_frame(body, iter_id, file_name, body_line, '\0',
            escape_mode, child_scope));
    }
    return { };
}

std::expected<void, std::string> TemplateVm::handle_iter(
    TSNode node, const TagInfo& info, std::size_t frame_idx)
{
    const RenderFrame& frame      = m_frames[frame_idx];
    const std::string_view source = frame.source;
    const SourceLoc loc { frame.file_name, frame.base_line };
    const auto type_attr = find_attribute(info.open_tag, source, "type");
    if (type_attr.has_value()) {
        if (*type_attr == "split") {
            if (auto res = validate_allowed_attrs(
                    info.open_tag, source, loc, "wm-iter", ITER_SPLIT_ATTRS);
                !res) {
                return res;
            }
            return eval_attrs_then(frame_idx, info.open_tag,
                [this, node, info, frame_idx](const EvalAttrs& resolved) {
                    return finish_iter_split(node, info, frame_idx, resolved);
                });
        }
        if (*type_attr == "json") {
            if (auto res = validate_allowed_attrs(
                    info.open_tag, source, loc, "wm-iter", ITER_JSON_ATTRS);
                !res) {
                return res;
            }
            return eval_attrs_then(frame_idx, info.open_tag,
                [this, node, info, frame_idx](const EvalAttrs& resolved) {
                    return finish_iter_json(node, info, frame_idx, resolved);
                });
        }
        if (*type_attr != "files") {
            return std::unexpected(format_error(loc, info.open_tag, source,
                std::format("Invalid type '{}' on <wm-iter>.", *type_attr),
                "Expected type=\"files\" (default), type=\"split\", or "
                "type=\"json\"."));
        }
    }

    if (auto res = validate_allowed_attrs(info.open_tag, source, loc, "wm-iter",
            ITER_FILE_ATTRS,
            "Allowed attributes for <wm-iter>: type, src, depth, "
            "accept, ignore, where, cond, value, group, sep, sort, missing, "
            "limit, paginate, require (use type=\"split\" or type=\"json\" "
            "for key).");
        !res) {
        return res;
    }
    return eval_attrs_then(frame_idx, info.open_tag,
        [this, node, info, frame_idx](const EvalAttrs& resolved) {
            return finish_iter_files(node, info, frame_idx, resolved);
        });
}

std::expected<void, std::string> TemplateVm::finish_emit(TSNode node,
    const TagInfo& info, std::size_t frame_idx, const EvalAttrs& resolved)
{
    const RenderFrame& frame      = m_frames[frame_idx];
    const std::string_view source = frame.source;
    const SourceLoc loc { frame.file_name, frame.base_line };

    if (!m_allow_emit) {
        return std::unexpected(format_error(loc, info.open_tag, source,
            "Nested <wm-emit> inside another <wm-emit> is not allowed.",
            "Use nested <wm-iter> loops with a single <wm-emit> to "
            "emit multi-level routes."));
    }

    if (!info.close_tag.has_value()) {
        if (const auto err = check_subtree_attr_wm_error(node, source, loc);
            err.has_value()) {
            return std::unexpected(*err);
        }
        return std::unexpected(format_error(loc, info.open_tag, source,
            "<wm-emit> has no closing </wm-emit> tag.",
            "Wrap the emitted document between <wm-emit ...> and </wm-emit>."));
    }

    const auto slug_val = resolved.find("slug");
    const auto path_val = resolved.find("path");
    const bool has_slug = slug_val.has_value() && !slug_val->empty();
    const bool has_path = path_val.has_value() && !path_val->empty();

    if (has_slug == has_path) {
        return std::unexpected(format_error(loc, info.open_tag, source,
            "<wm-emit> requires exactly one of 'slug' or 'path'.",
            "Pass slug=\"my-page\" for a clean HTML route or "
            "path=\"sub/file.xml\" for an exact output path."));
    }

    const std::filesystem::path& cur_dir = m_scopes[frame.scope_id].current_dir;
    std::filesystem::path logical_rel;
    std::filesystem::path out_rel;
    std::string emit_slug;

    if (has_slug) {
        if (!is_valid_slug(*slug_val)) {
            return std::unexpected(format_error(loc, info.open_tag, source,
                std::format("<wm-emit> has invalid slug '{}'.", *slug_val),
                "'slug' must be a single non-empty URL segment without "
                "'/' or '..'."));
        }
        emit_slug   = std::string(*slug_val);
        logical_rel = (cur_dir == ".")
            ? std::filesystem::path(emit_slug + ".html")
            : (cur_dir / (emit_slug + ".html"));
        out_rel     = clean_html_out_rel(logical_rel);
    } else {
        std::string_view raw_path = *path_val;
        const bool from_root      = !raw_path.empty()
            && (raw_path.front() == '/' || raw_path.front() == '\\');
        while (!raw_path.empty()
            && (raw_path.front() == '/' || raw_path.front() == '\\')) {
            raw_path.remove_prefix(1);
        }
        std::filesystem::path rel = from_root
            ? std::filesystem::path(raw_path)
            : (cur_dir == "." ? std::filesystem::path(raw_path)
                              : (cur_dir / raw_path));
        rel                       = rel.lexically_normal();

        if (!is_safe_rel_path(rel)) {
            return std::unexpected(format_error(loc, info.open_tag, source,
                std::format("<wm-emit> path '{}' escapes the output directory.",
                    *path_val),
                "Use a relative output path inside 'out/', e.g. "
                "path=\"feed.xml\" or path=\"/feeds/cpp.xml\"."));
        }
        logical_rel = rel;
        out_rel     = rel;
        emit_slug   = rel.stem().string();
    }

    const std::uint32_t body_start = ts_node_end_byte(info.open_tag);
    const std::uint32_t body_end   = ts_node_start_byte(*info.close_tag);
    if (body_end < body_start) {
        return { };
    }

    EmitTask task;
    task.logical_rel = logical_rel;
    task.out_rel     = out_rel;
    task.body_html.assign(source.data() + body_start, body_end - body_start);
    task.file_name   = frame.file_name;
    task.base_line   = frame.base_line + ts_node_end_point(info.open_tag).row;
    task.escape_mode = escape_mode_for_path(out_rel);
    task.scope       = m_scopes[frame.scope_id];
    task.scope.current_dir = cur_dir;

    MarkdownDoc doc;
    if (task.scope.active_doc != nullptr) {
        doc = *task.scope.active_doc;
    }
    doc.rel_path = logical_rel;
    doc.rel_dir  = normalize_rel_dir(logical_rel.parent_path());
    doc.out_rel  = out_rel;
    doc.filename = logical_rel.filename().string();
    doc.slug     = std::move(emit_slug);
    doc.url      = clean_out_url(out_rel);
    doc.meta.insert_or_assign("url", doc.url);
    doc.meta.insert_or_assign("slug", doc.slug);
    task.page_doc = std::move(doc);

    m_pending_emits.push_back(std::move(task));
    return { };
}

std::expected<void, std::string> TemplateVm::handle_emit(
    TSNode node, const TagInfo& info, std::size_t frame_idx)
{
    const RenderFrame& frame      = m_frames[frame_idx];
    const std::string_view source = frame.source;
    const SourceLoc loc { frame.file_name, frame.base_line };
    if (auto res = validate_allowed_attrs(
            info.open_tag, source, loc, "wm-emit", EMIT_ATTRS);
        !res) {
        return res;
    }
    return eval_attrs_then(frame_idx, info.open_tag,
        [this, node, info, frame_idx](const EvalAttrs& resolved) {
            return finish_emit(node, info, frame_idx, resolved);
        });
}

} // namespace wm
