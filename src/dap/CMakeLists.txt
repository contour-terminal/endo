# The debugger's side of the Debug Adapter Protocol. It knows no engine.
add_library(endo-dap STATIC
    DapChannel.hpp
    DapChannel.cpp
    DapServer.hpp
    DapServer.cpp
    DapTypes.hpp
    DapTypes.cpp
    ProtocolStreams.hpp
    ProtocolStreams.cpp
)
target_link_libraries(endo-dap PUBLIC nlohmann_json::nlohmann_json core::platform
                               PRIVATE endo-editor-protocol endo-platform core::base)
target_include_directories(endo-dap PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
enable_sanitizers(endo-dap)
enable_clang_tidy(endo-dap)

if(ENDO_TESTING)
    add_executable(test-endo-dap
        test_main.cpp
        DapMessages_test.cpp
        DapServer_test.cpp
        FakeProgram.hpp
        ProtocolStreams_test.cpp
    )
    target_link_libraries(test-endo-dap endo-dap endo-editor-protocol core::testing Catch2::Catch2)
    add_test(NAME test-endo-dap COMMAND test-endo-dap)
    enable_sanitizers(test-endo-dap)
    enable_clang_tidy(test-endo-dap)
endif()
