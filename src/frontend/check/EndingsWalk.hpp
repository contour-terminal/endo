// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/EndingsSizes.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/syntax/Syntax.hpp>

/// @file EndingsWalk.hpp
/// What repeats in a file, and what it changes. findEndings() decides from it.

namespace endo::frontend
{

/// A parameter of a function that can call itself.
struct FoundParameter
{
    std::string name; ///< Its name; empty if it is a pattern.
};

/// What a `decreases` names.
struct WrittenMeasure
{
    SourceRange range;                   ///< The clause.
    std::vector<ParameterId> parameters; ///< The parameters, or something in them.
    std::vector<std::size_t> variables;  ///< The `let mut`, and names for new refs.
    bool namesChange {}; ///< Whether it names something else that can change, such as any ref.
};

/// A function of a `let rec`.
struct RecursiveFunction
{
    syntax::NodeId name {};                 ///< Its NamePattern.
    std::size_t group {};                   ///< The same for all functions of one `let rec`.
    std::vector<ParameterId> parameters;    ///< Its parameters.
    std::optional<uint32_t> fixedArguments; ///< The parameters in front of a `...rest`, if it has one.
    std::optional<WrittenMeasure> measure;  ///< Its `decreases`.
};

/// A use of a function in its own `let rec`.
struct RecursiveCall
{
    std::size_t caller {};       ///< The function whose body has it.
    std::size_t callee {};       ///< The function that is called.
    std::vector<Size> arguments; ///< One for each parameter of the callee.
    /// For each argument whether a condition that decides about the call limits the parameter that the
    /// argument counts, on the side to which it counts.
    std::vector<bool> isLimited;
    SourceRange range; ///< Where it stands.
};

/// A `let mut`, or a ref that a `let` makes.
struct FoundVariable
{
    std::string name;            ///< Its name, with `.value` for a ref.
    bool isRef {};               ///< Whether it is a ref.
    std::size_t functions {};    ///< How many functions are around it.
    bool isEscaped {};           ///< Whether the ref is used in another way than to read or write it.
    bool isAssigned {};          ///< Whether anything assigns to it.
    bool isAssignedElsewhere {}; ///< Whether a function that is further inside assigns to it.
};

/// A limit of a variable.
struct VariableBound
{
    std::size_t variable {}; ///< Which one.
    Bound bound {};          ///< How it is limited.
};

/// An assignment in a loop.
struct FoundChange
{
    std::size_t variable {}; ///< What is changed.
    SizeRelation step {};    ///< The new value, compared with the old one.
    bool isCertain {};       ///< Whether it happens in each round that does not end the loop.
};

/// A `while` or `for`.
struct FoundLoop
{
    std::optional<syntax::NodeId> whileNode;    ///< The statement, if it is a `while`.
    SourceRange range;                          ///< Where it stands.
    std::optional<WrittenMeasure> measure;      ///< Its `decreases`.
    std::vector<VariableBound> compared;        ///< The variables that its condition compares.
    std::vector<FoundChange> changes;           ///< The assignments in it.
    std::unordered_set<syntax::NodeId> certain; ///< The assignments that are in no branch.
    bool hasContinue {};                        ///< Whether a `continue` was found so far.
};

/// Everything that decides about the endings of a file.
struct Findings
{
    std::vector<FoundParameter> parameters; ///< By their ids.
    std::vector<RecursiveFunction> functions;
    std::vector<RecursiveCall> calls;
    std::vector<FoundVariable> variables;
    std::vector<FoundLoop> loops;
};

/// Goes through a file once.
/// @param file The file.
/// @param catalogue The built-in functions.
/// @param imported The modules that the file imports.
/// @return What repeats in it. What is not known in there has an unknown size.
[[nodiscard]] Findings findRepetitions(TypedFile const& file,
                                       Catalogue const& catalogue,
                                       ModuleExports const& imported);

} // namespace endo::frontend
