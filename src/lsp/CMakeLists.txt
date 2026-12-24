# The language server.
add_library(endo-lsp STATIC
    FileUri.hpp
    FileUri.cpp
    LspTypes.hpp
    MessageQueue.hpp
    MessageQueue.cpp
    Protocol.hpp
    Protocol.cpp
    StrictLspEditing.cpp
    StrictLspNavigation.cpp
    StrictLspServer.hpp
    StrictLspServer.cpp
    Workspace.hpp
    Workspace.cpp
)
target_link_libraries(endo-lsp PUBLIC endo-ide core::platform nlohmann_json::nlohmann_json
                                      PRIVATE endo-editor-protocol endo-format core::base Threads::Threads)
target_include_directories(endo-lsp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
enable_sanitizers(endo-lsp)
enable_clang_tidy(endo-lsp)

# Tests
if(ENDO_TESTING)
    add_executable(test-endo-lsp
        test_main.cpp
        MessageQueue_test.cpp
        StrictLspEditing_test.cpp
        StrictLspNavigation_test.cpp
        StrictLspServer_test.cpp
    )
    target_link_libraries(test-endo-lsp endo-lsp endo-editor-protocol core::testing Catch2::Catch2)
    add_test(NAME test-endo-lsp COMMAND test-endo-lsp)
    enable_sanitizers(test-endo-lsp)
    enable_clang_tidy(test-endo-lsp)
endif()
