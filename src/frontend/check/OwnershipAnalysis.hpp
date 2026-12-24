// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <frontend/check/ClosedResults.hpp>
#include <frontend/check/HeldTypes.hpp>
#include <frontend/check/Ownership.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>

/// The work behind findOwnership().
namespace endo::frontend
{

/// Goes through a file once. An expression is looked at behind its parts, since an arm in one of them can
/// give a value on, which is new for what is around it.
class OwnershipAnalysis: public RuleWalk
{
  public:
    OwnershipAnalysis(RuleInput const& input, Reports& reports);

    [[nodiscard]] Ownership run() &&;

    // {{{ Ownership.cpp: the walk, called by RuleWalk

    template <typename Whole>
    void visit(Whole const& whole)
    {
        // A condition does not run, and nothing in it has a type.
        if (!around().empty() && around().back() == Surrounding::Condition)
            return;
        if constexpr (std::is_same_v<Whole, syntax::Expr>)
            visitExpr(whole);
        else
            this->RuleWalk::visit(whole);
    }

    /// Forgets what is known about another local with the same number, which each function counts anew.
    void found(syntax::Pattern const& name, syntax::NamePattern const& node);
    void found(syntax::Stmt const& statement, syntax::Let const& let);

    // }}}

  private:
    /// What has arms.
    enum class ArmsOf : uint8_t
    {
        Match,
        Try,
    };

    /// Which arm it is, as far as it matters for what nothing finishes.
    enum class ArmPlace : uint8_t
    {
        First, ///< The first one of a `match`. It can get any value.
        Later, ///< Another one. The arms in front of it may have taken all that must be finished.
        Try,   ///< One of a `try`. It gets only what went wrong.
    };

    /// What is known about the values in a pattern that must be finished.
    struct ArmValues
    {
        std::vector<FinishedValue> finishes; ///< Each new value once.

        /// A name whose value is new in one alternative and belongs to something in another.
        struct Mixed
        {
            syntax::Pattern const* name = nullptr;
            syntax::Expr const* owner = nullptr;
        };

        std::optional<Mixed> mixed; ///< The first such name.
        /// For each name what its value belongs to; null if it is new. See ownerOf().
        std::map<typedtree::LocalId, syntax::Expr const*> owners;

        /// A new value that must be finished, as one alternative takes it.
        struct Value
        {
            std::vector<typedtree::LocalId> locals; ///< Its names.
            ClosedNames names;                      ///< Also those of what holds it, as r in `(Ok h) as r`.
        };

        std::vector<Value> values;

        /// A part of the pattern that takes a value which nothing finishes, if there is one.
        struct Open
        {
            syntax::Pattern const* pattern = nullptr;
            syntax::Expr const* subject = nullptr; ///< What it takes apart.
            ClosedNames names;                     ///< See Value::names.
        };

        std::vector<Open> kept;    ///< The names of values that belong to something else, as far as is known.
        std::vector<Open> unnamed; ///< Each `_`, and each name for something that only holds such values.
        std::vector<typedtree::LocalId> around; ///< The names of what is around the current part.
    };

    // {{{ Ownership.cpp: the walk, and what is new

    void visitExpr(syntax::Expr const& expr);
    /// @param subject What the patterns take apart; for a `try`, its body.
    void visitArms(std::span<syntax::Arm const> arms, syntax::Expr const& subject, ArmsOf whole);

    [[nodiscard]] Target const* targetOf(syntax::NodeId node) const;
    [[nodiscard]] typedtree::LocalId const* localOf(syntax::NodeId node) const;
    /// @return Whether a name stands for a property that is read, which makes a new value each time.
    [[nodiscard]] bool isPropertyRead(Target const& target) const;
    /// @return Whether an expression or pattern has a function as its value.
    [[nodiscard]] bool isFunction(syntax::NodeId node) const;
    /// @return Whether the value of an expression or pattern can have one in it that must be finished, and
    ///         that a pattern can take out. That does not hold for a function, but for a type variable.
    [[nodiscard]] bool canHold(syntax::NodeId node);
    [[nodiscard]] ExprTest holdTest();
    /// @return The kind of the value of an expression or pattern; null if it must not be finished itself.
    [[nodiscard]] OwnedKind const* kindOf(syntax::NodeId node) const;
    /// @return The first kind that the value of an expression or pattern can hold.
    [[nodiscard]] OwnedKind const& kindIn(syntax::NodeId node, syntax::NodeId otherwise);

