#include "wmake.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

extern "C" {
const TSLanguage* tree_sitter_css(void);
const TSLanguage* tree_sitter_typescript(void);
}

namespace wm {

namespace {

    struct TsParserDeleter {
        void operator()(TSParser* p) const noexcept { ts_parser_delete(p); }
    };

    struct TsTreeDeleter {
        void operator()(TSTree* t) const noexcept { ts_tree_delete(t); }
    };

    using TsParserPtr = std::unique_ptr<TSParser, TsParserDeleter>;
    using TsTreePtr   = std::unique_ptr<TSTree, TsTreeDeleter>;

    struct TextEdit {
        std::uint32_t start = 0;
        std::uint32_t end   = 0;
        std::string replacement;
    };

    struct EraseRange {
        std::uint32_t start = 0;
        std::uint32_t end   = 0;
    };

    std::string_view node_slice(std::string_view src, TSNode node) noexcept
    {
        const std::uint32_t s = ts_node_start_byte(node);
        const std::uint32_t e = ts_node_end_byte(node);
        if (s > e || e > src.size()) {
            return { };
        }
        return src.substr(s, e - s);
    }

    bool ascii_iequals(std::string_view a, std::string_view b) noexcept
    {
        if (a.size() != b.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a.size(); ++i) {
            const auto ca = static_cast<unsigned char>(a[i]);
            const auto cb = static_cast<unsigned char>(b[i]);
            const char la = (ca >= 'A' && ca <= 'Z')
                ? static_cast<char>(ca + ('a' - 'A'))
                : static_cast<char>(ca);
            const char lb = (cb >= 'A' && cb <= 'Z')
                ? static_cast<char>(cb + ('a' - 'A'))
                : static_cast<char>(cb);
            if (la != lb) {
                return false;
            }
        }
        return true;
    }

    TSParser* css_parser()
    {
        thread_local TsParserPtr parser;
        if (!parser) {
            parser.reset(ts_parser_new());
            if (parser) {
                ts_parser_set_language(parser.get(), tree_sitter_css());
            }
        }
        return parser.get();
    }

    TSParser* ts_parser()
    {
        thread_local TsParserPtr parser;
        if (!parser) {
            parser.reset(ts_parser_new());
            if (parser) {
                ts_parser_set_language(parser.get(), tree_sitter_typescript());
            }
        }
        return parser.get();
    }

    bool is_combinator_type(std::string_view t) noexcept
    {
        return t == "descendant_selector" || t == "child_selector"
            || t == "sibling_selector" || t == "adjacent_sibling_selector";
    }

    bool is_wrapper_selector_type(std::string_view t) noexcept
    {
        return t == "class_selector" || t == "id_selector"
            || t == "attribute_selector" || t == "pseudo_class_selector"
            || t == "pseudo_element_selector";
    }

    bool is_selector_node_type(std::string_view t) noexcept
    {
        return t == "tag_name" || t == "universal_selector"
            || t == "nesting_selector" || t == "namespace_selector"
            || is_wrapper_selector_type(t) || is_combinator_type(t);
    }

    std::string_view pseudo_class_name(
        TSNode node, std::string_view css) noexcept
    {
        const std::uint32_t count = ts_node_named_child_count(node);
        for (std::uint32_t i = 0; i < count; ++i) {
            const TSNode child = ts_node_named_child(node, i);
            if (std::string_view(ts_node_type(child)) == "class_name") {
                return node_slice(css, child);
            }
        }
        return { };
    }

    bool find_pseudo_arguments(TSNode node, TSNode& out_args) noexcept
    {
        const std::uint32_t count = ts_node_named_child_count(node);
        for (std::uint32_t i = 0; i < count; ++i) {
            const TSNode child = ts_node_named_child(node, i);
            if (std::string_view(ts_node_type(child)) == "arguments") {
                out_args = child;
                return true;
            }
        }
        return false;
    }

    bool find_left_selector(TSNode node, TSNode& out_left) noexcept
    {
        if (ts_node_named_child_count(node) == 0) {
            return false;
        }
        const TSNode first        = ts_node_named_child(node, 0);
        const std::string_view ft = ts_node_type(first);
        if (is_selector_node_type(ft)) {
            out_left = first;
            return true;
        }
        return false;
    }

