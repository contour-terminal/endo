// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <frontend/syntax/PromptLine.hpp>
#include <typedtree/Types.hpp>

namespace endo::frontend
{

/// A part of a typed line that becomes the tree of a session.
struct SessionPart
{
    std::string session;          ///< The name of the tree, such as "session:17".
    syntax::PartRole role {};     ///< What the part is.
    syntax::Deciding deciding {}; ///< Whether its success decides about the next part.
};

/// What a bare value does at the prompt, by the form of its type.
enum class BareForm : uint8_t
{
    Unit,     ///< Nothing is shown.
    Result,   ///< An `Error` ends the part as a failure, and any `Ok` but `Ok ()` is shown.
    Truth,    ///< It decides about the next part, or is shown.
    Function, ///< An error: it needs an argument.
    Other,    ///< It is shown, and cannot decide.
};

/// @param type The type of a bare value.
/// @return Its form.
[[nodiscard]] BareForm bareFormOf(typedtree::Type const& type);

} // namespace endo::frontend
