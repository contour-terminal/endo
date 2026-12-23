# The typed tree: the interface between the strict front end and its consumers.
# docs/internals/typed-tree.md describes it. It must not depend on CoreVM.

add_library(endo-typedtree STATIC
    EnumSet.hpp
    Effects.hpp
    Effects.cpp
    Types.hpp
    Types.cpp
    Tree.hpp
    Tree.cpp
    Validator.hpp
    Validator.cpp
    Marks.cpp

    # The text form
    Text.hpp
    TextCursor.hpp
    TextCursor.cpp
    TextForms.hpp
    TextReader.cpp
    TextScalars.hpp
    TextScalars.cpp
    TextTokens.hpp
    TextTokens.cpp
    TextWriter.cpp

    # The parts of the validator
    ValidatorFacts.hpp
    ValidatorFacts.cpp
    ValidatorParts.hpp
    ValidatorDeclarations.cpp
    ValidatorFlow.cpp
    ValidatorNodes.cpp
    ValidatorPatterns.cpp
    ValidatorRoles.hpp
    ValidatorRoles.cpp
    ValidatorStructure.cpp
)

target_link_libraries(endo-typedtree PUBLIC core::base)
target_include_directories(endo-typedtree PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

# Enable sanitizers and clang-tidy for the production library (always).
enable_sanitizers(endo-typedtree)
enable_clang_tidy(endo-typedtree)

# Unit tests
if(ENDO_TESTING)
    add_executable(test-endo-typedtree
        test_main.cpp
        TestText.hpp
        TestTree.hpp
        Commands_test.cpp
        Effects_test.cpp
        Tables_test.cpp
        Text_test.cpp
        TextErrors_test.cpp
        TextScalars_test.cpp
        Types_test.cpp
        Validator_test.cpp
        ValidatorDeclarations_test.cpp
        ValidatorFlow_test.cpp
        ValidatorPatterns_test.cpp
    )
    target_link_libraries(test-endo-typedtree endo-typedtree core::testing Catch2::Catch2)
    target_compile_definitions(test-endo-typedtree PRIVATE
        ENDO_TYPEDTREE_TESTDATA="${CMAKE_CURRENT_SOURCE_DIR}/testdata"
    )
    add_test(NAME test-endo-typedtree COMMAND test-endo-typedtree)
    enable_sanitizers(test-endo-typedtree)
    enable_clang_tidy(test-endo-typedtree)
endif()
