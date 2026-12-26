# The code generator, which turns typed trees into WebAssembly modules. Of Isoline, it needs only isoline::binary, see
# ENDO_ISOLINE_LIBRARY in cmake/EndoThirdParties.cmake.
add_library(endo-codegen STATIC
    Bigints.cpp
    Bigints.hpp
    Builtins.cpp
    Builtins.hpp
    CompiledModule.hpp
    Compiler.cpp
    Compiler.hpp
    Countdown.cpp
    Countdown.hpp
    Counted.hpp
    CountedSequences.cpp
    CountedValues.cpp
    CountedValues.hpp
    Crossing.cpp
    Crossing.hpp
    DebugScopes.hpp
    DebugTables.cpp
    DebugTables.hpp
    Exits.hpp
    FunctionBuilder.cpp
    FunctionBuilder.hpp
    FunctionValues.cpp
    FunctionValues.hpp
    InstructionRole.hpp
    LastUses.cpp
    LastUses.hpp
    Linking.cpp
    Linking.hpp
    Loops.hpp
    Lowering.cpp
    Lowering.hpp
    LoweringCleanup.cpp
    LoweringCommands.cpp
    LoweringControl.cpp
    LoweringCounted.cpp
    LoweringCountedThreads.cpp
    TypeDescriptions.cpp
    TypeDescriptions.hpp
    LoweringData.cpp
    LoweringFunctions.cpp
    LoweringLibrary.cpp
    LoweringLoops.cpp
    LoweringNumbers.cpp
    LoweringPatterns.cpp
    LoweringPrompt.cpp
    LoweringSequences.cpp
    LoweringStrings.cpp
    LoweringThreads.cpp
    ModuleBuilder.cpp
    ModuleBuilder.hpp
    Numbers.cpp
    Numbers.hpp
    Objects.cpp
    Objects.hpp
    Representation.cpp
    Representation.hpp
    RuntimeTypes.cpp
    RuntimeTypes.hpp
    Sequences.hpp
)
target_include_directories(endo-codegen PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(endo-codegen PUBLIC endo-typedtree ${ENDO_ISOLINE_LIBRARY})
target_link_libraries(endo-codegen PUBLIC endo-runtime-module)
enable_sanitizers(endo-codegen)
enable_clang_tidy(endo-codegen)

if(ENDO_USE_ISOLINE)
    # Measures the start of a program for docs/internals/runtime.md. Built only when asked for.
    add_executable(endo-startup-benchmark EXCLUDE_FROM_ALL benchmark/Startup.cpp)
    target_link_libraries(endo-startup-benchmark PRIVATE endo-codegen endo-runtime)
    enable_sanitizers(endo-startup-benchmark)

    # Measures the memory of a prompt after many commands, for the same document. Built only when asked for.
    add_executable(endo-prompt-benchmark EXCLUDE_FROM_ALL benchmark/Prompt.cpp)
    target_link_libraries(endo-prompt-benchmark PRIVATE endo-codegen endo-runtime)
    enable_sanitizers(endo-prompt-benchmark)
endif()

if(ENDO_TESTING)
    add_executable(test-endo-codegen
        ../runtime/test_main.cpp
        Builder_test.cpp
        DebugTables_test.cpp
        LastUses_test.cpp
        Library_test.cpp
        Trees_test.cpp
    )
    target_link_libraries(test-endo-codegen endo-codegen endo-runtime core::testing Catch2::Catch2)
    target_compile_definitions(test-endo-codegen PRIVATE
        ENDO_NATIVES_FILE="${CMAKE_SOURCE_DIR}/src/runtime/library/Natives.endoi"
        ENDO_TREES_FOLDER="${CMAKE_SOURCE_DIR}/tests-trees"
        ENDO_TREES_OF_THE_FRONT_END="${CMAKE_SOURCE_DIR}/src/typedtree/testdata"
        # The external program that commands in trees run.
        ENDO_TEST_PROGRAM="$<TARGET_FILE:endo-test-program>"
    )
    add_dependencies(test-endo-codegen endo-test-program)
    add_test(NAME test-endo-codegen COMMAND test-endo-codegen)
    set_tests_properties(test-endo-codegen PROPERTIES COST 900)
    enable_sanitizers(test-endo-codegen)
    enable_clang_tidy(test-endo-codegen)
    enable_static_linking(test-endo-codegen)
endif()
