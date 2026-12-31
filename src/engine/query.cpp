#include "core/json.h"
#include "core/util.h"
#include "engine/engine_internal.h"
#include "wmake.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace wm {

namespace {

    int compare_if_values(std::string_view a, std::string_view b) noexcept
    {
        std::int64_t ia = 0;
        std::int64_t ib = 0;
        const auto [pa, eca]
            = std::from_chars(a.data(), a.data() + a.size(), ia);
        const auto [pb, ecb]
            = std::from_chars(b.data(), b.data() + b.size(), ib);
        if (!a.empty() && !b.empty() && eca == std::errc { }
            && ecb == std::errc { } && pa == a.data() + a.size()
            && pb == b.data() + b.size()) {
            return ia < ib ? -1 : (ia > ib ? 1 : 0);
        }
        return natural_compare(a, b);
    }

    std::optional<std::size_t> relative_depth(
        const std::filesystem::path& base_dir,
        const std::filesystem::path& doc_dir)
    {
        const auto norm_base = normalize_rel_dir(base_dir);
        const auto norm_doc  = normalize_rel_dir(doc_dir);

        if (norm_base == norm_doc) {
            return 1;
        }

        if (norm_base == ".") {
            std::size_t depth = 1;
            for (const auto& part : norm_doc) {
                if (part == "..") {
                    return std::nullopt;
                }
                if (part != ".") {
                    ++depth;
                }
            }
            return depth;
        }

        const auto rel = norm_doc.lexically_relative(norm_base);
        if (rel.empty()) {
            return std::nullopt;
        }

        std::size_t depth = 1;
        for (const auto& part : rel) {
            if (part == "..") {
                return std::nullopt;
            }
            if (part != ".") {
                ++depth;
            }
        }
        return depth;
    }

    IterFilter parse_static_iter_filter(TSNode open_tag, std::string_view src)
    {
        IterFilter filter;
        const auto where_attr = find_attribute(open_tag, src, "where");
        if (!where_attr.has_value() || where_attr->empty()
            || where_attr->contains(WM_TAG_PREFIX)) {
            return filter;
        }
        const auto cond_attr = find_attribute(open_tag, src, "cond");
        const auto val_attr  = find_attribute(open_tag, src, "value");
        const auto sep_attr  = find_attribute(open_tag, src, "sep");

        if (val_attr.has_value() && val_attr->contains(WM_TAG_PREFIX)) {
            return filter;
        }
        filter.key = std::string(*where_attr);
        if (sep_attr.has_value()) {
            filter.sep = std::string(*sep_attr);
        }
        if (cond_attr.has_value() && !cond_attr->empty()) {
            filter.cond = classify_if_cond(*cond_attr);
        } else {
            filter.cond = val_attr.has_value() ? IF_COND_EQ : IF_COND_EXIST;
        }
        if (val_attr.has_value()) {
            filter.value = std::string(*val_attr);
        }
        return filter;
    }

    bool eval_contains(std::optional<std::string_view> actual,
        std::string_view expected, std::string_view sep)
    {
        if (!actual.has_value() || actual->empty()) {
            return false;
        }
        const std::string target_slug = slugify(expected);
        for (const std::string& item : split_delimited(*actual, sep)) {
            if (item == expected
                || (!target_slug.empty() && slugify(item) == target_slug)) {
                return true;
            }
        }
        return false;
    }

} // namespace

bool eval_if_cond(IfCond cond, std::optional<std::string_view> actual,
    std::string_view expected, std::string_view sep)
{
    switch (cond) {
    case IF_COND_EXIST: return actual.has_value() && !actual->empty();
    case IF_COND_EQ: return actual.value_or("") == expected;
    case IF_COND_NEQ: return actual.value_or("") != expected;
    case IF_COND_MATCH:
        return actual.has_value() && glob_match_any(expected, *actual);
    case IF_COND_NMATCH:
        return !actual.has_value() || !glob_match_any(expected, *actual);
    case IF_COND_CONTAINS: return eval_contains(actual, expected, sep);
    case IF_COND_NCONTAINS: return !eval_contains(actual, expected, sep);
    case IF_COND_GT:
        return actual.has_value() && !actual->empty()
            && compare_if_values(*actual, expected) > 0;
    case IF_COND_GTE:
        return actual.has_value() && !actual->empty()
            && compare_if_values(*actual, expected) >= 0;
    case IF_COND_LT:
        return actual.has_value() && !actual->empty()
            && compare_if_values(*actual, expected) < 0;
    case IF_COND_LTE:
        return actual.has_value() && !actual->empty()
            && compare_if_values(*actual, expected) <= 0;
    case IF_COND_NONE: return false;
    }
    return false;
}

