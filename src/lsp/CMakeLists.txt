# Endo LSP Server Library
# Provides Language Server Protocol support for Endo shell scripts.
# Reuses the endo language library for lexing, parsing, and AST.

add_library(endo-lsp STATIC
    # LSP protocol types
    LspTypes.hpp

    # Shared utilities
    AstWalker.hpp
    LspUtils.hpp

    # Language intelligence providers
    SymbolCollector.hpp
    SymbolCollector.cpp
    DiagnosticsProvider.hpp
    DiagnosticsProvider.cpp
    SemanticTokens.hpp
    SemanticTokens.cpp
    HoverProvider.hpp
    HoverProvider.cpp
    DefinitionProvider.hpp
    DefinitionProvider.cpp
    ReferencesProvider.hpp
    ReferencesProvider.cpp
    SignatureHelpProvider.hpp
    SignatureHelpProvider.cpp
    DocumentHighlightProvider.hpp
    DocumentHighlightProvider.cpp
    DocumentSymbolProvider.hpp
    DocumentSymbolProvider.cpp
    RenameProvider.hpp
    RenameProvider.cpp
    CompletionProvider.hpp
    CompletionProvider.cpp
    FormattingProvider.hpp
    FormattingProvider.cpp
    InlayHintProvider.hpp
    InlayHintProvider.cpp
    FoldingRangeProvider.hpp
    FoldingRangeProvider.cpp
    SelectionRangeProvider.hpp
    SelectionRangeProvider.cpp
    CodeActionProvider.hpp
    CodeActionProvider.cpp
    RangeFormattingProvider.hpp
    RangeFormattingProvider.cpp
    OnTypeFormattingProvider.hpp
    OnTypeFormattingProvider.cpp
    WorkspaceSymbolProvider.hpp
    WorkspaceSymbolProvider.cpp
    CallHierarchyProvider.hpp
    CallHierarchyProvider.cpp
    TypeDefinitionProvider.hpp
    TypeDefinitionProvider.cpp
    DocumentLinkProvider.hpp
    DocumentLinkProvider.cpp
    CodeLensProvider.hpp
    CodeLensProvider.cpp
    ProgressReporter.hpp
    ProgressReporter.cpp
    InlineValueProvider.hpp
    InlineValueProvider.cpp

    # Server core
    LspServer.hpp
    LspServer.cpp
)

target_link_libraries(endo-lsp PUBLIC endo-editor-protocol endo nlohmann_json::nlohmann_json)
target_include_directories(endo-lsp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

# Enable sanitizers and clang-tidy for the production library (always).
enable_sanitizers(endo-lsp)
enable_clang_tidy(endo-lsp)

# The language server for the strict language, which takes the place of the one above with
# ENDO_ISOLINE_SHELL. It is always built, so that its tests run in every configuration.
add_library(endo-lsp-strict STATIC
    FileUri.hpp
    FileUri.cpp
    LspTypes.hpp
    StrictLspServer.hpp
    StrictLspServer.cpp
)
target_link_libraries(endo-lsp-strict PUBLIC endo-ide core::platform nlohmann_json::nlohmann_json
                                      PRIVATE endo-editor-protocol endo-format core::base)
target_include_directories(endo-lsp-strict PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
enable_sanitizers(endo-lsp-strict)
enable_clang_tidy(endo-lsp-strict)

# Tests
if(ENDO_TESTING)
    add_executable(test-endo-lsp-strict
        test_main.cpp
        StrictLspServer_test.cpp
    )
    target_link_libraries(test-endo-lsp-strict endo-lsp-strict endo-editor-protocol core::testing Catch2::Catch2)
    add_test(NAME test-endo-lsp-strict COMMAND test-endo-lsp-strict)
    enable_sanitizers(test-endo-lsp-strict)
    enable_clang_tidy(test-endo-lsp-strict)

    add_executable(test-endo-lsp
        test_main.cpp
        LspServer_test.cpp
    )
    target_link_libraries(test-endo-lsp endo-lsp core::testing Catch2::Catch2)
    add_test(NAME test-endo-lsp COMMAND test-endo-lsp)
    enable_sanitizers(test-endo-lsp)
    enable_clang_tidy(test-endo-lsp)
endif()
