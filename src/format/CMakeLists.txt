# The formatters. Nothing here may depend on CoreVM; src/CMakeLists.txt checks that.

# What `.endo-format` says, which both formatters read.
add_library(endo-format-config STATIC
    FormatConfig.hpp
    FormatConfig.cpp
)
target_include_directories(endo-format-config PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
enable_sanitizers(endo-format-config)
enable_clang_tidy(endo-format-config)

# The formatter of the strict language.
add_library(endo-format STATIC
    Formatted.hpp
    LayoutCommand.cpp
    LayoutExpr.cpp
    Layouter.hpp
    LayoutStmt.cpp
    LineWriter.hpp
    LineWriter.cpp
    StrictFormatter.hpp
    StrictFormatter.cpp
    Verification.hpp
    Verification.cpp
)
target_link_libraries(endo-format PUBLIC endo-format-config PRIVATE endo-frontend)
enable_sanitizers(endo-format)
enable_clang_tidy(endo-format)

if(ENDO_TESTING)
    add_executable(test-endo-format
        test_main.cpp
        StrictFormatter_test.cpp
    )
    target_link_libraries(test-endo-format endo-format endo-frontend core::testing Catch2::Catch2)
    target_compile_definitions(test-endo-format PRIVATE ENDO_STRICT_TESTS_DIR="${PROJECT_SOURCE_DIR}/tests-strict")
    add_test(NAME test-endo-format COMMAND test-endo-format)
    enable_sanitizers(test-endo-format)
    enable_clang_tidy(test-endo-format)
endif()
