cmake_minimum_required(VERSION 3.25)

project(
    wmake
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
    add_compile_options(/utf-8)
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

add_library(wmake_cmark_gfm INTERFACE)
target_link_libraries(wmake_cmark_gfm
    INTERFACE
        libcmark-gfm-extensions_static
        libcmark-gfm_static
)
target_include_directories(wmake_cmark_gfm
    SYSTEM INTERFACE
        ${cmark-gfm_SOURCE_DIR}/src
        ${cmark-gfm_SOURCE_DIR}/extensions
        ${cmark-gfm_BINARY_DIR}/src
        ${cmark-gfm_BINARY_DIR}/extensions
)

add_library(wmake_tree_sitter STATIC
    ${tree-sitter_SOURCE_DIR}/lib/src/lib.c
    ${tree-sitter-html_SOURCE_DIR}/src/parser.c
    ${tree-sitter-html_SOURCE_DIR}/src/scanner.c
)
set_target_properties(wmake_tree_sitter PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
)
target_compile_definitions(wmake_tree_sitter
    PRIVATE
        _POSIX_C_SOURCE=200112L
        _DEFAULT_SOURCE
        _BSD_SOURCE
        _DARWIN_C_SOURCE
)
target_compile_options(wmake_tree_sitter
    PRIVATE
        $<$<C_COMPILER_ID:MSVC>:/w>
        $<$<C_COMPILER_ID:GNU,Clang,AppleClang>:-w>
)
target_include_directories(wmake_tree_sitter
    PRIVATE
        ${tree-sitter_SOURCE_DIR}/lib/src
        ${tree-sitter-html_SOURCE_DIR}/src
)
target_include_directories(wmake_tree_sitter
    SYSTEM PUBLIC
        ${tree-sitter_SOURCE_DIR}/lib/include
)

add_library(wmake_lib STATIC
    src/platform.cpp
    src/thread_pool.cpp
    src/markdown.cpp
    src/template_engine.cpp
    src/site.cpp
    src/serve.cpp
    src/init.cpp
)

set(WM_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(WM_TEMPLATES_HEADER "${WM_GENERATED_DIR}/embedded_templates.h")
file(MAKE_DIRECTORY "${WM_GENERATED_DIR}")

file(GLOB WM_TEMPLATE_DIRS LIST_DIRECTORIES true CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/templates/*")
list(SORT WM_TEMPLATE_DIRS)

set(WM_EMBED_CODE "#pragma once\n\n#include \"wmake.h\"\n\n#include <array>\n#include <cstddef>\n#include <span>\n#include <string_view>\n\nnamespace wm::embedded {\n\n")
set(WM_TEMPLATE_ENTRIES "")
set(WM_FILE_IDX 0)
set(WM_TMPL_IDX 0)

foreach(WM_TMPL_DIR ${WM_TEMPLATE_DIRS})
    if(NOT IS_DIRECTORY "${WM_TMPL_DIR}")
        continue()
    endif()
    get_filename_component(WM_TMPL_NAME "${WM_TMPL_DIR}" NAME)
    file(GLOB_RECURSE WM_TMPL_FILES CONFIGURE_DEPENDS "${WM_TMPL_DIR}/*")
    list(SORT WM_TMPL_FILES)

    set(WM_FILE_ENTRIES "")
    set(WM_FILE_COUNT 0)
    foreach(WM_FILE ${WM_TMPL_FILES})
        if(IS_DIRECTORY "${WM_FILE}")
            continue()
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${WM_FILE}")
        file(RELATIVE_PATH WM_REL "${WM_TMPL_DIR}" "${WM_FILE}")
        file(READ "${WM_FILE}" WM_HEX HEX)
        string(LENGTH "${WM_HEX}" WM_HEX_LEN)
        math(EXPR WM_BYTE_LEN "${WM_HEX_LEN} / 2")

        if(WM_BYTE_LEN GREATER 0)
            string(REGEX REPLACE "([0-9a-f][0-9a-f])" "static_cast<char>(0x\\1)," WM_BYTES "${WM_HEX}")
            string(APPEND WM_EMBED_CODE "inline constexpr std::array<char, ${WM_BYTE_LEN}> FILE_DATA_${WM_FILE_IDX} = { ${WM_BYTES} };\n")
            string(APPEND WM_FILE_ENTRIES "    TemplateFileEntry { \"${WM_REL}\", std::string_view(FILE_DATA_${WM_FILE_IDX}.data(), FILE_DATA_${WM_FILE_IDX}.size()) },\n")
        else()
            string(APPEND WM_FILE_ENTRIES "    TemplateFileEntry { \"${WM_REL}\", std::string_view {} },\n")
        endif()

        math(EXPR WM_FILE_IDX "${WM_FILE_IDX} + 1")
        math(EXPR WM_FILE_COUNT "${WM_FILE_COUNT} + 1")
    endforeach()

    string(APPEND WM_EMBED_CODE "inline constexpr std::array<TemplateFileEntry, ${WM_FILE_COUNT}> TMPL_FILES_${WM_TMPL_IDX} = {\n${WM_FILE_ENTRIES}};\n\n")
    string(APPEND WM_TEMPLATE_ENTRIES "    TemplateEntry { \"${WM_TMPL_NAME}\", TMPL_FILES_${WM_TMPL_IDX} },\n")
    math(EXPR WM_TMPL_IDX "${WM_TMPL_IDX} + 1")
endforeach()

string(APPEND WM_EMBED_CODE "inline constexpr std::array<TemplateEntry, ${WM_TMPL_IDX}> ALL_TEMPLATES = {\n${WM_TEMPLATE_ENTRIES}};\n\n} // namespace wm::embedded\n")

set(WM_WRITE_EMBED TRUE)
if(EXISTS "${WM_TEMPLATES_HEADER}")
    file(READ "${WM_TEMPLATES_HEADER}" WM_EXISTING_EMBED)
    if("${WM_EXISTING_EMBED}" STREQUAL "${WM_EMBED_CODE}")
        set(WM_WRITE_EMBED FALSE)
    endif()
endif()
if(WM_WRITE_EMBED)
    file(WRITE "${WM_TEMPLATES_HEADER}" "${WM_EMBED_CODE}")
endif()

target_include_directories(wmake_lib
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
        ${WM_GENERATED_DIR}
)

target_compile_features(wmake_lib PUBLIC cxx_std_23)

target_compile_definitions(wmake_lib
    PUBLIC
        WMAKE_VERSION="${PROJECT_VERSION}"
        $<$<BOOL:${WIN32}>:NOMINMAX WIN32_LEAN_AND_MEAN>
)

target_compile_options(wmake_lib
    PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic>
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /utf-8>
)

target_link_libraries(wmake_lib
    PRIVATE
        wmake_cmark_gfm
        wmake_tree_sitter
        httplib::httplib
)

add_executable(wmake
    src/main.cpp
    src/init_ui.cpp
    src/serve_ui.cpp
)

target_compile_features(wmake PRIVATE cxx_std_23)

target_compile_options(wmake
    PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic>
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /utf-8>
)

target_link_libraries(wmake
    PRIVATE
        wmake_lib
        CLI11::CLI11
        ftxui::screen
        ftxui::dom
        ftxui::component
)

if(BUILD_TESTING)
    add_executable(wmake_tests
        tests/test_wmake.cpp
    )

    target_compile_features(wmake_tests PRIVATE cxx_std_23)

    target_compile_options(wmake_tests
        PRIVATE
            $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic>
            $<$<CXX_COMPILER_ID:MSVC>:/W4 /utf-8>
    )

    target_link_libraries(wmake_tests
        PRIVATE
            wmake_lib
            httplib::httplib
            doctest::doctest_with_main
    )

    doctest_discover_tests(wmake_tests)
endif()