    bool is_unscoped_root_selector(TSNode leaf, std::string_view css) noexcept
    {
        const std::string_view t = ts_node_type(leaf);
        if (t == "nesting_selector") {
            return true;
        }
        if (t == "tag_name") {
            const std::string_view name = node_slice(css, leaf);
            return ascii_iequals(name, "html") || ascii_iequals(name, "body");
        }
        if (t == "pseudo_class_selector") {
            return ascii_iequals(pseudo_class_name(leaf, css), "root");
        }
        return false;
    }

    void process_compound_selector(TSNode compound, std::string_view css,
        std::string_view attr_selector, std::vector<TextEdit>& edits)
    {
        // Unwrap standalone :global(...) without scoping.
        if (std::string_view(ts_node_type(compound)) == "pseudo_class_selector"
            && ascii_iequals(pseudo_class_name(compound, css), "global")) {
            TSNode left { };
            TSNode args { };
            if (!find_left_selector(compound, left)
                && find_pseudo_arguments(compound, args)) {
                std::string_view inner = node_slice(css, args);
                if (inner.size() >= 2 && inner.front() == '('
                    && inner.back() == ')') {
                    inner.remove_prefix(1);
                    inner.remove_suffix(1);
                }
                edits.push_back(TextEdit { ts_node_start_byte(compound),
                    ts_node_end_byte(compound), std::string(inner) });
                return;
            }
        }

        // Unwrap any trailing :global(...) attached to a base selector while
        // still scoping the base selector.
        TSNode cur = compound;
        while (std::string_view(ts_node_type(cur)) == "pseudo_class_selector"
            && ascii_iequals(pseudo_class_name(cur, css), "global")) {
            TSNode left { };
            TSNode args { };
            if (!find_left_selector(cur, left)) {
                break;
            }
            if (find_pseudo_arguments(cur, args)) {
                std::string_view inner = node_slice(css, args);
                if (inner.size() >= 2 && inner.front() == '('
                    && inner.back() == ')') {
                    inner.remove_prefix(1);
                    inner.remove_suffix(1);
                }
                edits.push_back(TextEdit { ts_node_end_byte(left),
                    ts_node_end_byte(cur), std::string(inner) });
            }
            cur = left;
        }

        // Strip trailing pseudo-elements and pseudo-classes to locate the end
        // of the non-pseudo base selector.
        TSNode base        = cur;
        bool has_base_node = true;
        while (true) {
            const std::string_view t = ts_node_type(base);
            if (t != "pseudo_element_selector"
                && t != "pseudo_class_selector") {
                break;
            }
            TSNode left { };
            if (find_left_selector(base, left)) {
                base = left;
            } else {
                has_base_node = false;
                break;
            }
        }

        // Walk all the way to the leftmost leaf to skip :root / html / body /
        // &.
        TSNode leaf = base;
        while (is_wrapper_selector_type(ts_node_type(leaf))) {
            TSNode left { };
            if (!find_left_selector(leaf, left)) {
                break;
            }
            leaf = left;
        }
        if (is_unscoped_root_selector(leaf, css)) {
            return;
        }

        const std::uint32_t insert_pos
            = has_base_node ? ts_node_end_byte(base) : ts_node_start_byte(cur);
        edits.push_back(
            TextEdit { insert_pos, insert_pos, std::string(attr_selector) });
    }

    bool has_direct_token(
        TSNode node, std::string_view src, std::string_view tok) noexcept
    {
        const std::uint32_t count = ts_node_child_count(node);
        for (std::uint32_t i = 0; i < count; ++i) {
            const TSNode child = ts_node_child(node, i);
            if (!ts_node_is_named(child) && node_slice(src, child) == tok) {
                return true;
            }
        }
        return false;
    }

    bool is_type_only_export(TSNode node, std::string_view src) noexcept
    {
        if (has_direct_token(node, src, "type")) {
            return true;
        }
        const std::uint32_t count = ts_node_named_child_count(node);
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::string_view ct
                = ts_node_type(ts_node_named_child(node, i));
            if (ct == "interface_declaration" || ct == "type_alias_declaration"
                || ct == "ambient_declaration") {
                return true;
            }
        }
        return false;
    }

