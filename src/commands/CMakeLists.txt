# The built-in commands, and what running commands needs. Knows neither the language nor the shell.

add_library(endo-commands STATIC
    Cat.cpp
    CatRenderMode.hpp
    CommandError.hpp
    Commands.hpp
    Context.cpp
    Context.hpp
    Files.cpp
    Find.cpp
    FindExpression.cpp
    FindExpression.hpp
    GlobText.hpp
    Grep.cpp
    GrepCommand.cpp
    GrepCommand.hpp
    InlineArgParser.cpp
    InlineArgParser.hpp
    InputFile.cpp
    InputFile.hpp
    KillCommand.cpp
    KillCommand.hpp
    Patterns.cpp
    Patterns.hpp
    PgrepCommand.cpp
    PgrepCommand.hpp
    PidofCommand.cpp
    PidofCommand.hpp
    PkillCommand.cpp
    PkillCommand.hpp
    ProcessMatch.cpp
    ProcessMatch.hpp
    Processes.cpp
    Reader.cpp
    Reader.hpp
    PipeSupport.hpp
    Pipeline.cpp
    Pipeline.hpp
    Rendering.cpp
    Rendering.hpp
    Script.cpp
    StopCheck.hpp
    System.cpp
    SystemText.cpp
    SystemText.hpp
    Table.cpp
    Table.hpp
    Text.cpp
    TimeoutCommand.cpp
    TimeoutCommand.hpp
    Words.cpp
    Words.hpp
)
if(WIN32)
    target_sources(endo-commands PRIVATE windows/PipeSupport.cpp)
else()
    target_sources(endo-commands PRIVATE posix/PipeSupport.cpp)
endif()
target_include_directories(endo-commands PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(endo-commands PUBLIC endo-platform core::base core::platform core::tui
    PRIVATE unicode::unicode)
enable_sanitizers(endo-commands)
enable_clang_tidy(endo-commands)

if(ENDO_TESTING)
    # The external program that the tests of pipelines run.
    add_executable(endo-test-program TestProgram.cpp)
    target_link_libraries(endo-test-program core::base)
    # Its arguments are in UTF-8 then, like those of endo.
    enable_windows_manifest(endo-test-program)
    enable_sanitizers(endo-test-program)
    enable_clang_tidy(endo-test-program)

    add_executable(test-endo-commands
        test_main.cpp
        CatRenderMode_test.cpp
        Files_test.cpp
        FindExpression_test.cpp
        GrepCommand_test.cpp
        InlineArgParser_test.cpp
        Patterns_test.cpp
        PgrepCommand_test.cpp
        PidofCommand_test.cpp
        Pipeline_test.cpp
        PkillCommand_test.cpp
        Processes_test.cpp
        Reader_test.cpp
        Script_test.cpp
        System_test.cpp
        TestServices.hpp
        Text_test.cpp
        TimeoutCommand_test.cpp
    )
    target_link_libraries(test-endo-commands endo-commands core::testing Catch2::Catch2)
    target_compile_definitions(test-endo-commands
        PRIVATE ENDO_TEST_PROGRAM="$<TARGET_FILE:endo-test-program>")
    add_dependencies(test-endo-commands endo-test-program)
    add_test(NAME test-endo-commands COMMAND test-endo-commands)
    enable_windows_manifest(test-endo-commands)
    enable_sanitizers(test-endo-commands)
    enable_clang_tidy(test-endo-commands)
endif()