    /// @return The name, or the field or element of one, that the value of an expression or a part of it
    ///         belongs to, and that outlives the arms of a `match` on it; null if the value is new.
    [[nodiscard]] syntax::Expr const* ownerOf(syntax::Expr const& expr);
    /// @param kept An expression that names a value, or a field or element of one.
    /// @return The name in it that has the value; `_` is one too.
    [[nodiscard]] syntax::Expr const& rootOf(syntax::Expr const& kept) const;
    [[nodiscard]] std::string_view rootName(syntax::Expr const& kept) const;
    /// @return Whether a function can give a value that must be finished and that was not given to it.
    [[nodiscard]] bool makesNew(syntax::Expr const& function);
    /// @return Whether the value of an expression can have one in it that must be finished and that is new.
    [[nodiscard]] bool canBeNew(syntax::Expr const& expr);
    /// @return Whether a function finishes what it is given.
    [[nodiscard]] bool isFinishing(syntax::Expr const& function) const;

    // }}}
    // {{{ OwnershipArms.cpp: what an arm finishes

    /// Finds out what an arm finishes, and reports what is wrong with that. A value that it only gives on is
    /// not finished; if that is possible, but not sure, it is an error.
    [[nodiscard]] ArmEnd endOf(syntax::Arm const& arm, syntax::Expr const& subject, ArmPlace place);
    /// Adds the values in a pattern that must be finished.
    void addValues(syntax::Pattern const& pattern, syntax::Expr const& subject, ArmValues& found);
    void addNamed(syntax::Pattern const& pattern,
                  syntax::Expr const& subject,
                  OwnedKind const& kind,
                  ArmValues& found);
    /// @return A value of a pattern, as its arm can use it.
    [[nodiscard]] ArmValue armValueOf(ArmValues const& found, ArmValues::Value const& value);
    /// Reports the first place where an arm gives out what it finishes.
    /// @param names The names of the value.
    /// @param canLeave Whether a path that gives the value on can be left early.
    /// @return Whether there is one.
    bool reportFinished(syntax::Expr const& body,
                        ClosedNames const& names,
                        bool canLeave,
                        OwnedKind const& kind);

    // }}}
    // {{{ OwnershipWarnings.cpp: values that nothing finishes

    /// @return Whether an arm finishes a value itself, or gives it out.
    [[nodiscard]] bool isTakenCareOf(syntax::Expr const& body, ClosedNames const& names);
    /// Warns of what an arm takes and nothing finishes.
    void warnOfArm(syntax::Arm const& arm, ArmValues const& found, ArmPlace place);
    /// Warns of a new value that is only given to a function, or read from.
    void warnOfUnfinished(syntax::Expr const& expr);
    /// Warns once for each place.
    void warn(syntax::NodeId node, SourceRange range, std::string message, std::string hint);

    // }}}

    RuleInput const& _input;
    TypedFile const& _file;
    OwnedKinds const& _kinds;
    Reports& _reports;
    std::map<std::string_view, ModuleInterface const*> _modules; ///< All that the types can mention.
    HeldTypes _held;                                             ///< Finds values of one of the kinds.
    HeldTypes _heldOrOpen; ///< The same, or a value whose type is a variable.
    Ownership _result;
    std::map<typedtree::LocalId, typedtree::TypeId> _declared; ///< The types of the locals so far.
    std::set<typedtree::LocalId> _givenOn;     ///< Those whose value an arm gave on. It is still new.
    std::set<typedtree::LocalId> _newElements; ///< See ownerOf(): the elements that nothing else has.
    std::set<syntax::NodeId> _warned;
};

} // namespace endo::frontend
