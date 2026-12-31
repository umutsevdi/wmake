#include "embedded_grammars.h"
#include "wmake.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <regex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wm {

namespace {

    enum SyntaxToken : std::uint8_t {
        SYNTAX_PLAIN,
        SYNTAX_COMMENT,
        SYNTAX_KEYWORD,
        SYNTAX_CLASS,
        SYNTAX_FUNCTION,
        SYNTAX_STRING,
        SYNTAX_NUMBER,
    };

    enum PredicateKind : std::uint8_t {
        PRED_EQUAL,
        PRED_NOT_EQUAL,
        PRED_ANY_OF,
        PRED_NOT_ANY_OF,
        PRED_MATCH,
        PRED_NOT_MATCH,
    };

    struct TsQueryDeleter {
        void operator()(TSQuery* q) const noexcept { ts_query_delete(q); }
    };

    struct TsParserDeleter {
        void operator()(TSParser* p) const noexcept { ts_parser_delete(p); }
    };

    struct TsTreeDeleter {
        void operator()(TSTree* t) const noexcept { ts_tree_delete(t); }
    };

    struct TsCursorDeleter {
        void operator()(TSQueryCursor* c) const noexcept
        {
            ts_query_cursor_delete(c);
        }
    };

    using TsQueryPtr  = std::unique_ptr<TSQuery, TsQueryDeleter>;
    using TsParserPtr = std::unique_ptr<TSParser, TsParserDeleter>;
    using TsTreePtr   = std::unique_ptr<TSTree, TsTreeDeleter>;
    using TsCursorPtr = std::unique_ptr<TSQueryCursor, TsCursorDeleter>;

    struct PredicateStep {
        bool is_capture        = false;
        std::uint32_t value_id = 0;
    };

    struct CompiledPredicate {
        PredicateKind kind = PRED_EQUAL;
        std::optional<std::uint32_t> capture_index;
        std::string capture;
        std::string field;
        std::vector<std::string> values;
        std::optional<std::regex> regex;
    };

    using PredicateSet = std::vector<std::vector<CompiledPredicate>>;

    struct LanguageRuntime {
        const embedded::SyntaxGrammarEntry* spec = nullptr;
        std::once_flag init_once;
        const TSLanguage* language = nullptr;
        TsQueryPtr query;
        PredicateSet predicates;
    };

    struct ThreadSyntaxCache {
        TsParserPtr parser;
        TsCursorPtr cursor;
    };

