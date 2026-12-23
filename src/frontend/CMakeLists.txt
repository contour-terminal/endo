# The front end of the strict language: it reads source and produces the typed tree of
# src/typedtree. It must not depend on CoreVM; src/CMakeLists.txt checks that.

add_library(endo-frontend STATIC
    Diagnostic.hpp
    Diagnostic.cpp
    Utf8.hpp
    catalogue/BuiltinCommands.hpp
    catalogue/Catalogue.hpp
    catalogue/Catalogue.cpp
    catalogue/LibraryFile.hpp
    check/BuiltinSchemes.hpp
    check/BuiltinSchemes.cpp
    check/ClosestName.hpp
    check/ClosestName.cpp
    check/CommandPlaces.hpp
    check/CommandPlaces.cpp
    check/DeclaredTypes.hpp
    check/DeclaredTypes.cpp
    check/Exhaustiveness.hpp
    check/Exhaustiveness.cpp
    check/FileKind.hpp
    check/FileKind.cpp
    check/FileNames.hpp
    check/FileNames.cpp
    check/ImportGraph.hpp
    check/ImportGraph.cpp
    check/Inference.hpp
    check/Inference.cpp
    check/Inferrer.hpp
    check/InferrerBranch.cpp
    check/InferrerCommand.cpp
    check/InferrerDefinition.cpp
    check/InferrerExit.cpp
    check/InferrerExpr.cpp
    check/InferrerImport.cpp
    check/InferrerOperator.cpp
    check/InferrerPattern.cpp
    check/InferrerProperty.cpp
    check/InferrerQuantity.cpp
    check/InferrerRecord.cpp
    check/InferrerSequence.cpp
    check/InferrerStatement.cpp
    check/InferrerTypeDecl.cpp
    check/InferrerUnion.cpp
    check/Library.hpp
    check/Library.cpp
    check/LocalNames.hpp
    check/LocalNames.cpp
    check/Lowerer.hpp
    check/Lowerer.cpp
    check/LowererBlock.cpp
    check/LowererCall.cpp
    check/LowererExpr.cpp
    check/LowererFunction.cpp
    check/LowererOperator.cpp
    check/LowererPattern.cpp
    check/LowererTop.cpp
    check/LowererWrapped.cpp
    check/Lowering.hpp
    check/Lowering.cpp
    check/Modules.hpp
    check/Modules.cpp
    check/NameErrors.hpp
    check/NameErrors.cpp
    check/NameLookup.hpp
    check/NameLookup.cpp
    check/NameReporter.hpp
    check/NameReporter.cpp
    check/NameTable.hpp
    check/NameTable.cpp
    check/NotLowered.hpp
    check/NumberText.hpp
    check/NumberText.cpp
    check/PatternMatrix.hpp
    check/PatternMatrix.cpp
    check/PatternShape.hpp
    check/PatternShape.cpp
    check/Reports.hpp
    check/RepeatedNames.hpp
    check/RepeatedNames.cpp
    check/Quantities.hpp
    check/Resolver.hpp
    check/Resolver.cpp
    check/RuleCaptures.cpp
    check/RuleExports.cpp
    check/RuleParts.hpp
    check/RulePlaces.cpp
    check/RuleRecursiveTypes.cpp
    check/RuleResources.cpp
    check/RuleUnused.cpp
    check/RuleWalk.hpp
    check/RuleYields.cpp
    check/Rules.hpp
    check/Rules.cpp
    check/Scheme.hpp
    check/Scheme.cpp
    check/Target.hpp
    check/TreeDeclarations.hpp
    check/TreeDeclarations.cpp
    check/TreeUses.hpp
    check/TreeUses.cpp
    check/TypeAliases.hpp
    check/TypeAliases.cpp
    check/TypeErrors.hpp
    check/TypeErrors.cpp
    check/TypeOutput.hpp
    check/TypeOutput.cpp
    check/Unifier.hpp
    check/Unifier.cpp
    check/UnionCases.hpp
    check/UnionCases.cpp
    syntax/Command.hpp
    syntax/CommandWord.hpp
    syntax/CommandWord.cpp
    syntax/LostNames.hpp
    syntax/LostNames.cpp
    syntax/Natives.hpp
    syntax/Parser.hpp
    syntax/Parser.cpp
    syntax/ParserCommand.cpp
    syntax/ParserCommandError.cpp
    syntax/ParserControl.cpp
    syntax/ParserDecl.cpp
    syntax/ParserError.cpp
    syntax/ParserExpr.cpp
    syntax/ParserLet.cpp
    syntax/ParserLiteral.cpp
    syntax/ParserNatives.cpp
    syntax/ParserPattern.cpp
    syntax/ParserStmt.cpp
    syntax/ParserType.cpp
    syntax/Printer.hpp
    syntax/Printer.cpp
    syntax/ShellText.hpp
    syntax/ShellText.cpp
    syntax/StringEscape.hpp
    syntax/Syntax.hpp
    syntax/Table.hpp
    syntax/TokenCursor.hpp
    syntax/TokenCursor.cpp
)

