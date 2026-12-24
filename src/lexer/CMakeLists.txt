# Lexical analysis, for the front end, highlighting and completion.
add_library(endo-lexer STATIC
    CommentTrivia.hpp
    ContextAwareTokenizer.cpp ContextAwareTokenizer.hpp
    Lexer.cpp Lexer.hpp
    TokenClassification.hpp
)
target_link_libraries(endo-lexer PUBLIC core::base unicode::unicode)
target_include_directories(endo-lexer PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
if(ENDO_TRACE_LEXER)
    target_compile_definitions(endo-lexer PUBLIC ENDO_TRACE_LEXER)
endif()
enable_sanitizers(endo-lexer)
enable_clang_tidy(endo-lexer)

if(ENDO_TESTING)
    add_executable(test-endo-lexer
        ../runtime/test_main.cpp
        ContextAwareTokenizer_test.cpp
        Lexer_test.cpp
    )
    target_link_libraries(test-endo-lexer endo-lexer core::testing Catch2::Catch2)
    add_test(NAME test-endo-lexer COMMAND test-endo-lexer)
    enable_sanitizers(test-endo-lexer)
    enable_clang_tidy(test-endo-lexer)
endif()