std::optional<std::string> lookup_env_value(
    std::string_view key, const EnvMap* dotenv)
{
    if (auto val = get_env(key); val.has_value()) {
        return val;
    }
    if (dotenv != nullptr) {
        if (const auto it = dotenv->find(key); it != dotenv->end()) {
            return it->second;
        }
    }
    return std::nullopt;
}

std::optional<std::string> lookup_if_value(IfType source, IfCond cond,
    std::string_view key, const RenderScope& scope, const EnvMap* dotenv)
{
    if (source == IF_TYPE_SLOT) {
        std::string_view raw;
        if (key.empty()) {
            raw = scope.slot_html;
        } else if (const auto it = scope.named_slots.find(key);
            it != scope.named_slots.end()) {
            raw = it->second.html;
        }
        const std::string_view trimmed = trim_ws(raw);
        if (trimmed.empty()) {
            return std::nullopt;
        }
        return std::string(trimmed);
    }

    if (source == IF_TYPE_AUTO || source == IF_TYPE_COMP) {
        if (const auto it = scope.comp_meta.find(key);
            it != scope.comp_meta.end()) {
            return it->second;
        }
        if (cond == IF_COND_EXIST && scope.active_json != nullptr) {
            const JsonValue* jv = resolve_json_path(scope.active_json, key);
            if (jv != nullptr && jv->kind == JsonValue::JSON_ARRAY
                && !jv->array_val.empty()) {
                return std::to_string(jv->array_val.size());
            }
        }
        if (source == IF_TYPE_COMP) {
            return std::nullopt;
        }
    }

    if (source == IF_TYPE_AUTO || source == IF_TYPE_PAGE) {
        if (scope.active_doc == nullptr) {
            return std::nullopt;
        }
        if (const auto it = scope.active_doc->meta.find(key);
            it != scope.active_doc->meta.end()) {
            return it->second;
        }
        return std::nullopt;
    }

    if (source == IF_TYPE_ENV) {
        return lookup_env_value(key, dotenv);
    }

    return std::nullopt;
}

std::optional<std::string> normalize_comp_key(std::string_view raw)
{
    while (!raw.empty() && raw.front() == '/') {
        raw.remove_prefix(1);
    }
    if (raw.empty()) {
        return std::nullopt;
    }

    const auto norm = std::filesystem::path(raw).lexically_normal();
    if (!is_safe_rel_path(norm)) {
        return std::nullopt;
    }
    return norm.generic_string();
}

std::optional<std::pair<std::string, const std::string*>> resolve_component(
    const ComponentMap& components, std::string_view raw_src)
{
    const auto normalized = normalize_comp_key(raw_src);
    if (!normalized.has_value()) {
        return std::nullopt;
    }

    if (const auto it = components.find(*normalized); it != components.end()) {
        return std::make_pair(it->first, &it->second);
    }

    const std::filesystem::path p(*normalized);
    if (!p.has_extension()) {
        const std::string with_ext = *normalized + ".html";
        if (const auto it = components.find(with_ext); it != components.end()) {
            return std::make_pair(it->first, &it->second);
        }
    }

    return std::nullopt;
}

void bind_loop_meta(
    StringMap<std::string>& meta, std::size_t idx, std::size_t total)
{
    meta["index"]  = std::to_string(idx);
    meta["index1"] = std::to_string(idx + 1);
    meta["first"]  = (idx == 0) ? "true" : "false";
    meta["last"]   = (idx + 1 == total) ? "true" : "false";
    meta["count"]  = std::to_string(total);
}

std::size_t parse_size_attr(TSNode open_tag, std::string_view src,
    std::string_view attr_name, std::size_t fallback) noexcept
{
    const auto attr = find_attribute(open_tag, src, attr_name);
    if (!attr.has_value()) {
        return fallback;
    }
    std::size_t parsed = fallback;
    const auto [ptr, ec]
        = std::from_chars(attr->data(), attr->data() + attr->size(), parsed);
    if (ec == std::errc { } && ptr == attr->data() + attr->size()) {
        return parsed;
    }
    return fallback;
}

