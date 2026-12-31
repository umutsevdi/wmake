#pragma once

#include "core/json.h"
#include "core/ts_util.h"
#include "wmake.h"

#include <tree_sitter/api.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wm {

enum TagKind : std::uint8_t {
    TAG_NONE,
    TAG_MD,
    TAG_TOC,
    TAG_META,
    TAG_ITER,
    TAG_COMP,
    TAG_COMP_BODY,
    TAG_SLOT,
    TAG_GETENV,
    TAG_FETCH,
    TAG_IF,
    TAG_ELSE,
    TAG_EMIT,
    TAG_EXEC,
};

enum IfType : std::uint8_t {
    IF_TYPE_NONE,
    IF_TYPE_AUTO,
    IF_TYPE_PAGE,
    IF_TYPE_COMP,
    IF_TYPE_ENV,
    IF_TYPE_SLOT,
};

enum IfCond : std::uint8_t {
    IF_COND_NONE,
    IF_COND_EXIST,
    IF_COND_EQ,
    IF_COND_NEQ,
    IF_COND_MATCH,
    IF_COND_NMATCH,
    IF_COND_CONTAINS,
    IF_COND_NCONTAINS,
    IF_COND_GT,
    IF_COND_GTE,
    IF_COND_LT,
    IF_COND_LTE,
};

enum SortMissingMode : std::uint8_t {
    MISSING_WARN,
    MISSING_LAST,
    MISSING_FIRST,
    MISSING_SKIP,
};

inline constexpr std::string_view WM_TAG_PREFIX = "<wm-";

template <typename Enum, std::size_t N>
constexpr Enum lookup_enum(
    const std::array<std::pair<std::string_view, Enum>, N>& table,
    std::string_view name, Enum fallback) noexcept
{
    for (const auto& [k, v] : table) {
        if (k == name) {
            return v;
        }
    }
    return fallback;
}

inline constexpr std::array<std::pair<std::string_view, TagKind>, 13> TAG_TABLE
    = { {
        { "wm-md", TAG_MD },
        { "wm-toc", TAG_TOC },
        { "wm-meta", TAG_META },
        { "wm-comp", TAG_COMP },
        { "wm-comp-body", TAG_COMP_BODY },
        { "wm-slot", TAG_SLOT },
        { "wm-iter", TAG_ITER },
        { "wm-if", TAG_IF },
        { "wm-else", TAG_ELSE },
        { "wm-getenv", TAG_GETENV },
        { "wm-fetch", TAG_FETCH },
        { "wm-emit", TAG_EMIT },
        { "wm-exec", TAG_EXEC },
    } };

inline constexpr std::array<std::string_view, 13> ALL_WM_TAGS = [] {
    std::array<std::string_view, 13> names { };
    for (std::size_t i = 0; i < TAG_TABLE.size(); ++i) {
        names[i] = TAG_TABLE[i].first;
    }
    return names;
}();

inline constexpr std::array<std::pair<std::string_view, IfType>, 4>
    IF_TYPE_TABLE = { {
        { "page", IF_TYPE_PAGE },
        { "comp", IF_TYPE_COMP },
        { "env", IF_TYPE_ENV },
        { "slot", IF_TYPE_SLOT },
    } };

inline constexpr std::array<std::pair<std::string_view, IfCond>, 11>
    IF_COND_TABLE = { {
        { "exist", IF_COND_EXIST },
        { "eq", IF_COND_EQ },
        { "neq", IF_COND_NEQ },
        { "match", IF_COND_MATCH },
        { "nmatch", IF_COND_NMATCH },
        { "contains", IF_COND_CONTAINS },
        { "ncontains", IF_COND_NCONTAINS },
        { "gt", IF_COND_GT },
        { "gte", IF_COND_GTE },
        { "lt", IF_COND_LT },
        { "lte", IF_COND_LTE },
    } };

inline constexpr std::array<std::pair<std::string_view, SortMissingMode>, 4>
    MISSING_MODE_TABLE = { {
        { "warn", MISSING_WARN },
        { "last", MISSING_LAST },
        { "first", MISSING_FIRST },
        { "skip", MISSING_SKIP },
    } };

