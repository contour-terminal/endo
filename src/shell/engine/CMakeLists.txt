# The engine of the prompt on Isoline, a library of its own so that its tests do not need the shell.
add_library(endo-engine STATIC
    ConfigTrust.cpp
    ConfigTrust.hpp
    Engine.cpp
    Engine.hpp
    PromptCommandsOfShell.cpp
    PromptCommandsOfShell.hpp
    PromptLines.cpp
    PromptLines.hpp
    SessionFiles.cpp
    SessionFiles.hpp
    SettingsOfShell.cpp
    SettingsOfShell.hpp
    SlowNotice.hpp
    SourceRequests.cpp
    SourceRequests.hpp
    StopPlace.cpp
    StopPlace.hpp
)
target_include_directories(endo-engine PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(endo-engine
    PUBLIC endo-commands endo-frontend endo-shell-common endo-typedtree
    PRIVATE endo-codegen endo-program endo-runtime nlohmann_json::nlohmann_json)
enable_sanitizers(endo-engine)
enable_clang_tidy(endo-engine)

if(ENDO_TESTING)
    add_executable(test-endo-engine
        ${CMAKE_SOURCE_DIR}/src/runtime/test_main.cpp
        ConfigTrust_test.cpp
        Engine_test.cpp
        LinesOfPrompt_test.cpp
        PromptCommandsOfShell_test.cpp
        PromptLines_test.cpp
        RealConfigs_test.cpp
        SessionFiles_test.cpp
        SettingsOfShell_test.cpp
        ShippedCompleters_test.cpp
        TestSurroundings.hpp
    )
    target_link_libraries(test-endo-engine endo-engine endo-codegen endo-runtime core::testing Catch2::Catch2)
    target_compile_definitions(test-endo-engine PRIVATE
        ENDO_SHIPPED_COMPLETERS="${CMAKE_SOURCE_DIR}/data/completers"
        ENDO_TREES_FOLDER="${CMAKE_SOURCE_DIR}/tests-trees"
        ENDO_TEST_PROGRAM="$<TARGET_FILE:endo-test-program>"
    )
    add_dependencies(test-endo-engine endo-test-program)
    add_test(NAME test-endo-engine COMMAND test-endo-engine)
    # The longest ones start first, or the last one runs alone. With sanitizers it takes about as many seconds.
    set_tests_properties(test-endo-engine PROPERTIES COST 1200)
    enable_sanitizers(test-endo-engine)
    enable_clang_tidy(test-endo-engine)
    enable_static_linking(test-endo-engine)
endif()
