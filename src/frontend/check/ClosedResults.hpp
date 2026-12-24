// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <frontend/check/Inference.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// What a name for a closed value, or for something that holds it, tells about it.
struct ClosedName
{
    /// What else the value of the name can hold.
    enum class Holds : uint8_t
    {
        Others,   ///< Other values that must be closed, too.
        OnlyThis, ///< Nothing else that must be closed; also if the name is that of the value itself.
    };

    std::string text; ///< The name that a message uses for the value.
    /// The part of a tuple or record that has the value: its number or the name of the field. Nothing if the
    /// name is that of the value itself, or if that is not known.
    std::optional<std::string> part {};
    Holds holds {}; ///< What else is in it.
};

/// The names of values that are closed at the end of a block or arm, by the locals of the source.
using ClosedNames = std::unordered_map<typedtree::LocalId, ClosedName>;

/// How a closed value is given out.
enum class GivenAs : uint8_t
{
    Whole, ///< By a name for it, or for something that holds it.
    Part,  ///< As a field or element of what holds it.
    Later, ///< Some code that uses it is given out, and runs after the value is closed.
};

/// A place where a closed value is given out.
struct ClosedResult
{
    SourceRange range;      ///< Where the value is named.
    std::string name;       ///< What a message calls it.
    GivenAs how {};         ///< How it is given out.
    syntax::NodeId node {}; ///< The expression that names it.
};

/// A question about an expression or pattern.
using NodeTest = std::function<bool(syntax::NodeId)>;

/// A question about an expression.
using ExprTest = std::function<bool(syntax::Expr const&)>;

/// What has to be known about the types and functions in an expression.
struct ValueTests
{
    NodeTest
        canHold; ///< Whether the value of an expression or pattern can have one in it that must be closed.
    /// The same, but only if the type is not too large to look through. What an error says relies on this.
    NodeTest isKnownToHold;
    /// The arguments of a call that are in its result exactly once for sure, as in `id x`.
    std::function<std::vector<syntax::Expr const*>(syntax::Expr const&)> givenOnBy;
    NodeTest holdsCode; ///< Whether a value can have code in it that runs later: a function, `lazy` or `seq`.
    NodeTest canHoldCode; ///< The same, but a type variable can stand for such a value, too.
    ExprTest isClosing;   ///< Whether a function closes what it is given.
    /// Whether one of these values, or code that uses it, can still be somewhere when an expression has run,
    /// besides its result, because a function keeps it.
    std::function<bool(syntax::Expr const&, std::span<typedtree::LocalId const>)> canStay;
};

/// @param access A field or element of something.
/// @return The number or the name of the part of a tuple or record, as in ClosedName::part, if `access` is
/// one
///         of a name, maybe with further parts of it; nothing if it is anything else.
[[nodiscard]] std::optional<std::string> firstPartOf(syntax::Expr const& access);

/// Finds the other names that an expression gives to closed values, as `y` in `match h with | y -> …`.
/// @param names The names from outside.
/// @return These and all others.
[[nodiscard]] ClosedNames withOtherNames(TypedFile const& file,
                                         syntax::Expr const& expr,
                                         ClosedNames names,
                                         ValueTests const& tests);

/// Finds the values that a block or arm closes and still gives to what is around it: as its result, alone or
/// in a case, tuple, record or list, or in an `Error` that a `?` passes on; or used in a `fun`, `lazy` or
/// `seq` that it gives. What a function computes from such a value does not count, unless it passes it on.
/// @param file The file of the expression.
/// @param expr The block, or the body of the arm.
/// @param closed What is closed at its end, see withOtherNames().
/// @param tests What is known about the types.
/// @return The places, each once for each way in which it was found.
[[nodiscard]] std::vector<ClosedResult> closedResultsOf(TypedFile const& file,
                                                        syntax::Expr const& expr,
                                                        ClosedNames const& closed,
                                                        ValueTests const& tests);

/// Tells whether code that uses a closed value can still run after a block or arm, for what closedResultsOf()
/// does not find: a function may put it into what it gives, or keep it, and so may an assignment. This is a
/// guess that is wrong only in one direction.
/// @param expr The block, or the body of the arm.
/// @param closed What is closed at its end, see withOtherNames().
/// @param code The names of what comes from the same place as the closed values and can have code in it. That
///        may use them, so any use of such a name counts if code can leave the expression.
[[nodiscard]] bool canBeUsedLater(TypedFile const& file,
                                  syntax::Expr const& expr,
                                  ClosedNames const& closed,
                                  std::span<typedtree::LocalId const> code,
                                  ValueTests const& tests);

} // namespace endo::frontend
