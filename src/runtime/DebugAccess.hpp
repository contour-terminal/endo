// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <isoline/api/Extern.hpp>
#include <isoline/api/Store.hpp>

namespace endo::runtime
{

/// What a debugger needs of the runtime module to look at values. Valid as long as its session.
struct DebugAccess
{
    isoline::api::Function kind;   ///< Its `debugged_kind`.
    isoline::api::Function text;   ///< Its `debugged_text`.
    isoline::api::Function fields; ///< Its `debugged_fields`.
    /// Its `countdown` to the next question for Ctrl-C. Whoever calls one of the functions has to put it out
    /// of reach meanwhile: the answer is meant for the program.
    isoline::api::Global countdown;
};

} // namespace endo::runtime
