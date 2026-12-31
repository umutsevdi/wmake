#pragma once

#include <tree_sitter/api.h>

#include <cstdint>
#include <memory>
#include <string_view>

namespace wm {

struct TsParserDeleter {
    void operator()(TSParser* p) const noexcept { ts_parser_delete(p); }
};

struct TsTreeDeleter {
    void operator()(TSTree* t) const noexcept { ts_tree_delete(t); }
};

struct TsQueryDeleter {
    void operator()(TSQuery* q) const noexcept { ts_query_delete(q); }
};

struct TsCursorDeleter {
    void operator()(TSQueryCursor* c) const noexcept
    {
        ts_query_cursor_delete(c);
    }
};

using TsParserPtr = std::unique_ptr<TSParser, TsParserDeleter>;
using TsTreePtr   = std::unique_ptr<TSTree, TsTreeDeleter>;
using TsQueryPtr  = std::unique_ptr<TSQuery, TsQueryDeleter>;
using TsCursorPtr = std::unique_ptr<TSQueryCursor, TsCursorDeleter>;

[[nodiscard]] inline std::string_view ts_node_text(
    TSNode node, std::string_view src) noexcept
{
    const std::uint32_t start = ts_node_start_byte(node);
    const std::uint32_t end   = ts_node_end_byte(node);
    if (start > end || end > src.size()) {
        return { };
    }
    return src.substr(start, end - start);
}

} // namespace wm
