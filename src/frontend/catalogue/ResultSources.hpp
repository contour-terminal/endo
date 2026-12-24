// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <vector>

/// Where the values come from that a function gives and that somebody has to finish, such as open files.
namespace endo::frontend
{

/// How often a value that a function is given, or that a name stands for, is in a result.
enum class Kept : uint8_t
{
    Nothing,    ///< There is no such value, as in the pattern `[]`. Says nothing about the others.
    Never,      ///< It is not in it.
    Once,       ///< Exactly once, however the function runs.
    Partly,     ///< Once or not at all; which of them shows in the paths through the code.
    ByFunction, ///< As often as another function that is passed along gives it on, as with `map`.
    Unsure,     ///< Nobody knows: it can be left out, or be there several times.
};

/// Where the values in the result of a function come from. Without anything known, nobody can be sure.
struct ResultSources
{
    bool hasNew = false;  ///< Whether it can hold a value that is new, so that nothing else has it.
    bool isUnsure = true; ///< Whether it can hold a value of which nobody knows whose it is.
    std::string owner;    ///< A name outside of the function whose value it can hold; empty if there is none.
    std::vector<Kept> parameters; ///< How each argument gets into it. Of a function, its results count.

    bool operator==(ResultSources const&) const = default;
};

} // namespace endo::frontend