    bool has_param_property_modifier(
        TSNode param, std::string_view src) noexcept
    {
        const std::uint32_t count = ts_node_child_count(param);
        for (std::uint32_t i = 0; i < count; ++i) {
            const TSNode child        = ts_node_child(param, i);
            const std::string_view ct = ts_node_type(child);
            if (ct == "accessibility_modifier"
                || (!ts_node_is_named(child)
                    && node_slice(src, child) == "readonly")) {
                return true;
            }
        }
        return false;
    }

    std::string format_ts_error(
        TSNode node, std::string_view message, std::string_view hint)
    {
        const TSPoint pt = ts_node_start_point(node);
        return std::format("line {}:{}: {}\n  hint: {}", pt.row + 1,
            pt.column + 1, message, hint);
    }

    void erase_with_adjacent_comma(
        TSNode node, std::string_view src, std::vector<EraseRange>& erases)
    {
        std::uint32_t s = ts_node_start_byte(node);
        std::uint32_t e = ts_node_end_byte(node);

        const TSNode next = ts_node_next_sibling(node);
        if (!ts_node_is_null(next) && !ts_node_is_named(next)
            && node_slice(src, next) == ",") {
            e = ts_node_end_byte(next);
        } else {
            const TSNode prev = ts_node_prev_sibling(node);
            if (!ts_node_is_null(prev) && !ts_node_is_named(prev)
                && node_slice(src, prev) == ",") {
                s = ts_node_start_byte(prev);
            }
        }
        erases.push_back(EraseRange { s, e });
    }

} // namespace

std::string make_scope_id(std::string_view source_name)
{
    constexpr std::uint32_t FNV_OFFSET = 2166136261U;
    constexpr std::uint32_t FNV_PRIME  = 16777619U;

    std::uint32_t hash = FNV_OFFSET;
    for (const unsigned char ch : source_name) {
        hash ^= ch;
        hash *= FNV_PRIME;
    }
    const std::uint32_t folded = (hash ^ (hash >> 24U)) & 0x00FFFFFFU;
    return std::format("{:06x}", folded);
}

