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
#include <frontend/check/OwnedValues.hpp>
#include <frontend/check/Ownership.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/check/ValueSources.hpp>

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

    void found(syntax::Stmt const& statement, syntax::Let const& let);
    void found(syntax::Stmt const& statement, syntax::For const& loop);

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
        First, ///< One of a `match` that can get any value: no arm in front of it takes one for sure.
        Later, ///< Another one. The arms in front of it may have taken all that must be finished.
        Try,   ///< One of a `try`. It gets only what went wrong.
    };

    /// What is known about the values in a pattern that must be finished.
    struct ArmValues
    {
        bool isTry = false;                  ///< Whether it is an arm of a `try`.
        std::vector<FinishedValue> finishes; ///< Each new value once.

        /// A name whose value is new in one alternative and belongs to something in another.
        struct Mixed
        {
            syntax::Pattern const* name = nullptr;
            std::string owner;
        };

        std::optional<Mixed> mixed; ///< The first such name.
        /// For each name whose its value is, see ValueSources.
        std::map<typedtree::LocalId, Origin> origins;

        /// A new value that must be finished, as one alternative takes it.
        struct Value
        {
            syntax::Pattern const* pattern = nullptr;
            syntax::Expr const* subject = nullptr;  ///< What the pattern takes apart.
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

        std::vector<Open> kept;    ///< The names of values that belong to something else.
        std::vector<Open> unsure;  ///< The names of values of which nobody knows whose they are.
        std::vector<Open> unnamed; ///< Each `_`, and each name for something that only holds such values.

        /// The name of something around the current part of the pattern.
        struct Holder
        {
            typedtree::LocalId local {};
            std::optional<std::string> part; ///< The part of it that the current one belongs to, if known.
            bool isInside = false;           ///< Whether the current part is not all of it.
        };

        std::vector<Holder> around; ///< Those of the current part.

        /// A name for something that can have code in it.
        struct Code
        {
            typedtree::LocalId local {};
            syntax::Expr const* subject = nullptr; ///< What it is a part of.
        };

        /// Such code can use each value of the same subject.
        std::vector<Code> code;
    };

    // {{{ Ownership.cpp: the walk, and what is new

    void visitExpr(syntax::Expr const& expr);
    /// Finds out what each round of a loop over a new list finishes.
    void finishRounds(syntax::For const& loop);
    /// @param subject What the patterns take apart; for a `try`, its body.
    void visitArms(std::span<syntax::Arm const> arms, syntax::Expr const& subject, ArmsOf whole);

    /// @return Whether each value that must be finished and that a `match` gets is one that a pattern takes,
    ///         as far as one can tell by the pattern alone.
    [[nodiscard]] bool takesValue(syntax::Pattern const& pattern);
    /// Warns of the elements that a comprehension takes from a new list and does not give on.
    void warnOfElements(syntax::Comprehension const& list);

    // }}}
    // {{{ OwnershipArms.cpp: what an arm finishes

    /// Finds out what an arm finishes, and reports what is wrong with that. A value that it only gives on is
    /// not finished; if that is possible, but not sure, it is an error.
    /// @param inGuards What its guard, and those of the arms in front of it, may have done with the values.
    [[nodiscard]] ArmEnd endOf(syntax::Arm const& arm,
                               syntax::Expr const& subject,
                               ArmPlace place,
                               Stays inGuards);
    /// Notes a name of a pattern if what it stands for can have code in it.
    void addCode(syntax::Pattern const& name, syntax::Expr const& subject, ArmValues& found);
    /// Adds the values in a pattern that must be finished.
    /// @param subject What the pattern takes apart.
    void addValues(syntax::Pattern const& pattern, syntax::Expr const& subject, ArmValues& found);
    /// Does so for a part of a pattern.
    /// @param name The number or field of the part; nothing if it has none.
    void addPart(syntax::Pattern const& pattern,
                 syntax::Expr const& subject,
                 std::optional<std::string> const& name,
                 ArmValues& found);
    /// Does so for the names of one value.
    void addNamed(syntax::Pattern const& pattern,
                  syntax::Expr const& subject,
                  OwnedKind const& kind,
                  ArmValues& found);
    /// @return The names of a value of a pattern, as its arm can use it.
    [[nodiscard]] ClosedNames namesOf(ArmValues const& found, ArmValues::Value const& value);
    /// What the body of an arm does with a value.
    enum class Outcome : uint8_t
    {
        Finished, ///< It has to be finished at the end.
        GivenOn,
        NotSure, ///< The body may give it on, but nobody knows whether and how often.
    };

    /// @param values The names of the value in each alternative, with the other ones that the body gives it.
    /// @param code The names of what can have code in it that uses the value.
    /// @param kept How often the body gives it on, see ValueSources::keptIn().
    /// @param kind Its kind.
    [[nodiscard]] Outcome outcomeOf(syntax::Expr const& body,
                                    std::span<ClosedNames const> values,
                                    std::span<typedtree::LocalId const> code,
                                    Kept kept,
                                    OwnedKind const& kind);
    /// @param values See outcomeOf().
    /// @return Whether the body of an arm finishes a value on each path.
    [[nodiscard]] bool isFinishedIn(syntax::Expr const& body, std::span<ClosedNames const> values) const;
    /// @return Whether the body of an arm gives a value only to functions that are arguments themselves, and
    ///         nothing says that these give it back.
    [[nodiscard]] bool isLentOnly(syntax::Expr const& body, ArmValues::Value const& value);
    /// @return How often the body of an arm gives a value on.
    [[nodiscard]] Kept keptIn(syntax::Expr const& body, ArmValues::Value const& value);
    /// Reports something about the body of an arm, once.
    void reportArm(syntax::Expr const& body, SourceRange range, std::string message, std::string hint);
    /// Reports the first place where an arm gives out what it finishes, if there is one.
    /// @param canLeave Whether a path that gives the value on can be left early.
    void reportFinished(syntax::Expr const& body,
                        std::span<ClosedResult const> results,
                        bool canLeave,
                        OwnedKind const& kind);
    // }}}
    // {{{ OwnershipWarnings.cpp: values that nothing finishes

    /// Warns of the values of a list that a loop takes and nothing finishes.
    /// @param origin Whose they are.
    void warnOfLoop(syntax::For const& loop, Origin const& origin);
    /// @return Whether an arm or a round of a loop finishes a value itself, or gives it out.
    [[nodiscard]] bool isTakenCareOf(syntax::Expr const& body, ClosedNames const& fromPattern);
    /// Warns of what an arm takes and nothing finishes.
    void warnOfArm(syntax::Arm const& arm, ArmValues const& found, ArmPlace place);
    /// Warns of a value that an arm names and that nobody finishes, as far as is known.
    /// @param isNew Whether it is new for sure, so that nothing else has it.
    void warnOfUnknown(
        syntax::NodeId node, SourceRange range, std::string_view name, OwnedKind const& kind, bool isNew);
    /// @return Whether a name can only be used for other parts than the one with a value.
    [[nodiscard]] bool usesOnlyOtherParts(syntax::Expr const& body,
                                          typedtree::LocalId holder,
                                          std::string_view part) const;
    /// Warns of a new value that is only given to a function, or read from.
    void warnOfUnfinished(syntax::Expr const& expr);
    /// Warns once for each place.
    void warn(syntax::NodeId node, SourceRange range, std::string message, std::string hint);

    // }}}

    TypedFile const& _file;
    Reports& _reports;
    OwnedValues _values;
    ValueSources _sources;
    ValueTests _tests;
    Ownership _result;
    std::set<syntax::NodeId> _warned;    ///< The places with a warning.
    std::set<syntax::NodeId> _wrongArms; ///< The bodies of arms with an error. One is enough for each.
};

} // namespace endo::frontend
