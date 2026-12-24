// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <span>
#include <vector>

#include <frontend/check/Endings.hpp>
#include <frontend/check/EndingsWalk.hpp>

/// @file EndingsGroup.hpp
/// Whether functions end that call each other in a circle. findEndings() needs it.

namespace endo::frontend
{

/// Finds the circles in which functions call each other.
/// @param edges The functions that each one calls.
/// @return A number for each function, which is the same for those in one circle.
[[nodiscard]] std::vector<std::size_t> circlesOf(std::vector<std::vector<std::size_t>> const& edges);

/// Decides whether the functions of a circle end.
///
/// They do if one parameter of each can be chosen such that no call makes it larger, and it gets smaller
/// somewhere on each way round. Of the many ways to choose, only a limited number is tried.
/// @param functions All functions; the calls name them by their numbers.
/// @param calls The calls between the functions of one circle, also those of a function to itself.
/// @return The same for all of them.
[[nodiscard]] Ending endingOfCircle(std::span<RecursiveFunction const> functions,
                                    std::span<RecursiveCall const* const> calls);

} // namespace endo::frontend
