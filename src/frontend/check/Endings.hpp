// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/Syntax.hpp>

/// @file Endings.hpp
/// What is known about whether the functions and loops of a file end.

namespace endo::frontend
{

/// Whether something that repeats ends.
enum class Ending : uint8_t
{
    Shown,         ///< It ends.
    WaitsForProof, ///< It has a measure, found or written, that only a proof can confirm.
    NotShown,      ///< Nothing says that it ends: it has the effect `diverge`.
};

/// The same with the place that decides it.
struct EndingOf
{
    Ending ending {};  ///< Whether it ends.
    SourceRange range; ///< The call that decides, or the `while`.
    /// With NotShown: what a `decreases` could name, as in `b` for `gcd b (a % b)`; else empty.
    std::string measure;
};

/// What repeats in a file.
struct Endings
{
    std::unordered_map<syntax::NodeId, EndingOf>
        functions; ///< Each function that calls itself, also through others, at its NamePattern.
    std::unordered_map<syntax::NodeId, EndingOf> loops; ///< Each `while`, at its statement.
};

} // namespace endo::frontend