inline constexpr std::array<std::string_view, 0> NO_ATTRS  = { };
inline constexpr std::array<std::string_view, 2> TOC_ATTRS = { "min", "max" };
inline constexpr std::array<std::string_view, 5> META_ATTRS
    = { "key", "type", "default", "raw", "format" };
inline constexpr std::array<std::string_view, 3> GETENV_ATTRS
    = { "key", "default", "raw" };
inline constexpr std::array<std::string_view, 1> SLOT_ATTRS = { "name" };
inline constexpr std::array<std::string_view, 4> IF_ATTRS
    = { "cond", "type", "key", "value" };
inline constexpr std::array<std::string_view, 6> FETCH_ATTRS
    = { "src", "default", "escape", "strip", "cached", "headers" };
inline constexpr std::array<std::string_view, 6> EXEC_ATTRS
    = { "cmd", "default", "escape", "strip", "trim", "cached" };
inline constexpr std::array<std::string_view, 2> EMIT_ATTRS
    = { "slug", "path" };
inline constexpr std::array<std::string_view, 15> ITER_FILE_ATTRS
    = { "type", "src", "depth", "accept", "ignore", "where", "cond", "value",
          "group", "sep", "sort", "missing", "limit", "paginate", "require" };
inline constexpr std::array<std::string_view, 6> ITER_SPLIT_ATTRS
    = { "type", "key", "sep", "sort", "limit", "require" };
inline constexpr std::array<std::string_view, 13> ITER_JSON_ATTRS
    = { "type", "src", "key", "where", "cond", "value", "sep", "sort",
          "missing", "limit", "cached", "headers", "require" };
inline constexpr std::array<std::string_view, 6> ITER_GROUP_SORTS
    = { "value", "-value", "slug", "-slug", "item_count", "-item_count" };
inline constexpr std::array<std::string_view, 4> ITER_SPLIT_SORTS
    = { "value", "-value", "slug", "-slug" };
inline constexpr std::array<std::string_view, 4> ITER_MISSING_MODES
    = { "warn", "last", "first", "skip" };

constexpr TagKind classify_tag(std::string_view name) noexcept
{
    return lookup_enum(TAG_TABLE, name, TAG_NONE);
}

constexpr IfType classify_if_type(std::string_view name) noexcept
{
    return lookup_enum(IF_TYPE_TABLE, name, IF_TYPE_NONE);
}

constexpr IfCond classify_if_cond(std::string_view name) noexcept
{
    return lookup_enum(IF_COND_TABLE, name, IF_COND_NONE);
}

constexpr std::optional<SortMissingMode> classify_missing_mode(
    std::string_view name) noexcept
{
    for (const auto& [k, v] : MISSING_MODE_TABLE) {
        if (k == name) {
            return v;
        }
    }
    return std::nullopt;
}

struct TagInfo {
    std::string_view name;
    TSNode open_tag { };
    std::optional<TSNode> close_tag = std::nullopt;
};

struct TagAttribute {
    std::string_view name;
    std::string_view value;
};

struct SourceLoc {
    std::string_view file;
    std::uint32_t base_line = 0;
};

struct IterFilter {
    std::string key;
    IfCond cond = IF_COND_NONE;
    std::string value;
    std::string sep = ",";

    [[nodiscard]] bool active() const noexcept
    {
        return !key.empty() && cond != IF_COND_NONE;
    }
};

struct GroupEntry {
    std::string value;
    std::string slug;
    std::size_t item_count = 0;
};

struct NamedSlotContent {
    std::string html;
    std::uint32_t base_line = 0;
};

struct FrameScope {
    std::string id;
    bool stamp_scope   = false;
    bool stamp_root    = false;
    bool in_head       = false;
    bool at_root_level = true;
};

