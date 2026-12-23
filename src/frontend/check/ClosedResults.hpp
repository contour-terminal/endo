// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <frontend/check/Inference.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// The names of values that are closed at the end of a block or arm, by the locals of the source. Each has
/// the name that a message uses for the value.
using ClosedNames = std::unordered_map<typedtree::LocalId, std::string>;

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
    SourceRange range; ///< Where the value is named.
    std::string name;  ///< What a message calls it.
    GivenAs how {};    ///< How it is given out.
};

/// A question about an expression.
using ExprTest = std::function<bool(syntax::Expr const&)>;

/// Finds the values that a block or arm closes and still gives to what is around it: as its result, alone or
/// in a case, tuple, record or list, or in an `Error` that a `?` passes on; or used in a `fun`, `lazy` or
/// `seq` that it gives. What a function computes from such a value does not count.
/// @param file The file of the expression.
/// @param expr The block, or the body of the arm.
/// @param closed What is closed at its end.
/// @param canHold Whether the value of an expression can have one in it that must be closed.
/// @return The places, each once for each way in which it was found.
[[nodiscard]] std::vector<ClosedResult> closedResultsOf(TypedFile const& file,
                                                        syntax::Expr const& expr,
                                                        ClosedNames const& closed,
                                                        ExprTest const& canHold);

/// A value that an arm takes and that must be closed.
struct ArmValue
{
    std::set<typedtree::LocalId> names; ///< Those for it, and for what holds it.
    /// Those for something that holds only this one, so that each part which can hold one has it.
    std::set<typedtree::LocalId> onlyHolders;
};

/// Looks at what an arm does with a value on each path.
class ArmPaths
{
  public:
    /// @param file The file of the arm.
    /// @param canHold See closedResultsOf().
    /// @param isClosing Whether a function closes what it is given.
    ArmPaths(TypedFile const& file, ExprTest canHold, ExprTest isClosing):
        _file { file }, _canHold { std::move(canHold) }, _isClosing { std::move(isClosing) }
    {
    }

    /// @param expr The body of the arm, or an expression that gives its value.
    /// @return Whether each path that gets to its end gives the value on or closes it.
    [[nodiscard]] bool isHandled(syntax::Expr const& expr, ArmValue const& value) const;

    /// @param body The body of the arm.
    /// @return Whether `?`, `exit`, a command, `break` or `continue` can leave it while the value is open.
    [[nodiscard]] bool canLeave(syntax::Expr const& body, ArmValue const& value) const;

  private:
    /// @return Whether an expression is a call that closes the value.
    [[nodiscard]] bool closes(syntax::Expr const& expr, ArmValue const& value) const;
    [[nodiscard]] bool closes(syntax::Stmt const& statement, ArmValue const& value) const;
    /// @return Whether an expression is a call of `exit`.
    [[nodiscard]] bool isExitCall(syntax::Expr const& expr) const;
    template <typename Part>
    [[nodiscard]] bool canPartLeave(Part const& part, ArmValue const& value) const;

    TypedFile const& _file;
    ExprTest _canHold;
    ExprTest _isClosing;
};

} // namespace endo::frontend
