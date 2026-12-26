# Programs under a debugger: what lies between Isoline's debugging of instructions and a protocol that talks to a
# user about lines and variables.
add_library(endo-debugger STATIC
    CountedReader.cpp
    CountedReader.hpp
    DebugSession.hpp
    DebuggedModules.cpp
    DebuggedModules.hpp
    DebuggedProgram.cpp
    DebuggedProgram.hpp
    Expressions.cpp
    Expressions.hpp
    ProgramOutput.cpp
    ProgramOutput.hpp
    SourceLines.cpp
    SourceLines.hpp
    ShortText.hpp
    Values.cpp
    Values.hpp
)
target_include_directories(endo-debugger PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(endo-debugger PUBLIC endo-program endo-codegen endo-runtime isoline::core PRIVATE endo-frontend)
enable_sanitizers(endo-debugger)
enable_clang_tidy(endo-debugger)

if(ENDO_TESTING)
    add_executable(test-endo-debugger
        ../runtime/test_main.cpp
        CountedReader_test.cpp
        DebuggedProgram_test.cpp
        Expressions_test.cpp
        ProgramOutput_test.cpp
        TestDebugger.hpp
        Values_test.cpp
    )
    target_link_libraries(test-endo-debugger endo-debugger core::testing Catch2::Catch2)
    target_compile_definitions(test-endo-debugger PRIVATE
        ENDO_TESTS_FOLDER="${CMAKE_SOURCE_DIR}/tests"
        # The external program that the debugged programs run.
        ENDO_TEST_PROGRAM="$<TARGET_FILE:endo-test-program>"
    )
    add_dependencies(test-endo-debugger endo-test-program)
    add_test(NAME test-endo-debugger COMMAND test-endo-debugger)
    # The same with values that are collected, as for programs that cannot count them.
    add_test(NAME test-endo-debugger-collected COMMAND test-endo-debugger)
    set_tests_properties(test-endo-debugger-collected PROPERTIES ENVIRONMENT ENDO_TEST_MEMORY=collected)
    enable_sanitizers(test-endo-debugger)
    enable_clang_tidy(test-endo-debugger)
    enable_static_linking(test-endo-debugger)
endif()
