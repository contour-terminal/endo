# The front end of the strict language: it reads source and produces the typed tree of
# src/typedtree. It must not depend on CoreVM; src/CMakeLists.txt checks that.

add_library(endo-frontend STATIC
    Diagnostic.hpp
    Diagnostic.cpp
    Utf8.hpp
)

target_link_libraries(endo-frontend PUBLIC endo-typedtree endo-lexer PRIVATE unicode::unicode)
target_include_directories(endo-frontend PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

# Enable sanitizers and clang-tidy for the production library (always).
enable_sanitizers(endo-frontend)
enable_clang_tidy(endo-frontend)

# Unit tests
if(ENDO_TESTING)
    add_executable(test-endo-frontend
        test_main.cpp
        Diagnostic_test.cpp
        LexerOptions_test.cpp
    )
    target_link_libraries(test-endo-frontend endo-frontend core::testing Catch2::Catch2)
    add_test(NAME test-endo-frontend COMMAND test-endo-frontend)
    enable_sanitizers(test-endo-frontend)
    enable_clang_tidy(test-endo-frontend)
endif()
