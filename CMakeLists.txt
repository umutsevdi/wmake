cmake_minimum_required(VERSION 3.25)

project(
    webmake
    VERSION 0.1.0
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM)
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
endif()
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Debug")
endif()
if(MSVC)
    add_compile_options(/W4 /utf-8)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()
if(WIN32)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN NOGDI)
endif()

include(FetchContent)
include(CTest)

set(CMARK_TESTS OFF CACHE BOOL "" FORCE)
set(CMARK_SHARED OFF CACHE BOOL "" FORCE)
set(CMARK_STATIC ON CACHE BOOL "" FORCE)

FetchContent_Declare(
    cmark-gfm
    GIT_REPOSITORY https://github.com/github/cmark-gfm.git
    GIT_TAG 0.29.0.gfm.14
    GIT_SHALLOW TRUE
    SYSTEM
)

set(CLI11_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CLI11_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CLI11_BUILD_DOCS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    cli11
    GIT_REPOSITORY https://github.com/CLIUtils/CLI11.git
    GIT_TAG v2.7.2
    GIT_SHALLOW TRUE
    SYSTEM
)

set(DOCTEST_WITH_TESTS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    doctest
    GIT_REPOSITORY https://github.com/doctest/doctest.git
    GIT_TAG v2.5.3
    GIT_SHALLOW TRUE
    SYSTEM
)

FetchContent_Declare(
    tree-sitter
    GIT_REPOSITORY https://github.com/tree-sitter/tree-sitter.git
    GIT_TAG v0.27.3
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR non_existent_subdir
)

FetchContent_Declare(
    tree-sitter-html
    GIT_REPOSITORY https://github.com/tree-sitter/tree-sitter-html.git
    GIT_TAG v0.23.2
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR non_existent_subdir
)

set(FTXUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    ftxui
    GIT_REPOSITORY https://github.com/ArthurSonzogni/FTXUI.git
    GIT_TAG v7.0.3
    GIT_SHALLOW TRUE
    SYSTEM
)

set(HTTPLIB_REQUIRE_OPENSSL OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_OPENSSL_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_ZLIB_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_BROTLI_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_ZSTD_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_TEST OFF CACHE BOOL "" FORCE)
set(HTTPLIB_INSTALL OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    httplib
    GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
    GIT_TAG v0.73.0
    GIT_SHALLOW TRUE
    SYSTEM
)

FetchContent_MakeAvailable(cmark-gfm cli11 doctest tree-sitter tree-sitter-html ftxui httplib)

include(${doctest_SOURCE_DIR}/scripts/cmake/doctest.cmake)

add_library(webmake_cmark_gfm INTERFACE)
target_link_libraries(webmake_cmark_gfm
    INTERFACE
        libcmark-gfm-extensions_static
        libcmark-gfm_static
)
target_include_directories(webmake_cmark_gfm
    SYSTEM INTERFACE
        ${cmark-gfm_SOURCE_DIR}/src
        ${cmark-gfm_SOURCE_DIR}/extensions
        ${cmark-gfm_BINARY_DIR}/src
        ${cmark-gfm_BINARY_DIR}/extensions
)

add_library(webmake_tree_sitter STATIC
    ${tree-sitter_SOURCE_DIR}/lib/src/lib.c
    ${tree-sitter-html_SOURCE_DIR}/src/parser.c
    ${tree-sitter-html_SOURCE_DIR}/src/scanner.c
)
target_include_directories(webmake_tree_sitter
    PRIVATE
        ${tree-sitter_SOURCE_DIR}/lib/src
        ${tree-sitter-html_SOURCE_DIR}/src
    SYSTEM PUBLIC
        ${tree-sitter_SOURCE_DIR}/lib/include
)

add_library(webmake_lib STATIC
    src/platform.cpp
    src/thread_pool.cpp
    src/markdown.cpp
    src/template_engine.cpp
    src/site.cpp
    src/serve.cpp
    src/init.cpp
)

target_include_directories(webmake_lib
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(webmake_lib PUBLIC cxx_std_23)

target_compile_definitions(webmake_lib
    PUBLIC
        WEBMAKE_VERSION="${PROJECT_VERSION}"
        $<$<BOOL:${WIN32}>:NOMINMAX WIN32_LEAN_AND_MEAN>
)

target_compile_options(webmake_lib
    PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic>
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /utf-8>
)

target_link_libraries(webmake_lib
    PRIVATE
        webmake_cmark_gfm
        webmake_tree_sitter
        httplib::httplib
)

add_executable(webmake
    src/main.cpp
    src/init_ui.cpp
    src/serve_ui.cpp
)

target_compile_features(webmake PRIVATE cxx_std_23)

target_compile_options(webmake
    PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic>
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /utf-8>
)

target_link_libraries(webmake
    PRIVATE
        webmake_lib
        CLI11::CLI11
        ftxui::screen
        ftxui::dom
        ftxui::component
)

if(BUILD_TESTING)
    add_executable(webmake_tests
        tests/test_webmake.cpp
    )

    target_compile_features(webmake_tests PRIVATE cxx_std_23)

    target_compile_options(webmake_tests
        PRIVATE
            $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic>
            $<$<CXX_COMPILER_ID:MSVC>:/W4 /utf-8>
    )

    target_link_libraries(webmake_tests
        PRIVATE
            webmake_lib
            httplib::httplib
            doctest::doctest_with_main
    )

    doctest_discover_tests(webmake_tests)
endif()
