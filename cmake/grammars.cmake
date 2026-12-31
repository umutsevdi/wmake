option(WMAKE_STRICT_GRAMMARS "Fail configure if any syntax grammar fails to download" OFF)

find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)

set(WM_GRAMMAR_GENERATOR "${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate_grammars.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${WM_GRAMMAR_GENERATOR}")

set(WM_GRAMMAR_ARGS
    --cache-dir "${CMAKE_BINARY_DIR}/_deps/ts_grammars"
    --html-dir "${tree-sitter-html_SOURCE_DIR}"
    --output-dir "${WM_GENERATED_DIR}"
)
if(WMAKE_STRICT_GRAMMARS)
    list(APPEND WM_GRAMMAR_ARGS --strict)
endif()

execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${WM_GRAMMAR_GENERATOR}" ${WM_GRAMMAR_ARGS}
    COMMAND_ERROR_IS_FATAL ANY
)
include("${WM_GENERATED_DIR}/grammars_sources.cmake")

add_library(wmake_tree_sitter STATIC
    ${tree-sitter_SOURCE_DIR}/lib/src/lib.c
    ${tree-sitter-html_SOURCE_DIR}/src/parser.c
    ${tree-sitter-html_SOURCE_DIR}/src/scanner.c
    ${WM_SYNTAX_GRAMMAR_SOURCES}
)

foreach(WM_TS_SRC
    ${tree-sitter-html_SOURCE_DIR}/src/parser.c
    ${tree-sitter-html_SOURCE_DIR}/src/scanner.c
    ${WM_SYNTAX_GRAMMAR_SOURCES})
    get_filename_component(WM_TS_DIR "${WM_TS_SRC}" DIRECTORY)
    set_property(SOURCE "${WM_TS_SRC}" APPEND PROPERTY INCLUDE_DIRECTORIES "${WM_TS_DIR}")
endforeach()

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
)
target_include_directories(wmake_tree_sitter
    SYSTEM PUBLIC
        ${tree-sitter_SOURCE_DIR}/lib/include
)

message(STATUS "wmake syntax highlighting: ${WM_SYNTAX_GRAMMAR_COUNT} languages baked in")
