// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <vector>

#include <codegen/CompiledModule.hpp>
#include <codegen/FunctionBuilder.hpp>
#include <codegen/Representation.hpp>
#include <typedtree/Tree.hpp>

namespace endo::codegen
{

class Lowering;

/// A value that waits in a local while control goes elsewhere. The local accepts null, so WebAssembly does
/// not demand that it is set on every way to where it is read.
class KeptValue
{
  public:
    /// @param code The function under construction, which has to outlive this object.
    /// @param representation How the value looks.
    KeptValue(FunctionBuilder& code, Representation const& representation);

    /// Takes the value from the stack.
    void set() const;
    /// Pushes the value.
    void push() const;

  private:
    FunctionBuilder& _code;
    Representation _representation;
    std::optional<Temporary> _local; ///< Holds the value; none if there is nothing to hold.
};

/// A place that `break`, `continue` or `exitWith` goes to.
struct JumpTarget
{
    uint32_t number = 0;        ///< Tells the targets of one function apart.
    std::size_t scopes = 0;     ///< How many scopes with cleanup are around it.
    std::function<void()> jump; ///< Writes the jump, at a place with no other scope around it.
};

/// What has to run when a body is left.
struct Cleanup
{
    /// Writes it. No jump leaves it.
    std::function<std::expected<void, CompileError>()> run;
    /// Pushes an `i32` that is 0 if there is nothing to clean up. Empty if there always is.
    std::function<void()> pushIsNeeded;
    /// Writes what happens instead if there is nothing to clean up. Can be empty.
    std::function<void()> otherwise = {};
    /// Writes what each way out does behind the cleanup, before it goes on. Gets the number of its target.
    /// Can be empty.
    std::function<void(uint32_t target)> behind = {};
};

/// How the body of one function is left before its end, and what runs then: see "Cleanup" in runtime.wat.
///
/// Every way out of a scope with cleanup leaves the scope's `try_table` first and says in a local where it
/// goes. Then the cleanup runs, which stands in the code once, and after it a dispatch on that local. So a
/// cleanup that fails is not caught by its own scope, but by the next one.
class Exits
{
  public:
    /// @param lowering The function under construction, which has to outlive this object.
    explicit Exits(Lowering& lowering) noexcept: _lowering { lowering } {}

    /// Makes a target that has the same scopes around it as the code being written.
    /// @param jump Writes the jump to it from there. If it can be in a loop that the target is not in, it
    /// goes
    ///             through Countdown::leave().
    /// @return The target.
    [[nodiscard]] JumpTarget target(std::function<void()> jump);

    /// Writes a jump, with the cleanup of all scopes it leaves.
    /// @param target Where to.
    void jumpTo(JumpTarget const& target);

    /// Writes a scope with cleanup.
    /// @param result How the value of the scope looks, which stands on the stack afterwards.
    /// @param body Writes the body, which leaves that value.
    /// @param cleanup What runs when the body is left.
    /// @return Nothing, or why it cannot be compiled.
    [[nodiscard]] std::expected<void, CompileError> withCleanup(
        Representation const& result,
        std::function<std::expected<void, CompileError>()> const& body,
        Cleanup const& cleanup);

    /// Writes the body of a `tryWith`, which `exitWith` can leave with a value.
    /// @param number The number of the `tryWith`.
    /// @param caught Holds the value then.
    /// @param handler Where to go then.
    /// @param body Writes the body.
    /// @return Nothing, or why it cannot be compiled.
    [[nodiscard]] std::expected<void, CompileError> duringTry(
        typedtree::TryId number,
        KeptValue const& caught,
        Label handler,
        std::function<std::expected<void, CompileError>()> const& body);

    /// @param number The number of a `tryWith`, whose body is being written; nothing for the function.
    /// @return The number of the target of an `exitWith` that goes there.
    [[nodiscard]] uint32_t targetOf(std::optional<typedtree::TryId> number) const;

    /// Leaves the body of a `tryWith` with the value on the stack.
    /// @param number The number of the `tryWith`, whose body is being written.
    void leaveTry(typedtree::TryId number);

    /// Leaves a function other than `main` with the value on the stack.
    /// @param representation How the value looks: like the function's result.
    void leaveFunction(Representation const& representation);

    /// Leaves `main`. The runtime module already knows what is to be printed after the cleanup, and the exit
    /// code.
    void leaveMain();

  private:
    /// A scope whose body is being written.
    struct Scope
    {
        Local pending; ///< Says how the body was left: Ended, or the position of an exit, from 1.
        Label left;    ///< Where every way out goes first.
        std::vector<JumpTarget> exits; ///< Where jumps in the body go.
    };

    /// The `tryWith` whose body is being written.
    struct Try
    {
        KeptValue const& caught; ///< Holds the value.
        JumpTarget handler;      ///< Its handler.
    };

    /// Writes the cleanup of a scope that was left, by one of @p exits or otherwise.
    [[nodiscard]] std::expected<void, CompileError> runCleanup(Cleanup const& cleanup,
                                                               Local pending,
                                                               Local exception,
                                                               std::vector<JumpTarget> const& exits);
    /// Pushes whether @p pending says that an exception left the body.
    void pushIsThrown(Local pending);

    Lowering& _lowering;
    uint32_t _targetCount = 0;              ///< How many targets there were so far.
    std::vector<Scope> _scopes;             ///< The scopes around the next instruction, outermost first.
    std::map<typedtree::TryId, Try> _tries; ///< By their numbers.
    std::optional<KeptValue>
        _functionResult; ///< What the function is left with, once it is left from within a scope.
};

} // namespace endo::codegen