    constexpr std::string_view DEFAULT_STYLESHEET = R"(
:where(:root){--wm-code-bg:#f6f8fa;--wm-code-fg:#24292f;--wm-code-font:ui-monospace,SFMono-Regular,Menlo,Consolas,monospace;--wm-color-keyword:#cf222e;--wm-color-class:#953800;--wm-color-function:#8250df;--wm-color-string:#0a3069;--wm-color-number:#0550ae;--wm-color-comment:#6e7781;}
@media (prefers-color-scheme:dark){:where(:root:not([data-theme="light"]):not(.light)){--wm-code-bg:#16161a;--wm-code-fg:#e4e4e7;--wm-color-keyword:#f472b6;--wm-color-class:#fbbf24;--wm-color-function:#60a5fa;--wm-color-string:#4ade80;--wm-color-number:#c084fc;--wm-color-comment:#71717a;}}
:where(:root[data-theme="dark"],:root.dark){--wm-code-bg:#16161a;--wm-code-fg:#e4e4e7;--wm-color-keyword:#f472b6;--wm-color-class:#fbbf24;--wm-color-function:#60a5fa;--wm-color-string:#4ade80;--wm-color-number:#c084fc;--wm-color-comment:#71717a;}
:where(pre.wm-code){background:var(--wm-code-bg);color:var(--wm-code-fg);font-family:var(--wm-code-font);overflow-x:auto;}
:where(pre.wm-code code){font-family:var(--wm-code-font);color:inherit;background:none;}
:where(.wm-hl-keyword){color:var(--wm-color-keyword);}
:where(.wm-hl-class){color:var(--wm-color-class);}
:where(.wm-hl-function){color:var(--wm-color-function);}
:where(.wm-hl-string){color:var(--wm-color-string);}
:where(.wm-hl-number){color:var(--wm-color-number);}
:where(.wm-hl-comment){color:var(--wm-color-comment);font-style:italic;}
)";

    constexpr char ascii_tolower(unsigned char ch) noexcept
    {
        if (ch >= 'A' && ch <= 'Z') {
            return static_cast<char>(ch + ('a' - 'A'));
        }
        return static_cast<char>(ch);
    }

    std::string normalize_lang_hint(std::string_view hint)
    {
        while (!hint.empty()
            && (hint.front() == ' ' || hint.front() == '\t'
                || hint.front() == '\r' || hint.front() == '\n')) {
            hint.remove_prefix(1);
        }
        const std::size_t end = hint.find_first_of(" \t\r\n{");
        if (end != std::string_view::npos) {
            hint = hint.substr(0, end);
        }
        if (!hint.empty() && hint.front() == '.') {
            hint.remove_prefix(1);
        }
        std::string lowered;
        lowered.reserve(hint.size());
        for (const unsigned char ch : hint) {
            lowered.push_back(ascii_tolower(ch));
        }
        return lowered;
    }

    std::string_view capture_name_view(
        const TSQuery* query, std::uint32_t id) noexcept
    {
        std::uint32_t length = 0;
        const char* name     = ts_query_capture_name_for_id(query, id, &length);
        return name != nullptr ? std::string_view(name, length)
                               : std::string_view { };
    }

    std::string query_string_value(const TSQuery* query, std::uint32_t id)
    {
        std::uint32_t length = 0;
        const char* val      = ts_query_string_value_for_id(query, id, &length);
        return val != nullptr ? std::string(val, length) : std::string { };
    }

    std::optional<std::uint32_t> find_capture_index(
        const TSQuery* query, std::string_view name) noexcept
    {
        const std::uint32_t count = ts_query_capture_count(query);
        for (std::uint32_t id = 0; id < count; ++id) {
            if (capture_name_view(query, id) == name) {
                return id;
            }
        }
        return std::nullopt;
    }

    std::string lua_pattern_to_regex(std::string_view pattern)
    {
        std::string out;
        out.reserve(pattern.size());
        for (std::size_t i = 0; i < pattern.size(); ++i) {
            if (pattern[i] != '%' || i + 1 == pattern.size()) {
                out.push_back(pattern[i]);
                continue;
            }
            switch (pattern[++i]) {
            case 'u': out += "A-Z"; break;
            case 'l': out += "a-z"; break;
            case 'd': out += "0-9"; break;
            case 'w': out += "A-Za-z0-9_"; break;
            default: out.push_back(pattern[i]); break;
            }
        }
        return out;
    }

    PredicateSet compile_predicates(const TSQuery* query)
    {
        PredicateSet predicates(ts_query_pattern_count(query));
        for (std::uint32_t pattern = 0; pattern < predicates.size();
            ++pattern) {
            std::uint32_t step_count = 0;
            const TSQueryPredicateStep* steps
                = ts_query_predicates_for_pattern(query, pattern, &step_count);
            std::vector<std::vector<PredicateStep>> groups;
            std::vector<PredicateStep> current;
            for (std::uint32_t i = 0; i < step_count; ++i) {
                if (steps[i].type == TSQueryPredicateStepTypeDone) {
                    groups.push_back(std::move(current));
                    current.clear();
                    continue;
                }
                current.push_back(PredicateStep {
                    steps[i].type == TSQueryPredicateStepTypeCapture,
                    steps[i].value_id });
            }
            if (!current.empty()) {
                groups.push_back(std::move(current));
            }

            for (const auto& group : groups) {
                if (group.empty() || group.front().is_capture) {
                    continue;
                }
                std::string op
                    = query_string_value(query, group.front().value_id);
                if (op.starts_with('#')) {
                    op.erase(0, 1);
                }

                std::optional<PredicateKind> kind;
                bool is_lua = false;
                if (op == "eq?") {
                    kind = PRED_EQUAL;
                } else if (op == "not-eq?") {
                    kind = PRED_NOT_EQUAL;
                } else if (op == "any-of?") {
                    kind = PRED_ANY_OF;
                } else if (op == "not-any-of?") {
                    kind = PRED_NOT_ANY_OF;
                } else if (op == "match?") {
                    kind = PRED_MATCH;
                } else if (op == "lua-match?") {
                    kind   = PRED_MATCH;
                    is_lua = true;
                } else if (op == "not-match?") {
                    kind = PRED_NOT_MATCH;
                } else if (op == "not-lua-match?") {
                    kind   = PRED_NOT_MATCH;
                    is_lua = true;
                }
                if (!kind.has_value()) {
                    continue;
                }

                std::optional<std::uint32_t> capture_id;
                std::vector<std::string> values;
                for (std::size_t at = 1; at < group.size(); ++at) {
                    if (group[at].is_capture && !capture_id.has_value()) {
                        capture_id = group[at].value_id;
                    } else if (!group[at].is_capture) {
                        values.push_back(
                            query_string_value(query, group[at].value_id));
                    }
                }
                if (!capture_id.has_value() || values.empty()) {
                    continue;
                }

                CompiledPredicate pred;
                pred.kind = *kind;
                pred.capture
                    = std::string(capture_name_view(query, *capture_id));
                const std::size_t dot = pred.capture.find('.');
                if (dot != std::string::npos) {
                    pred.field = pred.capture.substr(dot + 1);
                    pred.capture.erase(dot);
                    pred.capture_index
                        = find_capture_index(query, pred.capture);
                } else {
                    pred.capture_index = *capture_id;
                }
                pred.values = std::move(values);
                if (pred.kind == PRED_MATCH || pred.kind == PRED_NOT_MATCH) {
                    const std::string pat = is_lua
                        ? lua_pattern_to_regex(pred.values.front())
                        : pred.values.front();
                    try {
                        pred.regex.emplace(pat);
                    } catch (const std::regex_error&) {
                        continue;
                    }
                }
                predicates[pattern].push_back(std::move(pred));
            }
        }
        return predicates;
    }

    std::string_view node_text(
        std::string_view code, const TSNode& node) noexcept
    {
        const std::uint32_t begin = ts_node_start_byte(node);
        const std::uint32_t end   = ts_node_end_byte(node);
        if (begin > end || end > code.size()) {
            return { };
        }
        return code.substr(begin, end - begin);
    }

    std::string_view field_text(std::string_view code, const TSNode& node,
        std::string_view field) noexcept
    {
        const std::uint32_t children = ts_node_child_count(node);
        for (std::uint32_t child = 0; child < children; ++child) {
            const char* name = ts_node_field_name_for_child(node, child);
            if (name != nullptr && field == name) {
                const TSNode found = ts_node_child(node, child);
                if (!ts_node_is_null(found)) {
                    return node_text(code, found);
                }
            }
        }
        return { };
    }

    std::string_view predicate_text(const TSQuery* query,
        const TSQueryMatch& match, std::string_view code,
        const CompiledPredicate& pred) noexcept
    {
        for (std::uint16_t i = 0; i < match.capture_count; ++i) {
            const TSQueryCapture& captured = match.captures[i];
            const bool matched             = pred.capture_index.has_value()
                ? captured.index == *pred.capture_index
                : capture_name_view(query, captured.index) == pred.capture;
            if (!matched) {
                continue;
            }
            return pred.field.empty()
                ? node_text(code, captured.node)
                : field_text(code, captured.node, pred.field);
        }
        return { };
    }

    bool predicates_hold(const PredicateSet& predicates, const TSQuery* query,
        const TSQueryMatch& match, std::string_view code)
    {
        if (match.pattern_index >= predicates.size()) {
            return true;
        }
        for (const CompiledPredicate& pred : predicates[match.pattern_index]) {
            const std::string_view body
                = predicate_text(query, match, code, pred);
            bool matched = true;
            switch (pred.kind) {
            case PRED_EQUAL:
            case PRED_NOT_EQUAL: matched = body == pred.values.front(); break;
            case PRED_ANY_OF:
            case PRED_NOT_ANY_OF:
                matched
                    = std::ranges::find(pred.values, body) != pred.values.end();
                break;
            case PRED_MATCH:
            case PRED_NOT_MATCH:
                matched = pred.regex.has_value()
                    && std::regex_search(body.begin(), body.end(), *pred.regex);
                break;
            }
            if (pred.kind == PRED_NOT_EQUAL || pred.kind == PRED_NOT_ANY_OF
                || pred.kind == PRED_NOT_MATCH) {
                matched = !matched;
            }
            if (!matched) {
                return false;
            }
        }
        return true;
    }

    constexpr SyntaxToken classify_capture(std::string_view capture) noexcept
    {
        if (capture.starts_with("comment")) {
            return SYNTAX_COMMENT;
        }
        if (capture == "string.special.key" || capture.starts_with("property")
            || capture.starts_with("attribute")
            || capture.starts_with("function") || capture.starts_with("method")
            || capture.starts_with("label")) {
            return SYNTAX_FUNCTION;
        }
        if (capture.starts_with("string") || capture.starts_with("character")
            || capture.starts_with("escape")) {
            return SYNTAX_STRING;
        }
        if (capture.starts_with("number") || capture.starts_with("float")
            || capture.starts_with("constant") || capture == "boolean") {
            return SYNTAX_NUMBER;
        }
        if (capture.starts_with("type") || capture.starts_with("constructor")
            || capture.starts_with("tag") || capture == "module"
            || capture == "namespace" || capture == "variable.builtin") {
            return SYNTAX_CLASS;
        }
        if (capture.starts_with("keyword") || capture.starts_with("conditional")
            || capture.starts_with("repeat") || capture.starts_with("include")
            || capture.starts_with("exception")
            || capture.starts_with("preproc")
            || capture.starts_with("storage")) {
            return SYNTAX_KEYWORD;
        }
        return SYNTAX_PLAIN;
    }

    constexpr std::string_view token_class(SyntaxToken token) noexcept
    {
        switch (token) {
        case SYNTAX_COMMENT: return "wm-hl-comment";
        case SYNTAX_KEYWORD: return "wm-hl-keyword";
        case SYNTAX_CLASS: return "wm-hl-class";
        case SYNTAX_FUNCTION: return "wm-hl-function";
        case SYNTAX_STRING: return "wm-hl-string";
        case SYNTAX_NUMBER: return "wm-hl-number";
        case SYNTAX_PLAIN: return "";
        }
        return "";
    }

    void append_html_escaped(std::string& out, std::string_view text)
    {
        for (const char ch : text) {
            switch (ch) {
            case '&': out.append("&amp;"); break;
            case '<': out.append("&lt;"); break;
            case '>': out.append("&gt;"); break;
            case '"': out.append("&quot;"); break;
            default: out.push_back(ch); break;
            }
        }
    }

    std::vector<std::unique_ptr<LanguageRuntime>>& language_registry()
    {
        static std::vector<std::unique_ptr<LanguageRuntime>> registry = [] {
            std::vector<std::unique_ptr<LanguageRuntime>> items;
            const std::span<const embedded::SyntaxGrammarEntry> specs(
                embedded::ALL_SYNTAX_GRAMMARS);
            items.reserve(specs.size());
            for (const embedded::SyntaxGrammarEntry& spec : specs) {
                auto rt  = std::make_unique<LanguageRuntime>();
                rt->spec = &spec;
                items.push_back(std::move(rt));
            }
            return items;
        }();
        return registry;
    }

    LanguageRuntime* find_language(std::string_view hint)
    {
        const std::string key = normalize_lang_hint(hint);
        if (key.empty()) {
            return nullptr;
        }
        for (const auto& entry : language_registry()) {
            const embedded::SyntaxGrammarEntry* spec = entry->spec;
            if (spec->name == key) {
                return entry.get();
            }
            if (std::ranges::find(spec->aliases, key) != spec->aliases.end()) {
                return entry.get();
            }
        }
        return nullptr;
    }

    void ensure_initialized(LanguageRuntime& rt)
    {
        std::call_once(rt.init_once, [&rt] {
            rt.language = rt.spec->load_language();
            if (rt.language == nullptr || rt.spec->highlight_query.empty()) {
                return;
            }
            std::uint32_t err_offset = 0;
            TSQueryError err_type    = TSQueryErrorNone;
            rt.query.reset(
                ts_query_new(rt.language, rt.spec->highlight_query.data(),
                    static_cast<std::uint32_t>(rt.spec->highlight_query.size()),
                    &err_offset, &err_type));
            if (rt.query) {
                rt.predicates = compile_predicates(rt.query.get());
            }
        });
    }

    ThreadSyntaxCache& thread_cache()
    {
        thread_local ThreadSyntaxCache cache;
        if (!cache.parser) {
            cache.parser.reset(ts_parser_new());
        }
        if (!cache.cursor) {
            cache.cursor.reset(ts_query_cursor_new());
        }
        return cache;
    }

} // namespace

bool syntax_language_supported(std::string_view lang)
{
    return find_language(lang) != nullptr;
}

std::vector<std::string_view> syntax_supported_languages()
{
    const auto& registry = language_registry();
    std::vector<std::string_view> names;
    names.reserve(registry.size());
    for (const auto& entry : registry) {
        names.push_back(entry->spec->name);
    }
    return names;
}

std::string_view syntax_default_stylesheet() noexcept
{
    return DEFAULT_STYLESHEET;
}

std::optional<HighlightResult> highlight_code_html(
    std::string_view code, std::string_view lang)
{
    LanguageRuntime* rt = find_language(lang);
    if (rt == nullptr) {
        return std::nullopt;
    }
    ensure_initialized(*rt);
    if (rt->language == nullptr || !rt->query) {
        return std::nullopt;
    }

    std::vector<SyntaxToken> tokens(code.size(), SYNTAX_PLAIN);
    if (!code.empty()
        && code.size() <= std::numeric_limits<std::uint32_t>::max()) {
        ThreadSyntaxCache& cache = thread_cache();
        if (cache.parser && cache.cursor
            && ts_parser_set_language(cache.parser.get(), rt->language)) {
            const TsTreePtr tree(ts_parser_parse_string(cache.parser.get(),
                nullptr, code.data(), static_cast<std::uint32_t>(code.size())));
            if (tree) {
                ts_query_cursor_exec(cache.cursor.get(), rt->query.get(),
                    ts_tree_root_node(tree.get()));

                std::vector<std::uint32_t> span_sizes(
                    code.size(), std::numeric_limits<std::uint32_t>::max());
                std::vector<std::uint8_t> specificities(code.size(), 0);
                TSQueryMatch match { };
                std::uint32_t capture_index = 0;
                while (ts_query_cursor_next_capture(
                    cache.cursor.get(), &match, &capture_index)) {
                    if (!predicates_hold(
                            rt->predicates, rt->query.get(), match, code)) {
                        continue;
                    }
                    const TSQueryCapture& cap = match.captures[capture_index];
                    const std::uint32_t begin = ts_node_start_byte(cap.node);
                    const std::uint32_t end   = ts_node_end_byte(cap.node);
                    if (begin >= end || end > code.size()) {
                        continue;
                    }
                    const std::string_view cap_name
                        = capture_name_view(rt->query.get(), cap.index);
                    const SyntaxToken tok = classify_capture(cap_name);
                    if (tok == SYNTAX_PLAIN) {
                        continue;
                    }
                    const auto spec = static_cast<std::uint8_t>(
                        std::ranges::count(cap_name, '.'));
                    const std::uint32_t span_size = end - begin;
                    for (std::uint32_t i = begin; i < end; ++i) {
                        if (span_size < span_sizes[i]
                            || (span_size == span_sizes[i]
                                && spec >= specificities[i])) {
                            tokens[i]        = tok;
                            span_sizes[i]    = span_size;
                            specificities[i] = spec;
                        }
                    }
                }
            }
        }
    }

    std::string html;
    html.reserve(code.size() + code.size() / 2);

    std::size_t pos = 0;
    while (pos < code.size()) {
        const SyntaxToken tok = tokens[pos];
        std::size_t next      = pos + 1;
        while (next < code.size() && tokens[next] == tok) {
            ++next;
        }
        const std::string_view chunk = code.substr(pos, next - pos);
        const std::string_view cls   = token_class(tok);
        if (cls.empty()) {
            append_html_escaped(html, chunk);
        } else {
            html.append("<span class=\"");
            html.append(cls);
            html.append("\">");
            append_html_escaped(html, chunk);
            html.append("</span>");
        }
        pos = next;
    }

    return HighlightResult { std::move(html), std::string(rt->spec->name) };
}

} // namespace wm