struct RenderScope {
    std::filesystem::path current_dir;
    const MarkdownDoc* active_doc = nullptr;
    StringMap<std::string> comp_meta;
    std::shared_ptr<const JsonValue> json_root;
    const JsonValue* active_json = nullptr;
    std::string slot_html;
    std::string slot_file;
    std::uint32_t slot_base_line = 0;
    std::size_t slot_scope       = 0;
    FrameScope slot_asset_scope;
    StringMap<NamedSlotContent> named_slots;
    std::vector<std::string> comp_stack;
};

struct RenderFrame {
    std::string source;
    std::string file_name;
    std::uint32_t base_line = 0;
    TsTreePtr tree;
    std::vector<TSNode> nodes;
    std::uint32_t cursor   = 0;
    std::size_t scope_id   = 0;
    char wrap_quote        = '\0';
    EscapeMode escape_mode = ESCAPE_HTML;
    FrameScope asset_scope;
    bool capture_output  = false;
    bool capture_started = false;
    std::function<std::expected<void, std::string>(std::string&&)> on_complete;
};

struct EmitTask {
    std::filesystem::path logical_rel;
    std::filesystem::path out_rel;
    std::string body_html;
    std::string file_name;
    std::uint32_t base_line = 0;
    EscapeMode escape_mode  = ESCAPE_HTML;
    RenderScope scope;
    std::optional<MarkdownDoc> page_doc;
};

struct EvalAttrs {
    std::vector<std::pair<std::string, std::string>> entries;

    [[nodiscard]] std::optional<std::string_view> find(
        std::string_view key) const noexcept
    {
        for (const auto& [k, v] : entries) {
            if (k == key) {
                return v;
            }
        }
        return std::nullopt;
    }

    void set(std::string key, std::string val)
    {
        for (auto& [k, v] : entries) {
            if (k == key) {
                v = std::move(val);
                return;
            }
        }
        entries.emplace_back(std::move(key), std::move(val));
    }
};

// HTML DOM & diagnostics (html_diag.cpp)
[[nodiscard]] TsTreePtr parse_html_tree(std::string_view text);
[[nodiscard]] TagInfo inspect_element(
    TSNode element, std::string_view src) noexcept;
[[nodiscard]] std::vector<TagAttribute> collect_attributes(
    TSNode tag_node, std::string_view src);
[[nodiscard]] std::optional<std::string_view> find_attribute(
    TSNode tag_node, std::string_view src, std::string_view attr_name) noexcept;
[[nodiscard]] bool has_attr_name(
    TSNode tag_node, std::string_view src, std::string_view target) noexcept;
[[nodiscard]] std::optional<std::string_view> find_attr_ci(
    TSNode tag_node, std::string_view src, std::string_view target) noexcept;
[[nodiscard]] bool is_non_visual_tag(std::string_view tag) noexcept;
[[nodiscard]] bool has_ancestor_tag(
    TSNode node, std::string_view src, std::string_view target) noexcept;
[[nodiscard]] bool has_visual_html_ancestor(
    TSNode node, std::string_view src) noexcept;
[[nodiscard]] bool is_executable_script_type(
    TSNode open_tag, std::string_view src) noexcept;
[[nodiscard]] std::string_view extract_raw_text_child(
    TSNode elem, std::string_view src) noexcept;
[[nodiscard]] std::string rebuild_open_tag(TSNode open_tag,
    std::string_view src, std::string_view tag_name,
    std::span<const std::string_view> strip_attrs,
    std::string_view extra_attr = { });
[[nodiscard]] std::optional<std::string_view> extract_unclosed_wm_tag(
    std::string_view attr_inner) noexcept;
[[nodiscard]] std::optional<std::string> check_subtree_attr_wm_error(
    TSNode root, std::string_view source, const SourceLoc& loc);

[[nodiscard]] std::string format_loc(const SourceLoc& loc, TSNode node);
[[nodiscard]] std::string format_error(const SourceLoc& loc, TSNode node,
    std::string_view source, std::string_view message,
    std::string_view hint = { });
[[nodiscard]] std::optional<std::string_view> closest_match(
    std::string_view input, std::span<const std::string_view> candidates);
