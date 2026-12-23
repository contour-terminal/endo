# The code generator, which turns typed trees into WebAssembly modules for Isoline. endo itself links it only with
# ENDO_ISOLINE_SHELL; see ENDO_USE_ISOLINE in cmake/EndoThirdParties.cmake.
if(ENDO_USE_ISOLINE)
    add_library(endo-codegen STATIC
        Builtins.cpp
        Builtins.hpp
        CompiledModule.hpp
        Compiler.cpp
        Compiler.hpp
        Countdown.cpp
        Countdown.hpp
        Exits.hpp
        FunctionBuilder.cpp
        FunctionBuilder.hpp
        FunctionValues.cpp
        FunctionValues.hpp
        Linking.cpp
        Linking.hpp
        Loops.hpp
        Lowering.cpp
        Lowering.hpp
        LoweringCleanup.cpp
        LoweringControl.cpp
        LoweringData.cpp
        LoweringFunctions.cpp
        LoweringLoops.cpp
        LoweringNumbers.cpp
        LoweringPatterns.cpp
        LoweringSequences.cpp
        LoweringStrings.cpp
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
    target_link_libraries(endo-codegen PUBLIC endo-typedtree isoline::core)
    # Only for the bytes of the runtime module.
    target_link_libraries(endo-codegen PRIVATE endo-runtime)
    enable_sanitizers(endo-codegen)
    enable_clang_tidy(endo-codegen)

    # Measures the start of a program for docs/internals/runtime.md. Built only when asked for.
    add_executable(endo-startup-benchmark EXCLUDE_FROM_ALL benchmark/Startup.cpp)
    target_link_libraries(endo-startup-benchmark PRIVATE endo-codegen endo-runtime)
    enable_sanitizers(endo-startup-benchmark)
endif()

if(ENDO_TESTING)
    add_executable(test-endo-codegen
        ../runtime/test_main.cpp
        Builder_test.cpp
        Trees_test.cpp
    )
    target_link_libraries(test-endo-codegen endo-codegen endo-runtime core::testing Catch2::Catch2)
    target_compile_definitions(test-endo-codegen PRIVATE
        ENDO_TREES_FOLDER="${CMAKE_SOURCE_DIR}/tests-trees"
        ENDO_TREES_OF_THE_FRONT_END="${CMAKE_SOURCE_DIR}/src/typedtree/testdata"
    )
    add_test(NAME test-endo-codegen COMMAND test-endo-codegen)
    enable_sanitizers(test-endo-codegen)
    enable_clang_tidy(test-endo-codegen)
    enable_static_linking(test-endo-codegen)
endif()