std::string scope_css(std::string_view css, std::string_view scope_id)
{
    if (css.empty() || scope_id.empty()) {
        return std::string(css);
    }
    TSParser* parser = css_parser();
    if (parser == nullptr) {
        return std::string(css);
    }
    const TsTreePtr tree(ts_parser_parse_string(
        parser, nullptr, css.data(), static_cast<std::uint32_t>(css.size())));
    if (!tree) {
        return std::string(css);
    }

    const std::string attr_selector = "[data-wm-" + std::string(scope_id) + "]";

    std::vector<TextEdit> edits;
    std::unordered_set<std::string> local_keyframes;
    std::vector<TSNode> anim_decls;

    std::vector<TSNode> stack;
    stack.push_back(ts_tree_root_node(tree.get()));

    while (!stack.empty()) {
        const TSNode node = stack.back();
        stack.pop_back();
        const std::string_view t = ts_node_type(node);

        if (t == "keyframes_statement") {
            const std::uint32_t count = ts_node_named_child_count(node);
            for (std::uint32_t i = 0; i < count; ++i) {
                const TSNode child = ts_node_named_child(node, i);
                if (std::string_view(ts_node_type(child)) == "keyframes_name") {
                    const std::string name(node_slice(css, child));
                    if (!name.empty()) {
                        local_keyframes.insert(name);
                        edits.push_back(TextEdit { ts_node_start_byte(child),
                            ts_node_end_byte(child),
                            name + "-" + std::string(scope_id) });
                    }
                }
            }
            continue;
        }

        if (t == "declaration") {
            const std::uint32_t count = ts_node_named_child_count(node);
            for (std::uint32_t i = 0; i < count; ++i) {
                const TSNode child = ts_node_named_child(node, i);
                if (std::string_view(ts_node_type(child)) == "property_name") {
                    const std::string_view prop = node_slice(css, child);
                    if (ascii_iequals(prop, "animation")
                        || ascii_iequals(prop, "animation-name")) {
                        anim_decls.push_back(node);
                    }
                    break;
                }
            }
            continue;
        }

        if (t == "selectors") {
            std::vector<TSNode> sel_stack;
            const std::uint32_t count = ts_node_named_child_count(node);
            for (std::uint32_t i = count; i > 0; --i) {
                sel_stack.push_back(ts_node_named_child(node, i - 1));
            }
            while (!sel_stack.empty()) {
                const TSNode sel = sel_stack.back();
                sel_stack.pop_back();
                if (is_combinator_type(ts_node_type(sel))) {
                    const std::uint32_t cc = ts_node_named_child_count(sel);
                    for (std::uint32_t i = cc; i > 0; --i) {
                        sel_stack.push_back(ts_node_named_child(sel, i - 1));
                    }
                    continue;
                }
                process_compound_selector(sel, css, attr_selector, edits);
            }
            continue;
        }

        const std::uint32_t count = ts_node_named_child_count(node);
        for (std::uint32_t i = count; i > 0; --i) {
            stack.push_back(ts_node_named_child(node, i - 1));
        }
    }

    if (!local_keyframes.empty()) {
        for (const TSNode decl : anim_decls) {
            std::vector<TSNode> val_stack;
            val_stack.push_back(decl);
            while (!val_stack.empty()) {
                const TSNode cur = val_stack.back();
                val_stack.pop_back();
                if (std::string_view(ts_node_type(cur)) == "plain_value") {
                    const std::string val(node_slice(css, cur));
                    if (local_keyframes.contains(val)) {
                        edits.push_back(TextEdit { ts_node_start_byte(cur),
                            ts_node_end_byte(cur),
                            val + "-" + std::string(scope_id) });
                    }
                    continue;
                }
                const std::uint32_t count = ts_node_named_child_count(cur);
                for (std::uint32_t i = count; i > 0; --i) {
                    val_stack.push_back(ts_node_named_child(cur, i - 1));
                }
            }
        }
    }

    if (edits.empty()) {
        return std::string(css);
    }

    std::ranges::sort(edits, [](const TextEdit& a, const TextEdit& b) noexcept {
        if (a.start != b.start) {
            return a.start > b.start;
        }
        return a.end > b.end;
    });

    std::string out(css);
    std::uint32_t last_start = static_cast<std::uint32_t>(out.size()) + 1U;
    for (const TextEdit& edit : edits) {
        if (edit.end > out.size() || edit.end > last_start) {
            continue;
        }
        out.replace(edit.start, edit.end - edit.start, edit.replacement);
        last_start = edit.start;
    }
    return out;
}

