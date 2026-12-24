// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/check/Unifier.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// Collects the errors of the type inference and words those that several places have in common.
class TypeErrors
{
  public:
    /// @param unifier Has the types.
    /// @param misread The places whose errors do not count, see ResolvedFile::misread; must outlive this
    ///                object.
    TypeErrors(Unifier const& unifier, std::span<SourceRange const> misread):
        _unifier { unifier }, _misread { misread }
    {
    }

    /// Reports an error.
    /// @param range The place.
    /// @param message What is wrong.
    /// @param hint What to write instead; empty if there is no suggestion.
    void report(SourceRange range, std::string message, std::string hint = {});

    /// Adds to the hint of the last error.
    /// @param more What to add; a `;` comes in front of it if there is a hint already.
    void addToHint(std::string_view more);

    /// Reports that an expression has the wrong type.
    /// @param expr The expression.
    /// @param expected The type that is needed.
    /// @param actual Its type.
    /// @param error Why they cannot be equal.
    void mismatch(syntax::Expr const& expr, TermId expected, TermId actual, UnifyError const& error);

    /// Reports that a type cannot be what is needed.
    /// @param range The place.
    /// @param expected The type that is needed.
    /// @param actual The type that is there.
    /// @param error Why they cannot be equal.
    void mismatch(SourceRange range, TermId expected, TermId actual, UnifyError const& error);

    /// Reports that the operands of an operator have different types.
    /// @param expr The operator with its operands.
    /// @param left The type of the left operand.
    /// @param right The type of the right operand.
    void differentSides(syntax::Expr const& expr, TermId left, TermId right);

    /// Reports that a type is too large, see Unifier::isTooLarge().
    /// @param range The place of what has the type.
    void tooLarge(SourceRange range);

    /// @return The number of errors so far.
    [[nodiscard]] std::size_t count() const noexcept { return _entries.size(); }

    /// Hands over the errors in the order of their places.
    void moveTo(Diagnostics& diagnostics) &&;

  private:
    /// An error.
    struct Entry
    {
        SourceRange range;
        std::string message;
        std::string hint;
    };

    void mismatch(
        SourceRange range, syntax::Expr const* expr, TermId expected, TermId actual, UnifyError const& error);
    [[nodiscard]] std::string hintFor(syntax::Expr const* expr, TermId expected, TermId actual) const;

    Unifier const& _unifier;
    std::span<SourceRange const> _misread;
    std::vector<Entry> _entries;
};

/// @return The expression that gives the value: what is in the parentheses, or the last line of a block.
[[nodiscard]] syntax::Expr const& valueOf(syntax::Expr const& expr);

/// @return How an expression is written if it is a name, a number without a sign or `()`; `…` for all others.
[[nodiscard]] std::string shortCode(syntax::Expr const& expr);

/// @return How a whole number is written as one with a fraction, such as `1.0`; empty if the expression is
/// none.
[[nodiscard]] std::string asFraction(syntax::Expr const& expr);

} // namespace endo::frontend
