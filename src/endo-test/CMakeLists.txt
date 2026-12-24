# Standalone Endo test runner for .endo test files.
# Executes test files with metadata directives (# expect:, # mode:, etc.)
# without requiring Catch2.
#
# NOTE: TestHelper.cpp is compiled as shared source into this target.
# It must NOT include any Catch2 headers.

if(ENDO_TESTING)
    # A real program the shell-mode tests spawn to see which environment variables a child process
    # received: `& "$ENDO_TEST_PRINTENV" NAME` prints NAME's value, or `<unset>`.
    add_executable(endo-test-printenv printenv/main.cpp)
    target_compile_features(endo-test-printenv PRIVATE cxx_std_23)

    add_executable(endo-test
        main.cpp
        TestFileParser.hpp TestFileParser.cpp
        TestExecutor.hpp TestExecutor.cpp
        TestReporter.hpp TestReporter.cpp
        IsolineRunner.hpp IsolineRunner.cpp
        MockClipboard.hpp MockClipboard.cpp
        MockSystem.hpp MockSystem.cpp
        OutputCheck.hpp OutputCheck.cpp
        PromptRunner.hpp PromptRunner.cpp
        Shard.hpp
        SkipLists.hpp SkipLists.cpp
        TestProcesses.hpp TestProcesses.cpp
        # Reuse TestRuntime from endo-language (no Catch2 dependency)
        ${CMAKE_CURRENT_SOURCE_DIR}/../endo-language/TestHelper.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../endo-language/TestHelper.cpp
    )
    target_link_libraries(endo-test PRIVATE endo endo-platform endo-program endo-shell CoreVM core::base core::log core::cli core::testing core::tui)
    if(ENDO_HAS_WASM)
        # Brings in the ENDO_HAS_WASM=1 compile definition (INTERFACE) and the
        # WASM backend used by `# mode: wasm` tests.
        target_link_libraries(endo-test PRIVATE CoreVM-wasm)
    endif()
    target_include_directories(endo-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
    target_compile_definitions(endo-test PRIVATE
        ENDO_TEST_DIR="${CMAKE_SOURCE_DIR}/tests"
        ENDO_DEFINITIONS_DIR="${CMAKE_SOURCE_DIR}/data/definitions"
        ENDO_STDLIB_DIR="${CMAKE_SOURCE_DIR}/data/stdlib"
        ENDO_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        ENDO_TEST_PRINTENV_PATH="$<TARGET_FILE:endo-test-printenv>"
    )
    add_dependencies(endo-test endo-test-printenv)
    # For tests with `# needs-endo`: only an endo with its future runtime has `--engine=isoline`.
    if(ENDO_ISOLINE_SHELL)
        target_compile_definitions(endo-test PRIVATE ENDO_TEST_ENDO_PATH="$<TARGET_FILE:endo-bin>")
        add_dependencies(endo-test endo-bin)
    endif()
    add_test(NAME endo-test COMMAND endo-test --dir "${CMAKE_SOURCE_DIR}/tests")
    add_test(NAME endo-examples COMMAND endo-test --dir "${CMAKE_SOURCE_DIR}/examples")
    # The programs in the strict language, on Isoline. Those that it cannot compile yet are skipped.
    # In parts, since in a debug build with the sanitizers they take ten minutes of processor time.
    set(_strict_parts 8)
    foreach(_part RANGE 1 ${_strict_parts})
        add_test(NAME endo-test-strict-${_part}
            COMMAND endo-test --dir "${CMAKE_SOURCE_DIR}/tests-strict" --shard ${_part}/${_strict_parts})
    endforeach()
    add_test(NAME check-endo-formatting COMMAND $<TARGET_FILE:endo-bin> format --check --recursive "${CMAKE_SOURCE_DIR}/tests")
    set_tests_properties(check-endo-formatting PROPERTIES TIMEOUT 60)
    enable_sanitizers(endo-test)

    # endo-test itself: which outcome a program in the strict language gives.
    add_executable(test-endo-test
        ../runtime/test_main.cpp
        IsolineRunner_test.cpp
        Shard.hpp Shard_test.cpp
        SkipLists_test.cpp
        IsolineRunner.hpp IsolineRunner.cpp
        MockClipboard.hpp MockClipboard.cpp
        MockSystem.hpp MockSystem.cpp
        OutputCheck.hpp OutputCheck.cpp
        SkipLists.hpp SkipLists.cpp
        TestProcesses.hpp TestProcesses.cpp
        TestFileParser.hpp TestFileParser.cpp
        TestReporter.hpp TestReporter.cpp
    )
    target_link_libraries(test-endo-test PRIVATE endo-program core::testing core::tui Catch2::Catch2)
    target_compile_definitions(test-endo-test PRIVATE
        ENDO_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        ENDO_TEST_PRINTENV_PATH="$<TARGET_FILE:endo-test-printenv>")
    add_dependencies(test-endo-test endo-test-printenv)
    add_test(NAME test-endo-test COMMAND test-endo-test)
    enable_sanitizers(test-endo-test)
    enable_clang_tidy(test-endo-test)
endif()
