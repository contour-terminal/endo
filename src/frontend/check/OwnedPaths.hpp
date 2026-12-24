// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include <frontend/check/ClosedResults.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// Goes along each path through the body of an arm, and finds out what becomes of one value there.
///
/// On a path, the value is open or finished, and what an expression gives has it or does not. A set of paths
/// has few members, so each expression is looked at once or twice, however many paths there are.
class OwnedPaths
{
  public:
    /// @param file The file of the body; must outlive this object, like all others.
    /// @param names The names of the value, see withOtherNames().
    /// @param tests What is known about the types.
    OwnedPaths(TypedFile const& file, ClosedNames const& names, ValueTests const& tests):
        _file { file }, _names { names }, _tests { tests }
    {
    }

    /// Follows the paths through the body. Called once, before the questions.
    void follow(syntax::Expr const& body);

    /// @return Whether each path that gets to the end gives the value on or finishes it.
    [[nodiscard]] bool isHandled() const noexcept { return (_end & OpenWithout) == 0; }

    /// @return Whether `?`, `exit`, a command, `break` or `continue` can leave the body while the value is
    ///         open.
    [[nodiscard]] bool canLeave() const noexcept { return _canLeave; }

    /// @return Whether a path gives the value on that has finished it.
    [[nodiscard]] bool canBeFinished() const noexcept { return (_end & FinishedWith) != 0; }

    /// @param name An expression that gives the value.
    /// @return Whether a path gets to it that has finished the value.
    [[nodiscard]] bool canBeFinishedAt(syntax::NodeId name) const { return _finishedAt.contains(name); }

    /// @return The expressions that give the value on once more; each has the value in it.
    [[nodiscard]] std::span<syntax::Expr const* const> again() const noexcept { return _again; }

  private:
    /// A set of paths, by the state of the value and whether an expression gives it.
    using Paths = uint8_t;
    static constexpr auto OpenWithout = Paths { 0b0001 };
    static constexpr auto OpenWith = Paths { 0b0010 };
    static constexpr auto FinishedWithout = Paths { 0b0100 };
    static constexpr auto FinishedWith = Paths { 0b1000 };
    static constexpr auto Open = Paths { OpenWithout | OpenWith };
    static constexpr auto With = Paths { OpenWith | FinishedWith };

    /// What several expressions, one after the other, give together.
    enum class Together : uint8_t
    {
        Nothing, ///< Something else.
        OneOf,   ///< Maybe one of them, as a function does that passes on what it is given.
        All,     ///< Something that has all of them in it.
    };

    /// @return The same paths, each without the value.
    [[nodiscard]] static constexpr Paths without(Paths paths)
    {
        return static_cast<Paths>((paths & ~With) | ((paths & With) >> 1));
    }

    /// @return The same paths, on each of which the value is finished.
    [[nodiscard]] static constexpr Paths finished(Paths paths)
    {
        return static_cast<Paths>((paths & ~Open) | ((paths & Open) << 2));
    }

    /// @param before Paths, all without the value.
    /// @return Those that get to the end of an expression.
    [[nodiscard]] Paths through(syntax::Expr const& expr, Paths before);
    [[nodiscard]] Paths through(syntax::Stmt const& statement, Paths before);
    /// @param before One of OpenWithout and FinishedWithout.
    [[nodiscard]] Paths find(syntax::Expr const& expr, Paths before);
    [[nodiscard]] Paths throughAll(std::span<syntax::Expr const* const> parts,
                                   Paths before,
                                   Together together);
    [[nodiscard]] Paths throughName(syntax::Expr const& name, Paths before);
    [[nodiscard]] Paths throughCall(syntax::Expr const& call, syntax::Expr const& callee, Paths before);
    [[nodiscard]] Paths throughArms(std::span<syntax::Arm const> arms, Paths before);
    [[nodiscard]] Paths throughBlock(std::span<syntax::StmtPtr const> statements,
                                     syntax::Expr const* last,
                                     Paths before);
    [[nodiscard]] Paths throughLet(syntax::Let const& let, Paths before);
    /// @param loop Tells loops apart.
    /// @param head What runs in front of each round, or null.
    [[nodiscard]] Paths throughLoop(void const* loop,
                                    syntax::Expr const* head,
                                    std::span<syntax::Expr const* const> body,
                                    Paths before);
    /// Notes that these paths end in a failure, which the `try` around them takes, if there is one.
    void fail(Paths paths);

    /// Notes that these paths leave the body.
    void leave(Paths paths) { _canLeave = _canLeave || (paths & Open) != 0; }

    /// @return Whether a function that is called or passed on finishes the value itself, without being given
    /// it.
    [[nodiscard]] bool finishesInside(syntax::Expr const& function) const;
    template <typename Part>
    [[nodiscard]] bool isFinishedIn(Part const& part) const;
    [[nodiscard]] bool isExitCall(syntax::Expr const& callee) const;

    TypedFile const& _file;
    ClosedNames const& _names;
    ValueTests const& _tests;
    Paths _end = 0; ///< The paths that get to the end of the body.
    bool _canLeave = false;
    std::map<std::pair<syntax::NodeId, Paths>, Paths> _known; ///< The answers of find().
    std::set<syntax::NodeId> _finishedAt;                     ///< See canBeFinishedAt().
    std::vector<syntax::Expr const*> _again;
    std::set<typedtree::LocalId> _finishers; ///< The local functions that finish the value.
    std::vector<void const*> _loops;         ///< The loops around the current place in the body.
    std::map<void const*, Paths> _broken;    ///< The paths that a `break` or `continue` takes, by the loop.
    std::vector<void const*> _tries;         ///< The bodies of `try … with` around it.
    std::map<void const*, Paths> _failed;    ///< The paths that fail, by the `try`.
};

} // namespace endo::frontend
