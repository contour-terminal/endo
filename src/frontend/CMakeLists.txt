# The front end of the strict language: it reads source and produces the typed tree of
# src/typedtree.

# Without what endo-write-catalogue writes, since that tool needs these files itself.
add_library(endo-frontend-objects OBJECT
    Analysis.hpp
    Analysis.cpp
    AnalysisEffects.hpp
    AnalysisEffects.cpp
    AnalysisOwners.hpp
    AnalysisOwners.cpp
    AnalysisNames.hpp
    AnalysisNames.cpp
    Diagnostic.hpp
    Diagnostic.cpp
    DocComment.hpp
    Fixes.hpp
    Fixes.cpp
    KeptModules.hpp
    KeptModules.cpp
    SourcePosition.hpp
    SourcePosition.cpp
    Utf8.hpp
    catalogue/BuiltinCommands.hpp
    catalogue/Catalogue.hpp
    catalogue/Catalogue.cpp
    catalogue/EmbeddedCatalogue.hpp
    catalogue/EmbeddedCatalogue.cpp
    catalogue/LibraryFile.hpp
    catalogue/OwnedKinds.hpp
    catalogue/ResultSources.hpp
    catalogue/ShellProperties.hpp
    check/BuiltinSchemes.hpp
    check/BuiltinSchemes.cpp
    check/CallArguments.hpp
    check/Checker.hpp
    check/Checker.cpp
    check/ClauseFinder.hpp
    check/ClauseFinder.cpp
    check/ClosestName.hpp
    check/ClosestName.cpp
    check/CommandBraces.hpp
    check/CommandBraces.cpp
    check/CommandPlaces.hpp
    check/ClosedResults.hpp
    check/ClosedResults.cpp
    check/CommandPlaces.cpp
    check/CommandWords.hpp
    check/CommandWords.cpp
    check/DeclaredTypes.hpp
    check/DeclaredTypes.cpp
    check/EffectGraph.hpp
    check/EffectGraph.cpp
    check/EffectInference.hpp
    check/EffectInference.cpp
    check/EffectScheme.hpp
    check/EffectScheme.cpp
    check/EffectShapes.hpp
    check/EffectShapes.cpp
    check/EffectFixes.hpp
    check/EffectFixes.cpp
    check/EffectMessages.hpp
    check/EffectMessages.cpp
    check/EffectPlaces.hpp
    check/EffectPlaces.cpp
    check/EffectRules.hpp
    check/EffectRules.cpp
    check/EffectWalk.hpp
    check/EffectWalk.cpp
    check/EffectWalkCall.cpp
    check/EffectWalkCommand.cpp
    check/EffectWalkState.cpp
    check/EffectWalkText.cpp
    check/Endings.hpp
    check/FileEffects.hpp
    check/Endings.cpp
    check/EndingsGroup.hpp
    check/EndingsGroup.cpp
    check/EndingsSizes.hpp
    check/EndingsSizes.cpp
    check/EndingsWalk.hpp
    check/EndingsWalk.cpp
    check/Exhaustiveness.hpp
    check/Exhaustiveness.cpp
    check/FileKind.hpp
    check/FileKind.cpp
    check/FileNames.hpp
    check/FileNames.cpp
    check/ImportGraph.hpp
    check/ImportGraph.cpp
    check/HeldTypes.hpp
    check/HeldTypes.cpp
    check/Inference.hpp
    check/Inference.cpp
    check/Inferrer.hpp
    check/PromptOnlyCommands.hpp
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
    check/KeptValues.hpp
    check/Library.hpp
    check/Library.cpp
    check/LocalNames.hpp
    check/LocalNames.cpp
    check/Lowerer.hpp
    check/Lowerer.cpp
    check/LowererBlock.cpp
    check/LowererCall.cpp
    check/LowererCommand.cpp
    check/LowererExpr.cpp
    check/LowererFunction.cpp
    check/LowererOperator.cpp
    check/LowererPattern.cpp
    check/LowererPrompt.cpp
    check/LowererProperty.cpp
    check/LowererSequence.cpp
    check/LowererTop.cpp
    check/LowererWrapped.cpp
    check/Lowering.hpp
    check/Lowering.cpp
    check/ModuleCheck.hpp
    check/ModuleCheck.cpp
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
    check/NotChecked.hpp
    check/NotChecked.cpp
    check/LoweringNames.hpp
    check/NotLowered.hpp
    check/NumberText.hpp
    check/NumberText.cpp
    check/OpenFacts.hpp
    check/OpenFacts.cpp
    check/OwnedPaths.hpp
    check/OwnedPaths.cpp
    check/OwnedValues.hpp
    check/OwnedValues.cpp
    check/Ownership.hpp
    check/Ownership.cpp
    check/OwnershipAnalysis.hpp
    check/OwnershipArms.cpp
    check/OwnershipRemarks.hpp
    check/OwnershipRemarks.cpp
    check/OwnershipWarnings.cpp
    check/PatternMatrix.hpp
    check/PatternMatrix.cpp
    check/PatternShape.hpp
    check/PatternShape.cpp
    check/PropertyHints.hpp
    check/PropertyHints.cpp
    check/Reports.hpp
    check/RepeatedNames.hpp
    check/RepeatedNames.cpp
    check/Quantities.hpp
    check/Resolver.hpp
    check/Resolver.cpp
    check/RuleCaptures.cpp
    check/RuleCollectedTypes.cpp
    check/RuleConstantFloats.cpp
    check/RuleExports.cpp
    check/RuleClosedResults.cpp
    check/RuleLostResults.cpp
    check/RuleAliases.cpp
    check/RuleOptionValues.cpp
    check/RuleParts.hpp
    check/RulePlaces.cpp
    check/RuleRecursiveTypes.cpp
    check/RuleReservedNames.cpp
    check/RuleResources.cpp
    check/RuleUnused.cpp
    check/RuleWalk.hpp
    check/RuleYields.cpp
    check/Rules.hpp
    check/Rules.cpp
    check/Scheme.hpp
    check/Scheme.cpp
    check/Signatures.hpp
    check/Signatures.cpp
    check/StoredValues.cpp
    check/Target.hpp
    check/TreeDeclarations.hpp
    check/TreeDeclarations.cpp
    check/TreeUses.hpp
    check/TreeUses.cpp
    check/TypeAliases.hpp
    check/TypeAliases.cpp
    check/TypeConditions.hpp
    check/TypeConditions.cpp
    check/TypeErrors.hpp
    check/TypeErrors.cpp
    check/TypeOutput.hpp
    check/TypeOutput.cpp
    check/Unifier.hpp
    check/Unifier.cpp
    check/ValueParts.hpp
    check/ValueParts.cpp
    check/ValueSources.hpp
    check/ValueSources.cpp
    check/UnionCases.hpp
    check/TypeCircles.hpp
    check/TypeCircles.cpp
    check/UnionCases.cpp
    prompt/Prompt.hpp
    prompt/Prompt.cpp
    prompt/PromptCheck.hpp
    prompt/PromptCheck.cpp
    prompt/PromptFeed.hpp
    prompt/PromptFeed.cpp
    prompt/PromptScope.hpp
    prompt/PromptScope.cpp
    prompt/PromptHighlights.hpp
    prompt/PromptHighlights.cpp
    prompt/PromptTypes.hpp
    prompt/PromptView.hpp
    prompt/PromptView.cpp
    prompt/PromptViewContents.hpp
    prompt/SessionFileCheck.hpp
    prompt/SessionFileCheck.cpp
    prompt/SessionModules.hpp
    prompt/SessionModules.cpp
    syntax/Command.hpp
    syntax/CommandWord.hpp
    syntax/CommandWord.cpp
    syntax/DroppedSyntax.cpp
    syntax/DroppedSyntax.hpp
    syntax/LostNames.hpp
    syntax/Dialect.hpp
    syntax/HereDocument.cpp
    syntax/HereDocument.hpp
    syntax/LostNames.cpp
    syntax/Natives.hpp
    syntax/Dialect.hpp
    syntax/Parser.hpp
    syntax/Parser.cpp
    syntax/ParserCommand.cpp
    syntax/ParserCommandError.cpp
    syntax/ParserControl.cpp
    syntax/ParserDecl.cpp
    syntax/ParserEnvironment.cpp
    syntax/ParserError.cpp
    syntax/ParserExpr.cpp
    syntax/ParserLet.cpp
    syntax/ParserLiteral.cpp
    syntax/ParserNatives.cpp
    syntax/ParserPattern.cpp
    syntax/ParserPrompt.cpp
    syntax/ParserStmt.cpp
    syntax/ParserType.cpp
    syntax/Printer.hpp
    syntax/Printer.cpp
    syntax/PromptBlock.hpp
    syntax/PromptBlock.cpp
    syntax/PromptLine.hpp
    syntax/PromptLine.cpp
    syntax/PromptOperand.hpp
    syntax/PromptOperand.cpp
    syntax/PromptRest.hpp
    syntax/PromptRest.cpp
    syntax/PromptStart.hpp
    syntax/PromptStart.cpp
    syntax/PromptStartHints.hpp
    syntax/PromptStartHints.cpp
    syntax/PromptText.hpp
    syntax/PromptText.cpp
    syntax/PromptVariables.cpp
    syntax/PromptWords.hpp
    syntax/PromptWords.cpp
    syntax/ShellText.hpp
    syntax/ShellText.cpp
    syntax/StringEscape.hpp
    syntax/Syntax.hpp
    syntax/Table.hpp
    syntax/TextFunctions.hpp
    syntax/TokenCursor.hpp
    syntax/TokenCursor.cpp
    syntax/WordScope.hpp
)

