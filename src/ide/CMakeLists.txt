# What an editor or the prompt shows about a source of the strict language: completion, hover, places
# of names, the outline and the like. It knows no protocol and no terminal.

add_library(endo-ide STATIC
    CallHierarchy.hpp
    CallHierarchy.cpp
    Completion.hpp
    Completion.cpp
    CompletionContext.hpp
    CompletionContext.cpp
    CompletionItem.hpp
    CompletionSpot.hpp
    CompletionSpot.cpp
    Definition.hpp
    Definition.cpp
    Documentation.hpp
    Documentation.cpp
    Hover.hpp
    HoverInfo.hpp
    Hover.cpp
    InlayHints.hpp
    InlayHints.cpp
    Members.hpp
    Members.cpp
    Occurrences.hpp
    Occurrences.cpp
    OpenModules.hpp
    OpenModules.cpp
    Outline.hpp
    Outline.cpp
    Regions.hpp
    Regions.cpp
    Rename.hpp
    Rename.cpp
    SemanticTokens.hpp
    SemanticTokens.cpp
    SignatureHelp.hpp
    SignatureHelp.cpp
    SymbolType.hpp
    SymbolType.cpp
    TreeWalk.hpp
    WordText.hpp
    WordText.cpp
    Words.hpp
    Words.cpp
)

target_link_libraries(endo-ide PUBLIC endo-frontend)
target_include_directories(endo-ide PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
enable_sanitizers(endo-ide)
enable_clang_tidy(endo-ide)

if(ENDO_TESTING)
    add_executable(test-endo-ide
        test_main.cpp
        CallHierarchy_test.cpp
        Completion_test.cpp
        CompletionContext_test.cpp
        CompletionSpot_test.cpp
        Corpus_test.cpp
        Definition_test.cpp
        Hover_test.cpp
        InlayHints_test.cpp
        Occurrences_test.cpp
        Outline_test.cpp
        Regions_test.cpp
        Rename_test.cpp
        SemanticTokens_test.cpp
        SignatureHelp_test.cpp
    )
    target_link_libraries(test-endo-ide endo-ide core::testing Catch2::Catch2)
    target_compile_definitions(test-endo-ide PRIVATE ENDO_STRICT_TESTS_DIR="${PROJECT_SOURCE_DIR}/tests")
    add_test(NAME test-endo-ide COMMAND test-endo-ide)
    enable_sanitizers(test-endo-ide)
    enable_clang_tidy(test-endo-ide)
endif()