std::expected<std::string, std::string> strip_typescript(
    std::string_view ts_code)
{
    if (ts_code.empty()) {
        return std::string { };
    }
    TSParser* parser = ts_parser();
    if (parser == nullptr) {
        return std::unexpected("Failed to initialize TypeScript parser.");
    }
    const TsTreePtr tree(ts_parser_parse_string(parser, nullptr, ts_code.data(),
        static_cast<std::uint32_t>(ts_code.size())));
    if (!tree) {
        return std::unexpected("Failed to parse TypeScript script block.");
    }

    std::vector<EraseRange> erases;
    std::vector<TSNode> stack;
    stack.push_back(ts_tree_root_node(tree.get()));

    while (!stack.empty()) {
        const TSNode node = stack.back();
        stack.pop_back();
        const std::string_view t = ts_node_type(node);

        if (t == "enum_declaration") {
            return std::unexpected(format_ts_error(node,
                "TypeScript 'enum' requires runtime code generation and is not "
                "supported in <script lang=\"ts\">.",
                "Use a plain 'const' object or a union type instead."));
        }
        if (t == "internal_module") {
            return std::unexpected(format_ts_error(node,
                "TypeScript 'namespace' requires runtime code generation and "
                "is not supported in <script lang=\"ts\">.",
                "Use standard module scope or plain objects instead."));
        }

        if (t == "method_definition") {
            const TSNode name_node
                = ts_node_child_by_field_name(node, "name", 4);
            if (!ts_node_is_null(name_node)
                && node_slice(ts_code, name_node) == "constructor") {
                const TSNode params
                    = ts_node_child_by_field_name(node, "parameters", 10);
                if (!ts_node_is_null(params)) {
                    const std::uint32_t pc = ts_node_named_child_count(params);
                    for (std::uint32_t i = 0; i < pc; ++i) {
                        const TSNode p = ts_node_named_child(params, i);
                        if (has_param_property_modifier(p, ts_code)) {
                            return std::unexpected(format_ts_error(p,
                                "TypeScript constructor parameter properties "
                                "require runtime code generation and are not "
                                "supported in <script lang=\"ts\">.",
                                "Declare the class field separately and assign "
                                "it inside the constructor body."));
                        }
                    }
                }
            }
        }

        // Whole-node type-only declarations and annotations.
        if (t == "interface_declaration" || t == "type_alias_declaration"
            || t == "ambient_declaration" || t == "abstract_method_signature"
            || t == "type_annotation" || t == "opting_type_annotation"
            || t == "omitting_type_annotation" || t == "adding_type_annotation"
            || t == "type_predicate_annotation" || t == "asserts_annotation"
            || t == "type_parameters" || t == "type_arguments"
            || t == "implements_clause" || t == "accessibility_modifier"
            || t == "override_modifier") {
            erases.push_back(EraseRange {
                ts_node_start_byte(node), ts_node_end_byte(node) });
            continue;
        }

        if (t == "import_statement"
            && has_direct_token(node, ts_code, "type")) {
            erases.push_back(EraseRange {
                ts_node_start_byte(node), ts_node_end_byte(node) });
            continue;
        }

        if (t == "export_statement" && is_type_only_export(node, ts_code)) {
            erases.push_back(EraseRange {
                ts_node_start_byte(node), ts_node_end_byte(node) });
            continue;
        }

        if (t == "import_specifier"
            && has_direct_token(node, ts_code, "type")) {
            erase_with_adjacent_comma(node, ts_code, erases);
            continue;
        }

        if (t == "required_parameter" && ts_node_named_child_count(node) > 0
            && node_slice(ts_code, ts_node_named_child(node, 0)) == "this") {
            erase_with_adjacent_comma(node, ts_code, erases);
            continue;
        }

        if (t == "as_expression" || t == "satisfies_expression"
            || t == "non_null_expression") {
            if (ts_node_named_child_count(node) > 0) {
                const TSNode expr = ts_node_named_child(node, 0);
                erases.push_back(EraseRange {
                    ts_node_end_byte(expr), ts_node_end_byte(node) });
                stack.push_back(expr);
            }
            continue;
        }

        if (t == "type_assertion") {
            const std::uint32_t nc = ts_node_named_child_count(node);
            if (nc >= 2) {
                const TSNode expr = ts_node_named_child(node, nc - 1);
                erases.push_back(EraseRange {
                    ts_node_start_byte(node), ts_node_start_byte(expr) });
                stack.push_back(expr);
            }
            continue;
        }

        if (t == "optional_parameter" || t == "public_field_definition"
            || t == "abstract_class_declaration") {
            const std::uint32_t cc = ts_node_child_count(node);
            for (std::uint32_t i = 0; i < cc; ++i) {
                const TSNode ch = ts_node_child(node, i);
                if (!ts_node_is_named(ch)) {
                    const std::string_view tok = node_slice(ts_code, ch);
                    if ((t == "optional_parameter" && tok == "?")
                        || (t == "public_field_definition"
                            && (tok == "?" || tok == "!" || tok == "readonly"))
                        || (t == "abstract_class_declaration"
                            && tok == "abstract")) {
                        erases.push_back(EraseRange {
                            ts_node_start_byte(ch), ts_node_end_byte(ch) });
                    }
                }
            }
        }

        const std::uint32_t cc = ts_node_named_child_count(node);
        for (std::uint32_t i = cc; i > 0; --i) {
            stack.push_back(ts_node_named_child(node, i - 1));
        }
    }

    std::string out(ts_code);
    for (const EraseRange& r : erases) {
        const std::uint32_t end = std::min<std::uint32_t>(
            r.end, static_cast<std::uint32_t>(out.size()));
        for (std::uint32_t i = r.start; i < end; ++i) {
            if (out[i] != '\n' && out[i] != '\r') {
                out[i] = ' ';
            }
        }
    }
    return out;
}

} // namespace wm