std::expected<IterFilter, std::string> parse_iter_filter(TSNode open_tag,
    std::string_view source, const SourceLoc& loc, const EvalAttrs& resolved)
{
    IterFilter filter;
    const auto where_val = resolved.find("where");
    const auto cond_val  = resolved.find("cond");
    const auto val_opt   = resolved.find("value");
    const auto sep_val   = resolved.find("sep");

    const bool has_where = where_val.has_value() && !where_val->empty();
    const bool has_cond  = cond_val.has_value() && !cond_val->empty();
    const bool has_val   = val_opt.has_value();

    if (!has_where) {
        if (has_cond || has_val) {
            return std::unexpected(format_error(loc, open_tag, source,
                "<wm-iter> 'cond'/'value' require the 'where' attribute.",
                "Pass where=\"<key>\" alongside cond and value, e.g. "
                "where=\"tags\" cond=\"contains\" value=\"cpp\"."));
        }
        return filter;
    }

    filter.key = std::string(*where_val);
    if (sep_val.has_value()) {
        filter.sep = std::string(*sep_val);
    }

    if (has_cond) {
        filter.cond = classify_if_cond(*cond_val);
        if (filter.cond == IF_COND_NONE) {
            return std::unexpected(format_error(loc, open_tag, source,
                std::format("<wm-iter> has unknown cond '{}'.", *cond_val),
                "Use cond=\"exist\", \"eq\", \"neq\", \"match\", \"nmatch\", "
                "\"contains\", \"ncontains\", \"gt\", \"gte\", \"lt\", or "
                "\"lte\"."));
        }
    } else {
        filter.cond = has_val ? IF_COND_EQ : IF_COND_EXIST;
    }

    if (filter.cond != IF_COND_EXIST && !has_val) {
        return std::unexpected(format_error(loc, open_tag, source,
            std::format(
                "<wm-iter> with cond=\"{}\" requires a 'value' attribute.",
                has_cond ? *cond_val : std::string_view("eq")),
            "Provide value=\"...\" to compare against."));
    }
    if (has_val) {
        filter.value = std::string(*val_opt);
    }
    return filter;
}

