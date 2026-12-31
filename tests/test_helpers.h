#pragma once

#include "wmake.h"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib> // NOLINT(misc-include-cleaner) -- POSIX setenv/unsetenv
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace wm::test {

struct TempDir {
    std::filesystem::path path;

    explicit TempDir(std::string_view name)
    {
        static std::atomic<std::uint64_t> counter { 0 };
        const auto stamp
            = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto seq = counter.fetch_add(1, std::memory_order_relaxed);
        path           = std::filesystem::temp_directory_path()
            / (std::string(name) + "_" + std::to_string(stamp) + "_"
                + std::to_string(seq));
        std::filesystem::remove_all(path);
    }

    TempDir(const TempDir&)            = delete;
    TempDir& operator=(const TempDir&) = delete;
    TempDir(TempDir&&)                 = delete;
    TempDir& operator=(TempDir&&)      = delete;

    ~TempDir() { std::filesystem::remove_all(path); }
};

inline std::string read_all(const std::filesystem::path& path)
{
    auto res = wm::read_file(path);
    REQUIRE(res.has_value());
    return std::move(*res);
}

inline void write_file(const std::filesystem::path& path, std::string_view text)
{
    REQUIRE(wm::write_file(path, text).has_value());
}

inline void set_test_env(const char* key, const char* value)
{
#ifdef _WIN32
    _putenv_s(key, value);
#else
    setenv(key, value, 1); // NOLINT(misc-include-cleaner)
#endif
}

inline void unset_test_env(const char* key)
{
#ifdef _WIN32
    _putenv_s(key, "");
#else
    unsetenv(key); // NOLINT(misc-include-cleaner)
#endif
}

inline wm::MarkdownDoc make_doc(std::string_view rel_path,
    wm::StringMap<std::string> meta = { }, std::string html = { })
{
    wm::MarkdownDoc doc;
    doc.rel_path = rel_path;
    doc.rel_dir  = doc.rel_path.parent_path();
    if (doc.rel_dir.empty()) {
        doc.rel_dir = ".";
    }
    doc.filename  = doc.rel_path.filename().string();
    doc.slug      = doc.rel_path.stem().string();
    auto html_rel = doc.rel_path;
    html_rel.replace_extension(".html");
    doc.url  = "/" + html_rel.generic_string();
    doc.meta = std::move(meta);
    doc.meta.try_emplace("url", doc.url);
    doc.meta.try_emplace("slug", doc.slug);
    doc.html = std::move(html);
    return doc;
}

template <typename Pred> bool poll_until(Pred&& pred, int attempts = 60)
{
    for (int i = 0; i < attempts; ++i) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

} // namespace wm::test
