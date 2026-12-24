// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <map>
#include <optional>
#include <string_view>

#include <frontend/catalogue/OwnedKinds.hpp>
#include <frontend/check/ClosedResults.hpp>
#include <frontend/check/HeldTypes.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/RuleParts.hpp>

namespace endo::frontend
{

/// Tells by the types which expressions have to do with values that somebody has to finish.
class OwnedValues
{
  public:
    /// @param input The file, which can have errors: what has no type holds nothing.
    explicit OwnedValues(RuleInput const& input);

    /// Notes a local with the type that it is defined with. Another one with the same number is forgotten:
    /// each function counts its locals anew.
    /// @param name The NamePattern that defines it.
    void define(syntax::Pattern const& name);

    [[nodiscard]] Target const* targetOf(syntax::NodeId node) const;
    [[nodiscard]] typedtree::LocalId const* localOf(syntax::NodeId node) const;
    /// @return Whether a name stands for a property that is read, which makes a new value each time.
    [[nodiscard]] bool isPropertyRead(Target const& target) const;
    /// @return What a function is, also one behind a dot; null if the expression is no name.
    [[nodiscard]] Target const* functionOf(syntax::Expr const& function) const;

    /// @return Whether an expression or pattern has a function as its value.
    [[nodiscard]] bool isFunction(syntax::NodeId node) const;
    /// @return Whether the value of an expression or pattern can have one in it that must be finished, and
    ///         that a pattern can take out. That does not hold for a function, but for a type variable.
    [[nodiscard]] bool canHold(syntax::NodeId node);
    /// @return The kind of the value of an expression or pattern; null if it must not be finished itself.
    [[nodiscard]] OwnedKind const* kindOf(syntax::NodeId node) const;
    /// @return The first kind that the value of an expression or pattern can hold.
    /// @param otherwise What to look at if the type of the first one is a variable.
    [[nodiscard]] OwnedKind const& kindIn(syntax::NodeId node, syntax::NodeId otherwise);

    /// @return Whether a function finishes what it is given.
    [[nodiscard]] bool isFinishing(syntax::Expr const& function) const;
    /// @return Whether the type that a named function is declared with says that it gives a value which must
    ///         be finished. What stands for a type variable was given to the function.
    [[nodiscard]] bool declaresNew(syntax::Expr const& function);
    /// @return Whether what a call gives can hold what the function is given, as `id x` does.
    [[nodiscard]] bool passesOn(syntax::Expr const& call);

  private:
    [[nodiscard]] std::optional<typedtree::TypeId> typeOf(syntax::NodeId node) const;

    Catalogue const& _catalogue;
    TypedFile const& _file;
    OwnedKinds const& _kinds;
    std::map<std::string_view, ModuleInterface const*> _modules; ///< All that the types can mention.
    HeldTypes _held;                                             ///< Finds values of one of the kinds.
    HeldTypes _heldOrOpen; ///< The same, or a value whose type is a variable.
    std::map<typedtree::LocalId, typedtree::TypeId> _defined; ///< The types of the locals so far.
};

} // namespace endo::frontend
