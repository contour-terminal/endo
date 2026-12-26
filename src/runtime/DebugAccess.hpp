// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>

#include <isoline/api/Extern.hpp>
#include <isoline/api/Store.hpp>

namespace endo::runtime
{

/// What a debugger needs of the runtime module to look at values. Valid as long as its session.
struct HeapFunctions
{
    isoline::api::Function keep;    ///< Its `keep`.
    isoline::api::Function release; ///< Its `release`.
};

/// What a debugger needs of the session. Must not outlive it.
struct DebugAccess
{
    isoline::api::Function kind;   ///< Its `debugged_kind`.
    isoline::api::Function text;   ///< Its `debugged_text`.
    isoline::api::Function fields; ///< Its `debugged_fields`.
    /// Its `countdown` to the next question for Ctrl-C. Whoever calls one of the functions has to put it out
    /// of reach meanwhile: the answer is meant for the program.
    isoline::api::Global countdown;
    /// Its `ask_everywhere`: an `i32`, 0 at first. Once it is 1, a program that was compiled with
    /// codegen::InterruptChecks::Everywhere asks for Ctrl-C before it does anything else.
    isoline::api::Global askEverywhere;
    /// Its `begin_look` and `end_look`, which surround a call of code of Endo that has no effects.
    isoline::api::Function beginLook;
    isoline::api::Function endLook;
    /// Copies bytes out of the memory with counted values. Says whether it has all of them.
    std::function<bool(uint32_t address, std::span<std::byte> into)> readMemory;
    /// Finds the functions that give a counted value another user, or take one; see heap.wat. Each gets its
    /// address. Nothing only if there is no memory for them.
    std::function<std::optional<HeapFunctions>()> heap;
};

} // namespace endo::runtime