add_library(endo-frontend STATIC $<TARGET_OBJECTS:endo-frontend-objects>)
foreach(target IN ITEMS endo-frontend-objects endo-frontend)
    target_link_libraries(${target} PUBLIC endo-typedtree endo-lexer core::platform
        PRIVATE core::base unicode::unicode)
    target_include_directories(${target} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
    # Enable sanitizers and clang-tidy for the production library (always).
    enable_sanitizers(${target})
    enable_clang_tidy(${target})
endforeach()

# The built-in functions and types. The files belong to the runtime, but it is not needed to read them.
include(EmbedFiles)
endo_embed_files(endo-frontend-objects
    FUNCTION endo::frontend::embeddedLibraryFiles
    HEADER frontend/catalogue/LibraryFile.hpp
    DIRECTORY "${PROJECT_SOURCE_DIR}/src/runtime/library"
    FILES Natives.endoi Prelude.endo Seq.endo
)

# The types of all functions of the library, and what those written in Endo need of their type variables. To find that
# out takes endo much longer than all else that the front end does at a start.
if(CMAKE_CROSSCOMPILING)
    # The tool is not built for the machine that builds endo, so endo reads and checks the library itself.
    set(catalogue "${CMAKE_CURRENT_BINARY_DIR}/catalogue.not_embedded.cpp")
    file(CONFIGURE OUTPUT "${catalogue}" @ONLY CONTENT [[
// Generated by CMake for a cross-compiled endo. Do not edit.
#include <frontend/catalogue/EmbeddedCatalogue.hpp>

endo::frontend::EmbeddedCatalogue endo::frontend::embeddedCatalogue() noexcept
{
    return {};
}
]])
else()
    add_executable(endo-write-catalogue catalogue/WriteCatalogue.cpp $<TARGET_OBJECTS:endo-frontend-objects>)
    target_link_libraries(endo-write-catalogue PRIVATE endo-typedtree endo-lexer core::platform core::base
        unicode::unicode)
    target_include_directories(endo-write-catalogue PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
    enable_sanitizers(endo-write-catalogue)
    enable_clang_tidy(endo-write-catalogue)
    enable_static_linking(endo-write-catalogue)

    set(catalogue "${CMAKE_CURRENT_BINARY_DIR}/catalogue.embedded.cpp")
    add_custom_command(
        OUTPUT "${catalogue}"
        COMMAND endo-write-catalogue "${catalogue}"
        DEPENDS endo-write-catalogue
        COMMENT "Checking Prelude.endo and Seq.endo"
        VERBATIM
    )
endif()
set_source_files_properties("${catalogue}" PROPERTIES SKIP_LINTING ON)
target_sources(endo-frontend PRIVATE "${catalogue}")

# Unit tests
if(ENDO_TESTING)
    add_executable(test-endo-frontend
        test_main.cpp
        Analysis_test.cpp
        Diagnostic_test.cpp
        Fixes_test.cpp
        KeptModules_test.cpp
        LexerOptions_test.cpp
        SourcePosition_test.cpp
        catalogue/Catalogue_test.cpp
        catalogue/ShellProperties_test.cpp
        check/Checker_test.cpp
        check/ClosestName_test.cpp
        check/CommandBraces_test.cpp
        check/CommandWords_test.cpp
        check/EffectCorpus_test.cpp
        check/EffectGraph_test.cpp
        check/EffectInference_test.cpp
        check/EffectRules_test.cpp
        check/EffectScheme_test.cpp
        check/EffectWalkCommand_test.cpp
        check/EffectWalkState_test.cpp
        check/EndingsGroup_test.cpp
        check/Endings_test.cpp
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
        check/LoweringCommand_test.cpp
        check/LoweringData_test.cpp
        check/LoweringClauses_test.cpp
        check/LoweringExit_test.cpp
        check/LoweringLibrary_test.cpp
        check/LoweringOrder_test.cpp
        check/LoweringProperty_test.cpp
        check/LoweringSequence_test.cpp
        check/Lowering_test.cpp
        check/Modules_test.cpp
        check/NumberText_test.cpp
        check/Ownership_test.cpp
        check/OwnershipWarnings_test.cpp
        check/PromptCalls_test.cpp
        check/Program_test.cpp
        check/RepeatedNames_test.cpp
        check/Resolver_test.cpp
        check/RuleOptionValues_test.cpp
        check/Rules_test.cpp
        check/Signatures_test.cpp
        check/Unifier_test.cpp
        prompt/Prompt_test.cpp
        prompt/PromptAlias_test.cpp
        prompt/PromptCorpus_test.cpp
        prompt/PromptCheck_test.cpp
        prompt/PromptEffects_test.cpp
        prompt/PromptCommands_test.cpp
        prompt/PromptFeed_test.cpp
        prompt/PromptScope_test.cpp
        prompt/PromptView_test.cpp
        prompt/PromptTypes_test.cpp
        prompt/SessionFile_test.cpp
        prompt/TestFrontEnd.hpp
        prompt/TestPrompt.hpp
        prompt/TestRefusedLines.hpp
        syntax/Corpus_test.cpp
        syntax/DroppedSyntax_test.cpp
        syntax/HereDocument_test.cpp
        syntax/ParserCommand_test.cpp
        syntax/ParserComment_test.cpp
        syntax/ParserCommandError_test.cpp
        syntax/ParserDecl_test.cpp
        syntax/ParserDeclError_test.cpp
        syntax/ParserExpr_test.cpp
        syntax/ParserLayout_test.cpp
        syntax/ParserNatives_test.cpp
        syntax/ParserError_test.cpp
        syntax/ParserRobust_test.cpp
        syntax/PromptEscape_test.cpp
        syntax/PromptLine_test.cpp
        syntax/PromptRest_test.cpp
        syntax/PromptStart_test.cpp
        syntax/PromptVariables_test.cpp
        syntax/PromptWords_test.cpp
    )
    target_link_libraries(test-endo-frontend endo-frontend core::testing Catch2::Catch2)
    target_compile_definitions(test-endo-frontend PRIVATE
        ENDO_NATIVE_EFFECTS="${CMAKE_CURRENT_SOURCE_DIR}/testdata/native-effects.txt"
        ENDO_EFFECT_EXCEPTIONS="${CMAKE_CURRENT_SOURCE_DIR}/testdata/effect-exceptions.txt"
        ENDO_EXAMPLES_DIR="${CMAKE_SOURCE_DIR}/examples"
        ENDO_PROMPT_LINES="${CMAKE_CURRENT_SOURCE_DIR}/testdata/prompt-lines.txt"
        ENDO_STRICT_TESTS_DIR="${CMAKE_SOURCE_DIR}/tests"
        ENDO_TYPED_TREES_DIR="${CMAKE_SOURCE_DIR}/src/typedtree/testdata")
    add_test(NAME test-endo-frontend COMMAND test-endo-frontend)
    enable_sanitizers(test-endo-frontend)
    enable_clang_tidy(test-endo-frontend)
endif()