std::vector<const MarkdownDoc*> select_iter_docs(
    const std::vector<MarkdownDoc>& docs,
    const std::filesystem::path& current_dir, TSNode open_tag,
    std::string_view src, const IterFilter& filter, PaginationState pagination,
    std::optional<std::string_view> src_override, const SourceLoc* loc,
    std::vector<std::string>* warnings, bool apply_post_ops, RenderPhase phase,
    SortMissingMode missing_mode)
{
    std::filesystem::path base_dir = current_dir;
    const auto src_attr            = src_override.has_value()
        ? src_override
        : find_attribute(open_tag, src, "src");
    if (src_attr.has_value()) {
        if (*src_attr == "/") {
            base_dir = ".";
        } else if (src_attr->starts_with('/')) {
            base_dir = std::filesystem::path(src_attr->substr(1));
        } else {
            base_dir = current_dir / std::filesystem::path(*src_attr);
        }
    }
    base_dir = normalize_rel_dir(base_dir);

    const std::size_t max_depth = parse_size_attr(open_tag, src, "depth", 1);

    const std::string_view default_accept
        = (phase == RENDER_POST) ? "*.html" : "*.md";
    const std::string_view accept
        = find_attribute(open_tag, src, "accept").value_or(default_accept);
    const std::string_view ignore
        = find_attribute(open_tag, src, "ignore").value_or("");
    const std::string_view sort_attr
        = find_attribute(open_tag, src, "sort").value_or("");

    std::vector<const MarkdownDoc*> matched;
    for (const MarkdownDoc& doc : docs) {
        const auto d = relative_depth(base_dir, doc.rel_dir);
        if (!d.has_value()) {
            continue;
        }
        if (max_depth > 0 && *d > max_depth) {
            continue;
        }

        if (filter.active()) {
            const auto it = doc.meta.find(filter.key);
            const std::optional<std::string_view> actual = it != doc.meta.end()
                ? std::optional<std::string_view>(it->second)
                : std::nullopt;
            if (!eval_if_cond(filter.cond, actual, filter.value, filter.sep)) {
                continue;
            }
        }

        const std::string rel_generic = doc.rel_path.generic_string();
        const bool accepted           = glob_match_any(accept, doc.filename)
            || glob_match_any(accept, rel_generic);
        if (!accepted) {
            continue;
        }

        if (!ignore.empty()
            && (glob_match_any(ignore, doc.filename)
                || glob_match_any(ignore, rel_generic))) {
            continue;
        }

        matched.push_back(&doc);
    }

    if (!apply_post_ops) {
        return matched;
    }

    if (!sort_attr.empty()) {
        const bool descending = sort_attr.front() == '-';
        const std::string_view key_sv
            = descending ? sort_attr.substr(1) : sort_attr;

        if (missing_mode == MISSING_SKIP) {
            std::erase_if(matched, [key_sv](const MarkdownDoc* d) {
                const auto it = d->meta.find(key_sv);
                return it == d->meta.end() || it->second.empty();
            });
        } else if (missing_mode == MISSING_WARN) {
            std::size_t missing = 0;
            for (const MarkdownDoc* d : matched) {
                const auto it = d->meta.find(key_sv);
                if (it == d->meta.end() || it->second.empty()) {
                    ++missing;
                }
            }
            if (missing > 0 && !matched.empty() && warnings != nullptr
                && loc != nullptr) {
                warnings->push_back(std::format(
                    "{}: sort key '{}' is missing on {}/{} matched items (pass "
                    "missing=\"last\" to silence)",
                    format_loc(*loc, open_tag), key_sv, missing,
                    matched.size()));
            }
        }

        const bool missing_first = (missing_mode == MISSING_FIRST);
        std::ranges::stable_sort(matched,
            [key_sv, descending, missing_first](
                const MarkdownDoc* a, const MarkdownDoc* b) {
                const auto ita   = a->meta.find(key_sv);
                const auto itb   = b->meta.find(key_sv);
                const bool has_a = ita != a->meta.end() && !ita->second.empty();
                const bool has_b = itb != b->meta.end() && !itb->second.empty();
                if (has_a != has_b) {
                    return missing_first ? !has_a : has_a;
                }
                if (!has_a) {
                    return false;
                }
                const int cmp = natural_compare(ita->second, itb->second);
                return descending ? (cmp > 0) : (cmp < 0);
            });
    }

    if (matched.empty() && warnings != nullptr && loc != nullptr) {
        const std::string_view phase_root
            = (phase == RENDER_POST) ? "out/" : "src/pages/";
        warnings->push_back(std::format(
            "{}: <wm-iter> matched 0 items in '{}' (relative to {}, "
            "accept='{}')",
            format_loc(*loc, open_tag), base_dir.generic_string(), phase_root,
            accept));
    }

    const std::size_t limit = parse_size_attr(open_tag, src, "limit", 0);
    if (limit > 0 && matched.size() > limit) {
        matched.resize(limit);
    }

    const std::size_t per_page = parse_size_attr(open_tag, src, "paginate", 0);
    if (per_page > 0 && pagination.per_page > 0) {
        const std::size_t start_idx
            = pagination.page_index * pagination.per_page;
        if (start_idx >= matched.size()) {
            matched.clear();
        } else {
            const std::size_t end_idx
                = std::min(matched.size(), start_idx + pagination.per_page);
            matched.assign(
                matched.begin() + static_cast<std::ptrdiff_t>(start_idx),
                matched.begin() + static_cast<std::ptrdiff_t>(end_idx));
        }
    }

    return matched;
}

