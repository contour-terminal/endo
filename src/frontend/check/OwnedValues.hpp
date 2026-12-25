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

/// @return Whether the values of a type are code that can run later: a function, `lazy` or `seq`.
[[nodiscard]] bool isCode(typedtree::Type const& type);

/// Tells by the types which expressions have to do with values that somebody has to finish.
///
/// A type can be too large to look through. Then all that asks what a value holds says yes, except for the
/// questions about what is known.
class OwnedValues
{
  public:
    /// @param input The file, which can have errors: what has no type holds nothing.
    explicit OwnedValues(RuleInput const& input);

    [[nodiscard]] Catalogue const& catalogue() const noexcept { return _catalogue; }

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

    /// @return The same, but only if the type is not too large to look through. An error needs this answer.
    [[nodiscard]] bool isKnownToHold(syntax::NodeId node);

    /// @return Whether one that must be finished can come out of the value of an expression or pattern in any
    ///         way, also by calling a function in it. That holds for all of which canHold() does.
    [[nodiscard]] bool canGive(syntax::NodeId node);

    /// @param type A type of the file.
    /// @return Whether a value of it can have one in it that must be finished; see canHold().
    [[nodiscard]] bool holds(typedtree::TypeId type) { return _heldOrOpen.canHold(type); }

    /// @param type A type of the file.
    /// @return Whether such a value can come out of a value of it; see canGive().
    [[nodiscard]] bool gives(typedtree::TypeId type) { return _givenOrOpen.canHold(type); }

    /// @return Whether the value of an expression can have code in it that runs later. A type variable does
    ///         not count.
    [[nodiscard]] bool holdsCode(syntax::NodeId node);
    /// @return The same, but a type variable counts.
    [[nodiscard]] bool canHoldCode(syntax::NodeId node);
    /// @return Whether the value of an expression can have one in it that must be finished. A type variable
    /// does
    ///         not count.
    [[nodiscard]] bool holdsKind(syntax::NodeId node);
    /// @return The same, but only if the type is not too large to look through.
    [[nodiscard]] bool isKnownToHoldKind(syntax::NodeId node);
    /// @return Whether a field is the only one of a record that can hold such a value.
    [[nodiscard]] bool isOnlyField(syntax::NodeId record, std::string_view field);
    /// @return The kind of the value of an expression or pattern; null if it must not be finished itself.
    [[nodiscard]] OwnedKind const* kindOf(syntax::NodeId node) const;
    /// @return The first kind that the value of an expression or pattern can hold.
    /// @param otherwise What to look at if the type of the first one is a variable.
    [[nodiscard]] OwnedKind const& kindIn(syntax::NodeId node, syntax::NodeId otherwise);

    /// @return Whether a function finishes what it is given.
    [[nodiscard]] bool isFinishing(syntax::Expr const& function) const;
    /// @return What another module says about a name; null if it says nothing.
    [[nodiscard]] ModuleValue const* valueOf(ImportRef const& import) const;

  private:
    [[nodiscard]] std::optional<typedtree::TypeId> typeOf(syntax::NodeId node) const;

    Catalogue const& _catalogue;
    TypedFile const& _file;
    /// Those of the catalogue. What a program declares with `closed by` follows the stricter rules of
    /// Lending.cpp.
    OwnedKinds const& _kinds;
    std::map<std::string_view, ModuleInterface const*> _modules; ///< All that the types can mention.
    HeldTypes _held;                                             ///< Finds values of one of the kinds.
    HeldTypes _code;                                             ///< Finds functions, `lazy` and `seq`.
    HeldTypes _codeOrOpen;  ///< The same, or a value whose type is a variable.
    HeldTypes _heldOrOpen;  ///< Finds values of one of the kinds, or whose type is a variable.
    HeldTypes _givenOrOpen; ///< The same, also those that a function gives.
};

} // namespace endo::frontend