[[nodiscard]] std::string join_names(std::span<const std::string_view> items);
[[nodiscard]] std::expected<void, std::string> validate_allowed_attrs(
    TSNode open_tag, std::string_view source, const SourceLoc& loc,
    std::string_view tag_name, std::span<const std::string_view> allowed,
    std::string_view extra_hint = { });
[[nodiscard]] std::expected<void, std::string> validate_bool_attr(
    TSNode open_tag, std::string_view source, const SourceLoc& loc,
    std::string_view tag_name, std::string_view attr_name);
[[nodiscard]] std::expected<std::size_t, std::string> validate_uint_attr(
    TSNode open_tag, std::string_view source, const SourceLoc& loc,
    std::string_view tag_name, std::string_view attr_name, std::size_t min_val,
    std::size_t max_val, std::size_t default_val);
[[nodiscard]] std::expected<std::string, std::string> load_resource_text(
    std::string_view resolved_src, const std::filesystem::path& input_dir,
    const SourceLoc& loc, TSNode open_tag, std::string_view source,
    std::string_view tag_name, std::size_t cached_seconds = 0,
    bool offline = false, const HttpHeaders& headers = { },
    std::span<const std::filesystem::path> extra_roots = { });
[[nodiscard]] std::optional<std::string> extract_html_title(
    std::string_view html);
[[nodiscard]] std::string mask_escaped_wm_attr_quotes(std::string src);
[[nodiscard]] std::string unmask_escaped_wm_attr_quotes(std::string_view src);

// Query, filtering & grouping (query.cpp)
[[nodiscard]] bool eval_if_cond(IfCond cond,
    std::optional<std::string_view> actual, std::string_view expected,
    std::string_view sep = ",");
[[nodiscard]] std::optional<std::string> lookup_env_value(
    std::string_view key, const EnvMap* dotenv);
[[nodiscard]] std::optional<std::string> lookup_if_value(IfType source,
    IfCond cond, std::string_view key, const RenderScope& scope,
    const EnvMap* dotenv);
[[nodiscard]] std::optional<std::string> normalize_comp_key(
    std::string_view raw);
[[nodiscard]] std::optional<std::pair<std::string, const std::string*>>
resolve_component(const ComponentMap& components, std::string_view raw_src);
void bind_loop_meta(
    StringMap<std::string>& meta, std::size_t idx, std::size_t total);
[[nodiscard]] std::size_t parse_size_attr(TSNode open_tag, std::string_view src,
    std::string_view attr_name, std::size_t fallback) noexcept;
[[nodiscard]] std::expected<IterFilter, std::string> parse_iter_filter(
    TSNode open_tag, std::string_view source, const SourceLoc& loc,
    const EvalAttrs& resolved);
[[nodiscard]] std::vector<const MarkdownDoc*> select_iter_docs(
    const std::vector<MarkdownDoc>& docs,
    const std::filesystem::path& current_dir, TSNode open_tag,
    std::string_view src, const IterFilter& filter, PaginationState pagination,
    std::optional<std::string_view> src_override = std::nullopt,
    const SourceLoc* loc                         = nullptr,
    std::vector<std::string>* warnings = nullptr, bool apply_post_ops = true,
    RenderPhase phase            = RENDER_MAIN,
    SortMissingMode missing_mode = MISSING_WARN);
[[nodiscard]] std::vector<GroupEntry> group_iter_docs(
    std::span<const MarkdownDoc* const> docs, std::string_view key,
    std::string_view sep, std::string_view sort_attr, std::size_t limit,
    PaginationState pagination, std::size_t per_page);

// Asset scoping & hoisting (hoist.cpp)
[[nodiscard]] FrameScope detect_file_scope(const TSTree* tree,
    std::string_view src, std::string_view file_name, EscapeMode escape_mode);
[[nodiscard]] FrameScope inherit_frame_scope(
    const RenderFrame& parent, TSNode container_node);

// Frame constructors (vm.cpp)
[[nodiscard]] RenderFrame make_frame(std::string source, std::size_t scope_id,
    std::string file_name, std::uint32_t base_line = 0, char wrap_quote = '\0',
    EscapeMode escape_mode = ESCAPE_HTML, FrameScope asset_scope = { });
