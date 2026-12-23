// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>

#include <codegen/FunctionBuilder.hpp>

namespace endo::codegen
{

class ModuleContext;

/// The countdown to the next question for Ctrl-C, as the body of one function uses it: see "Asking for
/// Ctrl-C" in runtime.wat.
///
/// It is a global of the runtime module. While a loop runs it is cached in a local, one for all loops of the
/// function, and everything outside this function needs it in the global. This object knows whether the code
/// being written is in a loop, and so whether there is anything to do. Therefore:
///
/// - Everything that calls goes through call().
/// - Everything that leaves the function, or a loop for a place that is in no loop, goes through leave(). A
///   `break` or `continue` does not have to: it stays in the outermost loop or goes to its end.
/// - A handler of a `try_table`, if it is in a loop, starts with load(): it can have caught an exception of a
///   function that was called. Every function writes the countdown back before it throws.
///
/// None of them writes anything outside a loop, so nobody has to ask whether there is one.
class Countdown
{
  public:
    /// Both arguments have to outlive this object.
    /// @param module The module under construction.
    /// @param code The function under construction.
    Countdown(ModuleContext& module, FunctionBuilder& code) noexcept: _module { module }, _code { code } {}

    /// Counts an iteration or the entry of a function, and asks for Ctrl-C if it is time to.
    void count();

    /// Writes a loop, and what belongs to it, with the countdown in the local. Within another loop it is
    /// there already.
    /// @param body Writes the loop. Unless it goes through leave(), control has to leave it at its end.
    /// @return What @p body returned.
    template <FallibleBody Body>
    [[nodiscard]] detail::Outcome<Body> duringLoop(Body const& body)
    {
        if (_place == Place::Local)
            return body();
        load(Place::Local);
        auto outcome = body();
        writeBack();
        _place = Place::Global;
        return outcome;
    }

    /// Writes a call that returns.
    /// @param emitCall Writes the instruction; its operands may already be on the stack.
    template <PlainBody Emit>
    void call(Emit const& emitCall)
    {
        writeBack();
        emitCall();
        load();
    }

    /// Writes what does not come back: a `throw`, a tail call, a `return` or a branch out of all loops.
    /// @param emitExit Writes the instruction; its operands may already be on the stack.
    template <PlainBody Emit>
    void leave(Emit const& emitExit)
    {
        writeBack();
        emitExit();
    }

    /// Fetches the countdown at the start of a handler, where it may have changed.
    void load() { load(_place); }

  private:
    /// Where the countdown is.
    enum class Place : uint8_t
    {
        Global, ///< In the global only.
        Local,  ///< In the local; the global is out of date.
    };

    /// Copies the global to the local if @p place is Local, which holds from then on.
    void load(Place place);
    /// Copies the local to the global if the countdown is in the local.
    void writeBack();

    ModuleContext& _module;
    FunctionBuilder& _code;
    std::optional<Local> _local;  ///< The local, once there was a loop.
    Place _place = Place::Global; ///< Where it is at the instruction written next.
};

} // namespace endo::codegen