target_link_libraries(endo-frontend PUBLIC endo-typedtree endo-lexer core::platform PRIVATE core::base unicode::unicode)
target_include_directories(endo-frontend PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

# The built-in functions and types. The files belong to the runtime, but it is not needed to read them.
include(EmbedFiles)
endo_embed_files(endo-frontend
    FUNCTION endo::frontend::embeddedLibraryFiles
    HEADER frontend/catalogue/LibraryFile.hpp
    DIRECTORY "${PROJECT_SOURCE_DIR}/src/runtime/library"
    FILES Natives.endoi Prelude.endo Seq.endo
)

# Enable sanitizers and clang-tidy for the production library (always).
enable_sanitizers(endo-frontend)
enable_clang_tidy(endo-frontend)

# Unit tests
if(ENDO_TESTING)
    add_executable(test-endo-frontend
        test_main.cpp
        Diagnostic_test.cpp
        LexerOptions_test.cpp
        catalogue/Catalogue_test.cpp
        check/ClosestName_test.cpp
        check/Exhaustiveness_test.cpp
        check/FileKind_test.cpp
        check/ImportGraph_test.cpp
        check/Inference_test.cpp
        check/InferenceAlias_test.cpp
        check/InferenceCommand_test.cpp
        check/InferenceExit_test.cpp
        check/InferenceModule_test.cpp
        check/InferenceProperty_test.cpp
        check/InferenceSound_test.cpp
        check/InferenceRecord_test.cpp
        check/InferenceSequence_test.cpp
        check/InferenceUnion_test.cpp
        check/Library_test.cpp
        check/LoweringData_test.cpp
        check/Lowering_test.cpp
        check/Modules_test.cpp
        check/NumberText_test.cpp
        check/RepeatedNames_test.cpp
        check/Resolver_test.cpp
        check/Rules_test.cpp
        check/Unifier_test.cpp
        syntax/Corpus_test.cpp
        syntax/ParserCommand_test.cpp
        syntax/ParserCommandError_test.cpp
        syntax/ParserDecl_test.cpp
        syntax/ParserDeclError_test.cpp
        syntax/ParserExpr_test.cpp
        syntax/ParserLayout_test.cpp
        syntax/ParserNatives_test.cpp
        syntax/ParserError_test.cpp
        syntax/ParserRobust_test.cpp
    )
    target_link_libraries(test-endo-frontend endo-frontend core::testing Catch2::Catch2)
    target_compile_definitions(test-endo-frontend PRIVATE
        ENDO_STRICT_TESTS_DIR="${CMAKE_SOURCE_DIR}/tests-strict"
        ENDO_TYPED_TREES_DIR="${CMAKE_SOURCE_DIR}/src/typedtree/testdata")
    add_test(NAME test-endo-frontend COMMAND test-endo-frontend)
    enable_sanitizers(test-endo-frontend)
    enable_clang_tidy(test-endo-frontend)
endif()