[[nodiscard]] RenderFrame make_callback_frame(
    std::function<std::expected<void, std::string>(std::string&&)> cb);

class TemplateVm {
public:
    explicit TemplateVm(const RenderContext& context, bool allow_emit = true);

    void push_root(RenderScope scope, RenderFrame frame);
    [[nodiscard]] std::expected<std::string, std::string> run();
    [[nodiscard]] std::vector<EmitTask> take_pending_emits() noexcept;

private:
    std::string& out() { return m_output_stack.back(); }

    void flush_verbatim(const RenderFrame& frame, std::uint32_t upto);
    void add_hoisted_style(std::string key, std::string tag);
    void add_hoisted_script(std::string key, std::string tag);
    void inject_hoisted_assets(std::string& result) const;

    void handle_style_element(TSNode node, std::size_t frame_idx);
    [[nodiscard]] std::expected<void, std::string> handle_script_element(
        TSNode node, std::size_t frame_idx);

    [[nodiscard]] std::expected<void, std::string> eval_attrs_then(
        std::size_t frame_idx, TSNode open_tag,
        std::function<std::expected<void, std::string>(const EvalAttrs&)>
            finish);

    [[nodiscard]] std::expected<void, std::string> handle_if(
        TSNode node, const TagInfo& info, std::size_t frame_idx);
    [[nodiscard]] std::expected<void, std::string> finish_if(TSNode node,
        const TagInfo& info, std::size_t frame_idx, const EvalAttrs& resolved);

    [[nodiscard]] std::expected<void, std::string> handle_comp(
        TSNode node, const TagInfo& info, std::size_t frame_idx);
    [[nodiscard]] std::expected<void, std::string> finish_comp(TSNode node,
        const TagInfo& info, std::size_t frame_idx,
        const EvalAttrs& resolved_attrs);

    [[nodiscard]] std::expected<void, std::string> handle_fetch(
        const TagInfo& info, std::size_t frame_idx);
    [[nodiscard]] std::expected<void, std::string> finish_fetch(
        const TagInfo& info, std::size_t frame_idx, const EvalAttrs& resolved);

    [[nodiscard]] std::expected<void, std::string> handle_exec(
        const TagInfo& info, std::size_t frame_idx);
    [[nodiscard]] std::expected<void, std::string> finish_exec(
        const TagInfo& info, std::size_t frame_idx, const EvalAttrs& resolved);

    [[nodiscard]] std::expected<void, std::string> handle_iter(
        TSNode node, const TagInfo& info, std::size_t frame_idx);
    [[nodiscard]] std::expected<void, std::string> finish_iter_split(
        TSNode node, const TagInfo& info, std::size_t frame_idx,
        const EvalAttrs& resolved);
    [[nodiscard]] std::expected<void, std::string> finish_iter_json(TSNode node,
        const TagInfo& info, std::size_t frame_idx, const EvalAttrs& resolved);
    [[nodiscard]] std::expected<void, std::string> finish_iter_files(
        TSNode node, const TagInfo& info, std::size_t frame_idx,
        const EvalAttrs& resolved);

    [[nodiscard]] std::expected<void, std::string> handle_emit(
        TSNode node, const TagInfo& info, std::size_t frame_idx);
    [[nodiscard]] std::expected<void, std::string> finish_emit(TSNode node,
        const TagInfo& info, std::size_t frame_idx, const EvalAttrs& resolved);

    const RenderContext& m_ctx;
    std::vector<RenderScope> m_scopes;
    std::vector<RenderFrame> m_frames;
    std::vector<std::string> m_output_stack;
    bool m_needs_syntax_css = false;
    bool m_allow_emit       = true;
    std::vector<std::string> m_hoisted_styles;
    StringSet m_seen_styles;
    std::vector<std::string> m_hoisted_scripts;
    StringSet m_seen_scripts;
    std::vector<EmitTask> m_pending_emits;
};

} // namespace wm
