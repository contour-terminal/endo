# Endo Shell Runtime
# This library contains the shell execution runtime, builtins, job control, etc.

# Generate the build-derived version header (build/src/shell/EndoVersion.hpp),
# includable as <shell/EndoVersion.hpp>. The ENDO_VERSION_* record it substitutes
# is published at top scope by endo_get_version_information() and is visible here
# via the add_subdirectory() scope. (Re-runs at configure time, not per commit.)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/EndoVersion.hpp.in
               ${CMAKE_CURRENT_BINARY_DIR}/EndoVersion.hpp @ONLY)

# What does not need the engine.
add_library(endo-shell-common STATIC
    Error.hpp
    ModuleFolders.hpp
    ModuleFolders.cpp
    TTY.hpp
    TTY.cpp
    ShellIntegrationSequences.hpp
    ShellIntegrationSequences.cpp
    ContextSignalling.hpp
    ContextSignalling.cpp
    ShellIntegration.hpp
    ShellIntegration.cpp
    UserVariable.hpp
    UserVariable.cpp
    history/History.hpp
    history/History.cpp
    history/PersistentHistory.hpp
    history/PersistentHistory.cpp
    history/RequiredPaths.hpp
    history/RequiredPaths.cpp
    output/FileTypeStyle.hpp
    output/FileTypeStyle.cpp
    output/TableFormatter.hpp
    output/TableFormatter.cpp
    ui/PromptColorResolver.hpp
    ui/PromptColorResolver.cpp
    ui/PromptCommandHelp.hpp
    ui/PromptConfig.hpp
    ui/PromptPresets.hpp
    ui/PromptPresets.cpp
)
target_include_directories(endo-shell-common PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(endo-shell-common PUBLIC endo-frontend endo-platform endo-proving endo-verifier core::tui yaml-cpp::yaml-cpp)
if(WIN32)
    target_sources(endo-shell-common PRIVATE platform/WindowsTestPTY.cpp platform/WindowsTTY.cpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(endo-shell-common PUBLIC util) # forkpty()
endif()
enable_sanitizers(endo-shell-common)
enable_clang_tidy(endo-shell-common)

add_library(endo-shell STATIC
    # Core

    # UI (Prompt, Syntax Highlighting, Grapheme Handling)
    ui/Prompt.hpp
    ui/Prompt.cpp
    ui/LineLanguage.hpp
    ui/PromptComponent.hpp
    ui/PromptComponent.cpp
    ui/PromptLayoutEngine.hpp
    ui/PromptLayoutEngine.cpp
    ui/PromptModule.hpp
    ui/Gradient.hpp
    ui/Gradient.cpp
    ui/SyntaxHighlighter.hpp
    ui/SyntaxHighlighter.cpp
    ui/SourceOffsetUtils.hpp
    ui/SourceOffsetUtils.cpp
    ui/GraphemeCluster.hpp

    # UI Modules
    ui/modules/BatteryModule.hpp
    ui/modules/BatteryModule.cpp
    ui/modules/ClockModule.hpp
    ui/modules/ClockModule.cpp
    ui/modules/DurationModule.hpp
    ui/modules/DurationModule.cpp
    ui/modules/ExitStatusModule.hpp
    ui/modules/ExitStatusModule.cpp
    ui/modules/GitModule.hpp
    ui/modules/GitModule.cpp
    ui/modules/HostnameModule.hpp
    ui/modules/HostnameModule.cpp
    ui/modules/IndicatorModule.hpp
    ui/modules/IndicatorModule.cpp
    ui/modules/PathModule.hpp
    ui/modules/PathModule.cpp
    ui/modules/ShellLevelModule.hpp
    ui/modules/ShellLevelModule.cpp
    ui/modules/ToolchainModule.hpp
    ui/modules/ToolchainModule.cpp

    # Completion
    completion/CompletionProvider.hpp
    completion/CompletionAdapter.hpp
    completion/CompletionAdapter.cpp
    completion/BuiltinArgumentCompleter.hpp
    completion/BuiltinArgumentCompleter.cpp
    completion/CommandCompleter.hpp
    completion/CommandCompleter.cpp
    completion/CommandSpecCompleter.hpp
    completion/CommandSpecCompleter.cpp
    completion/FileCompleter.hpp
    completion/FileCompleter.cpp
    completion/HistoryCompleter.hpp
    completion/HistoryCompleter.cpp
    completion/CommandLineParser.hpp
    completion/CommandLineParser.cpp
    completion/CommandQueryProvider.hpp
    completion/CommandSpec.hpp
    completion/QueryCache.hpp
    completion/QueryCache.cpp
    completion/DirconfigSpec.hpp
    completion/DirconfigSpec.cpp
    completion/HistorySpec.hpp
    completion/HistorySpec.cpp
    completion/BuiltinSpecs.hpp
    completion/BuiltinSpecs.cpp
    completion/CompositeQueryProvider.hpp
    completion/PathCommandIndex.hpp
    completion/PathCommandIndex.cpp
    completion/PathCommandQueryProvider.hpp
    completion/PathCommandQueryProvider.cpp
    completion/GitSpec.hpp
    completion/GitSpec.cpp

    # History

    # Structured Output
    output/MarkdownOutput.hpp
    output/MarkdownOutput.cpp
    output/MistakeFormatter.hpp
    output/MistakeFormatter.cpp
    output/TableOutput.hpp
    output/TableOutput.cpp

    # Utilities
    util/CommandResolver.hpp
    util/CommandResolver.cpp
    util/ShellQuoting.hpp
    util/ShellQuoting.cpp

    # Directory Configuration

    # Builtins

    # Format
    FormatCommand.hpp
    FormatCommand.cpp

    # Check of programs in the strict language
    CheckCommand.hpp
    CheckCommand.cpp
    SystemSolver.hpp
    SystemSolver.cpp
    CheckFixes.hpp
    CheckFixes.cpp
    CheckSignatures.hpp
    CheckSignatures.cpp

    # Used by both
    ReplaceFile.hpp
    ReplaceFile.cpp
    SourceFolder.hpp
    SourceFolder.cpp


    # Help
    HelpPrinter.hpp
    HelpPrinter.cpp
    ScriptSource.hpp
    LogCategories.hpp
    LogCategories.cpp
    LogConfig.hpp
    ScriptSource.cpp
    SixelCapability.cpp

    # Structured Commands
    completion/ProcessNameQueryProvider.hpp
    completion/ProcessNameQueryProvider.cpp
)

if(NOT ENDO_BUILTIN_CRARHDUMP)
  target_sources(endo-shell PRIVATE
    CrashHandler.hpp
    CrashHandler.cpp
    )
endif()

find_package(Threads REQUIRED)

# Platform-specific libraries
if(WIN32)
    target_link_libraries(endo-shell PUBLIC core::tui psapi ws2_32)
else()
    target_link_libraries(endo-shell PUBLIC core::tui Threads::Threads)
endif()

target_link_libraries(endo-shell PRIVATE endo-frontend)
target_link_libraries(endo-shell PUBLIC core::log core::cli endo-lexer endo-shell-common endo-commands endo-platform core::net yaml-cpp::yaml-cpp nlohmann_json::nlohmann_json endo-http)
if(ENDO_ENABLE_AGENT)
    target_link_libraries(endo-shell PUBLIC endo-agent)
    target_compile_definitions(endo-shell PUBLIC ENDO_ENABLE_AGENT=1)
    target_sources(endo-shell PRIVATE
        agent/AgentContext.hpp agent/AgentContext.cpp
        agent/AgentRunCommand.hpp agent/AgentRunCommand.cpp
        agent/AgentTools.hpp agent/AgentTools.cpp
        agent/AgentView.hpp agent/AgentView.cpp
        agent/CommandNames.hpp agent/CommandNames.cpp
        agent/Conversations.hpp agent/Conversations.cpp
        agent/HeadlessAgent.hpp agent/HeadlessAgent.cpp
        agent/LineRunner.hpp agent/LineRunner.cpp
        agent/Models.hpp agent/Models.cpp
        agent/PlainText.hpp
        agent/PromptAgent.hpp agent/PromptAgent.cpp)
endif()

add_subdirectory(engine)
target_sources(endo-shell PRIVATE
    engine/DebugCommand.hpp engine/DebugCommand.cpp
    engine/EngineCommand.hpp engine/EngineCommand.cpp
    engine/CommandsWithoutShell.hpp
    engine/ProcessHost.hpp engine/ProcessHost.cpp
    engine/PromptLineReader.hpp engine/PromptLineReader.cpp
    engine/ShellCommandWords.hpp engine/ShellCommandWords.cpp
    engine/StrictLineLanguage.hpp engine/StrictLineLanguage.cpp
    engine/TerminalDisplay.hpp engine/TerminalDisplay.cpp
    engine/TerminalSurroundings.hpp engine/TerminalSurroundings.cpp
    interactive/AgentMode.hpp interactive/InputLine.hpp interactive/ShellSession.hpp
    interactive/InteractiveCommand.hpp interactive/InteractiveCommand.cpp
    interactive/InteractiveShell.hpp interactive/InteractiveShell.cpp
    interactive/InterruptKey.hpp
    interactive/PromptSession.hpp interactive/PromptSession.cpp
    interactive/ShellVariables.hpp interactive/ShellVariables.cpp
    interactive/TerminalInputLine.hpp interactive/TerminalInputLine.cpp)
if(WIN32)
    target_sources(endo-shell PRIVATE platform/WindowsInterruptKey.cpp)
else()
    target_sources(endo-shell PRIVATE platform/PosixInterruptKey.cpp)
endif()
target_link_libraries(endo-shell PUBLIC endo-ide endo-format PRIVATE endo-engine endo-program endo-dap endo-debugger)
set_property(SOURCE engine/EngineCommand.cpp APPEND PROPERTY COMPILE_DEFINITIONS
             ENDO_ISOLINE_COMMIT="${_endo_isoline_short_commit}")

# C++23 std::stacktrace may require -lstdc++exp (GCC/Clang with libstdc++)
include(CheckCXXSourceCompiles)
check_cxx_source_compiles("
#include <stacktrace>
int main() { return int(std::stacktrace::current().size()); }
" ENDO_STACKTRACE_NATIVE)

if(NOT ENDO_STACKTRACE_NATIVE AND NOT MSVC)
    set(CMAKE_REQUIRED_LIBRARIES stdc++exp)
    check_cxx_source_compiles("
    #include <stacktrace>
    int main() { return int(std::stacktrace::current().size()); }
    " ENDO_STACKTRACE_WITH_EXP)
    unset(CMAKE_REQUIRED_LIBRARIES)
    if(ENDO_STACKTRACE_WITH_EXP)
        target_link_libraries(endo-shell PRIVATE stdc++exp)
    endif()
endif()

# Expose the generated EndoVersion.hpp (build/src/shell/EndoVersion.hpp) as
# <shell/EndoVersion.hpp> to this target and its dependents (e.g. endo-bin).
target_include_directories(endo-shell PUBLIC $<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/src>)

add_executable(endo-bin
    main.cpp
)
set_target_properties(endo-bin PROPERTIES OUTPUT_NAME ${ENDO_PRODUCT_NAME})
target_link_libraries(endo-bin PUBLIC endo-shell endo-lsp PRIVATE endo-wasi)
enable_static_linking(endo-bin)

# An endo that is not installed looks for its completers where an installed one does: relative to itself. So no
# release names a folder of the machine that built it, or runs files from there.
add_custom_target(endo-build-data ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            ${CMAKE_SOURCE_DIR}/data/completers $<TARGET_FILE_DIR:endo-bin>/../share/endo/completers
    VERBATIM)
add_dependencies(endo-bin endo-build-data)

if(ENDO_TESTING)
    add_executable(test-endo-shell
        test_main.cpp
        CheckCommand_test.cpp
        CheckFixes_test.cpp
        FormatCommand_test.cpp
        ShellIntegrationSequences_test.cpp
        ContextSignalling_test.cpp
        ShellIntegration_test.cpp
        output/TableFormatter_test.cpp
        ui/Prompt_test.cpp
        ui/PromptComponent_test.cpp
        ui/PromptPresets_test.cpp
        ui/modules/GitModule_test.cpp
        ui/modules/HostnameModule_test.cpp
        ui/modules/PathModule_test.cpp
        ui/modules/ShellLevelModule_test.cpp
        ui/Gradient_test.cpp
        completion/BuiltinSpecs_test.cpp
        completion/FileCompleter_test.cpp
        completion/CommandSpecCompleter_test.cpp
        completion/CompletionTestSupport.hpp
        completion/WhichCompletion_test.cpp
        history/History_test.cpp
        history/PersistentHistory_test.cpp
        history/RequiredPaths_test.cpp
        util/CommandResolver_test.cpp
        util/ShellQuoting_test.cpp
        ui/SyntaxHighlighter_test.cpp
    )

    target_sources(test-endo-shell PRIVATE
        engine/ShellCommandWords_test.cpp
        engine/StrictLineLanguage_test.cpp
    )
    target_link_libraries(test-endo-shell endo-engine)

    if(NOT ENDO_BUILTIN_CRARHDUMP)
        target_sources(test-endo-shell PUBLIC
            CrashHandler_test.cpp
        )
    endif()

    target_link_libraries(test-endo-shell endo-shell core::testing Catch2::Catch2)

    if(NOT WIN32)
        add_executable(test-endo-git-at-exit ui/modules/GitQueryAtExit.cpp)
        target_link_libraries(test-endo-git-at-exit endo-shell core::testing)
        add_test(NAME test-endo-git-at-exit COMMAND test-endo-git-at-exit)
        set_tests_properties(test-endo-git-at-exit PROPERTIES TIMEOUT 300)
        enable_sanitizers(test-endo-git-at-exit)
        enable_clang_tidy(test-endo-git-at-exit)
    endif()

    add_test(NAME test-endo-shell COMMAND test-endo-shell)
    set_tests_properties(test-endo-shell PROPERTIES TIMEOUT 300)

    # What the engine shows. A program of its own: the engine makes this process ignore
    # SIGPIPE, which other tests rely on.
    add_executable(test-endo-display test_main.cpp engine/TerminalDisplay_test.cpp)
    target_link_libraries(test-endo-display endo-shell endo-engine endo-codegen endo-runtime core::testing
        Catch2::Catch2)
    add_test(NAME test-endo-display COMMAND test-endo-display)
    set_tests_properties(test-endo-display PROPERTIES TIMEOUT 300)
    enable_sanitizers(test-endo-display)
    enable_clang_tidy(test-endo-display)
    enable_static_linking(test-endo-display)
    add_executable(test-endo-interactive test_main.cpp interactive/InteractiveShell_test.cpp
        interactive/PromptSession_test.cpp interactive/ShellVariables_test.cpp)
    target_link_libraries(test-endo-interactive endo-shell endo-engine endo-program core::testing Catch2::Catch2)
    add_test(NAME test-endo-interactive COMMAND test-endo-interactive)
    set_tests_properties(test-endo-interactive PROPERTIES TIMEOUT 300)
    enable_sanitizers(test-endo-interactive)
    enable_clang_tidy(test-endo-interactive)
    enable_static_linking(test-endo-interactive)
    # Lines of the prompt on the engine. A program of its own for the same reason as test-endo-display.
    add_executable(test-endo-prompt
        test_main.cpp
        interactive/PromptCommands_test.cpp
        interactive/PromptControl_test.cpp
        interactive/PromptValues_test.cpp
        interactive/PromptWords_test.cpp
        interactive/TestPrompt.hpp
    )
    target_link_libraries(test-endo-prompt endo-shell endo-engine core::testing Catch2::Catch2)
    add_test(NAME test-endo-prompt COMMAND test-endo-prompt)
    set_tests_properties(test-endo-prompt PROPERTIES TIMEOUT 300)
    enable_sanitizers(test-endo-prompt)
    enable_clang_tidy(test-endo-prompt)
    enable_static_linking(test-endo-prompt)

    # The agent, with models that are none. It runs the real endo.
    if(ENDO_ENABLE_AGENT)
        add_executable(test-endo-agent-mode
            test_main.cpp
            agent/AgentContext_test.cpp
            agent/AgentView_test.cpp
            agent/CommandNames_test.cpp
            agent/HeadlessAgent_test.cpp
            agent/LineRunner_test.cpp
            agent/ScriptedProvider.hpp
        )
        if(NOT WIN32)
            target_sources(test-endo-agent-mode PRIVATE agent/AgentProgram_test.cpp agent/ModelServer.hpp)
        endif()
        target_link_libraries(test-endo-agent-mode endo-shell core::testing Catch2::Catch2)
        target_compile_definitions(test-endo-agent-mode PRIVATE ENDO_PROGRAM="$<TARGET_FILE:endo-bin>")
        add_dependencies(test-endo-agent-mode endo-bin)
        add_test(NAME test-endo-agent-mode COMMAND test-endo-agent-mode)
        set_tests_properties(test-endo-agent-mode PROPERTIES TIMEOUT 600)
        enable_sanitizers(test-endo-agent-mode)
        enable_clang_tidy(test-endo-agent-mode)
        enable_static_linking(test-endo-agent-mode)
    endif()

    # `endo FILE`:
    # "<test>|<file>|<exit code>|<output>|<whether somebody reads the output>", and "|<option>" if there is one.
    # engine-environment shows that a program gets a variable that Env.set has set. It does not show that the
    # library and the commands share one object: all native ones work with the environment of the process.
    set(_engine_tests
        "engine-option|tests-trees/cleanup-after-exit.tree|3|body.*finally|read"
        "engine-environment|src/shell/engine/testdata/environment.tree|0|^shared$|read"
        "engine-source|tests/arithmetic/exec_arith_div.endo|0|^5$|read"
        "engine-mistake|tests/errors/wrong_argument_type.endo|1|wrong_argument_type.endo:13:6: expected u8|read"
        "engine-asks-for-proof|src/shell/engine/testdata/not-proven.endo|1|not-proven.endo:[0-9]+:61: this can divide by zero[^\n]*\n$|read"
        "engine-not-proven|tests/clauses/contracts.endo|1|contracts.endo:73:[0-9]+: nothing proves this 'assume'|read|--proven"
        "engine-proves-by-default|src/shell/engine/testdata/not-proven-by-default.endo|1|:61: this can divide by zero[^\n]*\n[^\n]*did not start[^\n]*--unproven|read"
        "engine-unproven|src/shell/engine/testdata/not-proven-by-default.endo|0|^3\n$|read|--unproven"
        "engine-without-proof|src/shell/engine/testdata/without-proof.endo|0|^3\n$|read"
        "engine-proven|tests/clauses/requires_proof.endo|0|^3\nNone\n$|read|--proven"
        "engine-omits-proven-checks|tests/clauses/requires_proof.endo|0|^3\nNone\n$|read|--omit-proven-checks"
        "engine-counted|tests/clauses/requires_proof.endo|0|^3\nNone\n$|read|--memory=counted"
        "engine-collected|tests/clauses/requires_proof.endo|0|^3\nNone\n$|read|--memory=collected"
        "engine-not-counted-yet|src/shell/engine/testdata/many-arguments.endo|0|^13\n$|read|--memory=counted"
        "engine-arguments|src/shell/engine/testdata/arguments.tree|0|first.*second one|read"
        "engine-errors-after-output|src/shell/engine/testdata/errors-after-output.tree|1|^a\n[^\n]*cannot set[^\n]*\nb\n[^\n]*3:9: check failed: division by zero|read"
        "engine-user-variable|src/shell/engine/testdata/user-variable.endo|0|^Ok \\(\\)\n$|read"
        "engine-failed-check|tests-trees/index-below-zero.tree|1|^test.endo:2:1: check failed: index out of range|read"
        "engine-missing-file|tests-trees/missing.tree|1|^endo: [^\n]*missing.tree: |read"
        "engine-invalid-tree|src/shell/engine/testdata/invalid.tree|1|invalid.tree:1:1: expected|read"
        "engine-nobody-reads|src/shell/engine/testdata/endless.tree|141|^$|unread"
        "engine-nobody-reads-commands|src/shell/engine/testdata/endless-commands.tree|141|^$|unread")
    add_test(NAME engine-format
        COMMAND endo-bin format --stdout ${CMAKE_SOURCE_DIR}/data/completers/gh.endo)
    set_tests_properties(engine-format PROPERTIES PASS_REGULAR_EXPRESSION "let gh_complete" TIMEOUT 300)
    foreach(_row IN LISTS _engine_tests)
        string(REPLACE "|" ";" _row "${_row}")
        list(GET _row 0 _name)
        list(GET _row 1 _file)
        list(GET _row 2 _exit)
        list(GET _row 3 _text)
        list(GET _row 4 _output)
        set(_option "")
        list(LENGTH _row _count)
        if(_count GREATER 5)
            list(GET _row 5 _option)
        endif()
        add_test(
            NAME ${_name}
            COMMAND ${CMAKE_COMMAND}
                -DENDO=$<TARGET_FILE:endo-bin>
                -DFILE=${CMAKE_SOURCE_DIR}/${_file}
                -DEXPECT_EXIT=${_exit}
                "-DEXPECT_TEXT=${_text}"
                -DOUTPUT=${_output}
                "-DOPTION=${_option}"
                -P ${CMAKE_SOURCE_DIR}/cmake/tests/TestEngineOption.cmake
        )
        set_tests_properties(${_name} PROPERTIES
            TIMEOUT 300
            # Proofs are kept there, and not among those of the user.
            ENVIRONMENT "XDG_CACHE_HOME=${CMAKE_CURRENT_BINARY_DIR}/test-caches"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:endo-test-program>")
    endforeach()

    # Ctrl-C while that program runs. Windows sends the key only to a console, which these tests cannot make.
    if(NOT WIN32)
        add_executable(test-endo-ctrl-c ../runtime/test_main.cpp engine/CtrlC_test.cpp engine/EndoOnTerminal.hpp)
        target_link_libraries(test-endo-ctrl-c endo-platform core::testing Catch2::Catch2)
        target_compile_definitions(test-endo-ctrl-c PRIVATE
            ENDO_PROGRAM="$<TARGET_FILE:endo-bin>"
            ENDO_TEST_PROGRAM="$<TARGET_FILE:endo-test-program>"
        )
        add_dependencies(test-endo-ctrl-c endo-bin endo-test-program)
        add_test(NAME test-endo-ctrl-c COMMAND test-endo-ctrl-c)
        set_tests_properties(test-endo-ctrl-c PROPERTIES TIMEOUT 300)
        enable_sanitizers(test-endo-ctrl-c)
        enable_clang_tidy(test-endo-ctrl-c)
        enable_static_linking(test-endo-ctrl-c)
    endif()

    # Documentation snippet validation test
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_FOUND)
        add_test(
            NAME check-doc-snippets
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/scripts/check-doc-snippets.py
                --endo-path $<TARGET_FILE:endo-bin>
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        )
        add_test(
            NAME check-test-isolation
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check-test-isolation.py
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        )
        set_tests_properties(check-test-isolation PROPERTIES TIMEOUT 300)
        add_test(
            NAME check-debugger
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check-debugger.py
                --endo-path $<TARGET_FILE:endo-bin>
        )
        set_tests_properties(check-debugger PROPERTIES TIMEOUT 300)
        # Random programs whose values have one owner: whatever is accepted closes each value once.
        add_test(
            NAME check-random-owners
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check-random-owners.py
                --endo-path $<TARGET_FILE:endo-bin> --count 80 --reasons
        )
        set_tests_properties(check-random-owners PROPERTIES TIMEOUT 900 COST 500)
        # Random functions with 'mut': what counts as proven never fails when it runs.
        add_test(
            NAME check-random-proofs
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check-random-proofs.py
                --endo-path $<TARGET_FILE:endo-bin> --count 60 --reasons
        )
        set_tests_properties(check-random-proofs PROPERTIES TIMEOUT 900)
        # The same for types that depend on values, and for conditions inside of other types.
        add_test(
            NAME check-random-types
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check-random-types.py
                --endo-path $<TARGET_FILE:endo-bin> --count 100
        )
        set_tests_properties(check-random-types PROPERTIES TIMEOUT 900)
        # Random programs with values of all kinds print the same if those are counted instead of collected.
        add_test(
            NAME check-random-values
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check-random-values.py
                --runner $<TARGET_FILE:endo-test> --count 20
        )
        set_tests_properties(check-random-values PROPERTIES TIMEOUT 900 COST 500)
        # The interactive shell exits when its terminal hangs up, SIGHUP ignored, rather than
        # reading the dead terminal again at full CPU. It needs a pty, so POSIX only.
        if(NOT WIN32)
            add_test(
                NAME check-hangup-exit
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check-hangup-exit.py
                    --endo-path $<TARGET_FILE:endo-bin>
            )
            set_tests_properties(check-hangup-exit PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)
            add_test(
                NAME check-interactive-shell
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check-interactive-shell.py
                    --endo-path $<TARGET_FILE:endo-bin>
            )
            # Many lines are typed, each of which is compiled, and that is slow with sanitizers.
            set_tests_properties(check-interactive-shell PROPERTIES TIMEOUT 900 SKIP_RETURN_CODE 77)
        endif()

        set_tests_properties(check-doc-snippets PROPERTIES
            TIMEOUT 300
            LABELS "docs"
        )
    endif()
endif()

# Installation


install(TARGETS endo-bin RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# Install runtime DLL dependencies alongside the executable (Windows/vcpkg).
# TARGET_RUNTIME_DLLS collects all DLLs from imported targets (e.g. vcpkg).
if(WIN32)
    install(FILES $<TARGET_RUNTIME_DLLS:endo-bin> DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(CODE "
        set(ENDO_DLLS \"$<TARGET_RUNTIME_DLLS:endo-bin>\")
        set(ENDO_DLL_DIRS \"$<TARGET_FILE_DIR:CURL::libcurl>\")
        set(ENDO_DESTINATION \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}\")
        include(\"${CMAKE_SOURCE_DIR}/cmake/InstallNeededDlls.cmake\")
    ")
endif()
# Endo loads it from there, see src/verifier/Z3Library.cpp. Not in CMAKE_INSTALL_LIBDIR, whose name differs.
if(ENDO_Z3_FILE)
    install(PROGRAMS "${ENDO_Z3_FILE}" DESTINATION lib/endo)
endif()
install(DIRECTORY ${CMAKE_SOURCE_DIR}/data/completers/
        DESTINATION ${CMAKE_INSTALL_DATADIR}/endo/completers)
install(DIRECTORY ${CMAKE_SOURCE_DIR}/data/stdlib/
        DESTINATION ${CMAKE_INSTALL_DATADIR}/endo/stdlib)

# Has to stand behind the install rule of the executable, which it changes.
if(APPLE AND ENDO_BUNDLE_RUNTIME)
    install(CODE "
        set(ENDO_EXECUTABLE \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}/${ENDO_PRODUCT_NAME}\")
        set(ENDO_SEARCH_DIRS \"${_llvm_libcxx};${_llvm_libunwind}\")
        include(\"${CMAKE_SOURCE_DIR}/cmake/BundleMacRuntime.cmake\")
    ")
endif()

# The licences that go with the executable: endo's own, and the notices of all that it contains.
include(${CMAKE_SOURCE_DIR}/cmake/ThirdPartyNotices.cmake)
endo_check_notices(${CMAKE_SOURCE_DIR}/cmake/EndoThirdParties.cmake _endo_wrong_notices)
if(_endo_wrong_notices)
    list(JOIN _endo_wrong_notices "\n  " _endo_wrong_notices)
    message(FATAL_ERROR "cmake/ThirdPartyNotices.cmake is wrong:\n  ${_endo_wrong_notices}")
endif()
endo_write_notices(${CMAKE_BINARY_DIR}/THIRD-PARTY-NOTICES.txt)
set(_endo_licence_dir ${CMAKE_INSTALL_DATADIR}/doc/endo)
install(FILES ${CMAKE_SOURCE_DIR}/LICENSE.txt ${CMAKE_BINARY_DIR}/THIRD-PARTY-NOTICES.txt
        DESTINATION ${_endo_licence_dir})
if(core-cpp_SOURCE_DIR)
    install(FILES ${core-cpp_SOURCE_DIR}/LICENSE ${core-cpp_SOURCE_DIR}/NOTICE
            DESTINATION ${_endo_licence_dir}/core-cpp)
endif()
install(FILES ${isoline_SOURCE_DIR}/LICENSE ${isoline_SOURCE_DIR}/NOTICE
        DESTINATION ${_endo_licence_dir}/isoline)

if(ENDO_TESTING)
    add_test(
        NAME third-party-notices
        COMMAND ${CMAKE_COMMAND}
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
            -P ${CMAKE_SOURCE_DIR}/cmake/tests/TestThirdPartyNotices.cmake
    )
    set_tests_properties(third-party-notices PROPERTIES TIMEOUT 300)
endif()

# The icon theme and a desktop entry on freedesktop platforms; a no-op elsewhere.
enable_freedesktop_integration(endo-bin)

# Guards the RPATH above: the build-tree binary resolves its libraries even when
# the installed one cannot, so only an installed binary can prove the install is
# usable. Unix-only, where RPATH is the mechanism being tested.
if(ENDO_TESTING AND UNIX AND NOT EMSCRIPTEN)
    add_test(
        NAME installed-binary
        COMMAND ${CMAKE_COMMAND}
            -DBUILD_DIR=${CMAKE_BINARY_DIR}
            -DCONFIG=$<CONFIG>
            -P ${CMAKE_SOURCE_DIR}/cmake/tests/TestInstalledBinary.cmake
    )
    set_tests_properties(installed-binary PROPERTIES TIMEOUT 300)
endif()

# Reads the OS-level version metadata back out of the binary the linker just
# produced. The build-tree binary is the right subject here (unlike
# installed-binary, which exists to exercise INSTALL_RPATH): every one of the
# three mechanisms is applied at link time, so if it is not in the build-tree
# binary it is nowhere. Skips itself where the platform has no probe or the
# probe tool is missing -- see cmake/tests/TestBinaryVersionMetadata.cmake.
if(ENDO_TESTING AND NOT EMSCRIPTEN)
    add_test(
        NAME binary-version-metadata
        COMMAND ${CMAKE_COMMAND}
            -DBINARY=$<TARGET_FILE:endo-bin>
            -DTARGET_SYSTEM=${CMAKE_SYSTEM_NAME}
            -DEXPECT_FILE_VERSION=${ENDO_VERSION_QUAD}
            -DEXPECT_HUMAN_VERSION=${ENDO_VERSION_HUMAN}
            -DHAVE_VERSION_RESOURCE=$<BOOL:${ENDO_HAS_VERSION_RESOURCE}>
            -DHAVE_PACKAGE_METADATA=$<BOOL:${ENDO_HAS_ELF_PACKAGE_METADATA}>
            -P ${CMAKE_SOURCE_DIR}/cmake/tests/TestBinaryVersionMetadata.cmake
    )
    set_tests_properties(binary-version-metadata PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 300)
endif()

# OS-level version metadata, so the shipped executable reports its version to the
# OS and not just to `endo --version`. Each of these is a no-op off its platform.
# The Windows one also configures and attaches endo.manifest, which carries a
# version too.
enable_windows_version_resource(endo-bin)
enable_macos_info_plist(endo-bin)
enable_elf_package_metadata(endo-bin)

# Enable sanitizers and clang-tidy for all targets
enable_sanitizers(endo-shell)
enable_sanitizers(endo-bin)
enable_clang_tidy(endo-shell)
enable_clang_tidy(endo-bin)
enable_sanitizers(test-endo-shell)
enable_clang_tidy(test-endo-shell)