std::vector<GroupEntry> group_iter_docs(
    std::span<const MarkdownDoc* const> docs, std::string_view key,
    std::string_view sep, std::string_view sort_attr, std::size_t limit,
    PaginationState pagination, std::size_t per_page)
{
    std::vector<GroupEntry> items;
    StringMap<std::size_t> by_slug;

    for (const MarkdownDoc* doc : docs) {
        const auto it = doc->meta.find(key);
        if (it == doc->meta.end() || it->second.empty()) {
            continue;
        }
        StringSet seen_in_doc;
        for (const std::string& raw : split_delimited(it->second, sep)) {
            const std::string s = slugify(raw);
            if (s.empty() || !seen_in_doc.insert(s).second) {
                continue;
            }
            if (const auto found = by_slug.find(s); found != by_slug.end()) {
                ++items[found->second].item_count;
            } else {
                by_slug.emplace(s, items.size());
                items.push_back(GroupEntry { raw, s, 1 });
            }
        }
    }

    if (sort_attr == "-item_count") {
        std::ranges::stable_sort(
            items, [](const GroupEntry& a, const GroupEntry& b) {
                return a.item_count != b.item_count
                    ? a.item_count > b.item_count
                    : natural_compare(a.slug, b.slug) < 0;
            });
    } else if (sort_attr == "item_count") {
        std::ranges::stable_sort(
            items, [](const GroupEntry& a, const GroupEntry& b) {
                return a.item_count != b.item_count
                    ? a.item_count < b.item_count
                    : natural_compare(a.slug, b.slug) < 0;
            });
    } else if (sort_attr == "-value") {
        std::ranges::stable_sort(
            items, [](const GroupEntry& a, const GroupEntry& b) {
                return natural_compare(a.value, b.value) > 0;
            });
    } else if (sort_attr == "value") {
        std::ranges::stable_sort(
            items, [](const GroupEntry& a, const GroupEntry& b) {
                return natural_compare(a.value, b.value) < 0;
            });
    } else if (sort_attr == "-slug") {
        std::ranges::stable_sort(
            items, [](const GroupEntry& a, const GroupEntry& b) {
                return natural_compare(a.slug, b.slug) > 0;
            });
    } else {
        std::ranges::stable_sort(
            items, [](const GroupEntry& a, const GroupEntry& b) {
                return natural_compare(a.slug, b.slug) < 0;
            });
    }

    if (limit > 0 && items.size() > limit) {
        items.resize(limit);
    }

    if (per_page > 0 && pagination.per_page > 0) {
        const std::size_t start_idx
            = pagination.page_index * pagination.per_page;
        if (start_idx >= items.size()) {
            items.clear();
        } else {
            const std::size_t end_idx
                = std::min(items.size(), start_idx + pagination.per_page);
            items.assign(items.begin() + static_cast<std::ptrdiff_t>(start_idx),
                items.begin() + static_cast<std::ptrdiff_t>(end_idx));
        }
    }
    return items;
}

PaginationSpec inspect_pagination(
    std::string_view html, const RenderContext& ctx)
{
    PaginationSpec spec;
    auto tree = parse_html_tree(html);
    if (!tree) {
        return spec;
    }

    std::vector<TSNode> nodes;
    nodes.push_back(ts_tree_root_node(tree.get()));

    while (!nodes.empty()) {
        const TSNode node = nodes.back();
        nodes.pop_back();

        if (std::string_view(ts_node_type(node)) == "element") {
            const TagInfo info = inspect_element(node, html);
            if (classify_tag(info.name) == TAG_ITER) {
                const std::size_t per_page
                    = parse_size_attr(info.open_tag, html, "paginate", 0);
                if (per_page > 0) {
                    const IterFilter filter
                        = parse_static_iter_filter(info.open_tag, html);
                    const auto missing_attr
                        = find_attribute(info.open_tag, html, "missing");
                    const SortMissingMode missing_mode
                        = missing_attr.has_value()
                        ? classify_missing_mode(*missing_attr)
                              .value_or(MISSING_WARN)
                        : MISSING_WARN;
                    const auto group_attr
                        = find_attribute(info.open_tag, html, "group");
                    if (group_attr.has_value() && !group_attr->empty()) {
                        const std::string_view sep
                            = find_attribute(info.open_tag, html, "sep")
                                  .value_or(",");
                        const auto docs_matched = select_iter_docs(ctx.docs,
                            ctx.current_dir, info.open_tag, html, filter, { },
                            std::nullopt, nullptr, nullptr, false, ctx.phase,
                            missing_mode);
                        const auto groups       = group_iter_docs(docs_matched,
                            *group_attr, sep, "",
                            parse_size_attr(info.open_tag, html, "limit", 0),
                            { }, 0);
                        spec.per_page           = per_page;
                        spec.total_items        = groups.size();
                    } else {
                        const auto all   = select_iter_docs(ctx.docs,
                            ctx.current_dir, info.open_tag, html, filter, { },
                            std::nullopt, nullptr, nullptr, true, ctx.phase,
                            missing_mode);
                        spec.per_page    = per_page;
                        spec.total_items = all.size();
                    }
                    return spec;
                }
            }
        }

        const std::uint32_t child_count = ts_node_child_count(node);
        for (std::uint32_t i = child_count; i > 0; --i) {
            nodes.push_back(ts_node_child(node, i - 1));
        }
    }

    return spec;
}

} // namespace wm
