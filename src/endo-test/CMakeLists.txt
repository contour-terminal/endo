# Standalone Endo test runner for .endo test files.
# Executes test files with metadata directives (# expect:, # mode:, etc.)
# without requiring Catch2.
#
if(ENDO_TESTING)
    # A real program tests spawn to see which environment variables a child process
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
    )
    target_link_libraries(endo-test PRIVATE endo-platform endo-program endo-shell core::base core::log core::cli core::testing core::tui)
    target_include_directories(endo-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
    target_compile_definitions(endo-test PRIVATE
        ENDO_TEST_DIR="${CMAKE_SOURCE_DIR}/tests"
        ENDO_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        ENDO_TEST_PRINTENV_PATH="$<TARGET_FILE:endo-test-printenv>"
    )
    add_dependencies(endo-test endo-test-printenv)
    # For tests with `# needs-endo`.
    target_compile_definitions(endo-test PRIVATE ENDO_TEST_ENDO_PATH="$<TARGET_FILE:endo-bin>")
    add_dependencies(endo-test endo-bin)
    # The programs in the strict language, on Isoline. Those that it cannot compile yet are skipped.
    # In parts, since in a debug build with the sanitizers they take ten minutes of processor time.
    set(_strict_parts 8)
    foreach(_part RANGE 1 ${_strict_parts})
        add_test(NAME endo-test-${_part}
            COMMAND endo-test --dir "${CMAKE_SOURCE_DIR}/tests" --shard ${_part}/${_strict_parts})
    endforeach()
    # The same with counted values, see docs/superpowers/plans/2026-12-26-ownership-stage-e.md. In a debug build it would
    # take minutes, and what is not supported yet is skipped.
    if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
        add_test(NAME endo-test-counted COMMAND endo-test --dir "${CMAKE_SOURCE_DIR}/tests" --counted)
    endif()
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
