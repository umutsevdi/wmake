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

include(CTest)

set(WM_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${WM_GENERATED_DIR}")

include(cmake/deps.cmake)
include(cmake/grammars.cmake)
include(cmake/templates.cmake)

add_library(wmake_lib STATIC
    src/platform.cpp
    src/thread_pool.cpp
    src/syntax.cpp
    src/assets.cpp
    src/markdown.cpp
    src/template_engine.cpp
    src/site.cpp
    src/serve.cpp
    src/init.cpp
)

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
