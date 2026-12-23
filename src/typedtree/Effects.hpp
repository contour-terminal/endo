// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <typedtree/EnumSet.hpp>

/// @file Effects.hpp
/// What a function can do besides giving a result.

namespace endo::typedtree
{

/// An effect that `uses` can name.
enum class Effect : uint8_t
{
    Console, ///< Input and output on the terminal, and the clipboard.
    FsRead,  ///< Reads files or directories. A path may start at the working directory; that alone is no
             ///< `Env`.
    FsWrite, ///< Changes files or directories.
    Net,     ///< Uses the network.
    Process, ///< Starts programs or sends them signals. They can do anything, so it implies all others.
    Env,     ///< Environment variables, the working directory, the user, the computer and its processes.
    Clock,   ///< Asks for the time, or waits.
    Random,  ///< Random numbers, also in the name of a new file.
    State,   ///< Data that other parts of a program or the shell can change.
    Diverge, ///< May never finish.
};

/// Several effects.
using EffectSet = EnumSet<Effect>;

/// An effect and its name.
struct EffectInfo
{
    Effect effect {};      ///< The effect.
    std::string_view name; ///< What `uses` calls it.
};

/// All effects, in the order in which they are written.
inline constexpr auto EffectInfos = std::to_array<EffectInfo>({
    { .effect = Effect::Console, .name = "console" },
    { .effect = Effect::FsRead, .name = "fs.read" },
    { .effect = Effect::FsWrite, .name = "fs.write" },
    { .effect = Effect::Net, .name = "net" },
    { .effect = Effect::Process, .name = "process" },
    { .effect = Effect::Env, .name = "env" },
    { .effect = Effect::Clock, .name = "clock" },
    { .effect = Effect::Random, .name = "random" },
    { .effect = Effect::State, .name = "state" },
    { .effect = Effect::Diverge, .name = "diverge" },
});

/// @param name The name of an effect, such as `fs.read`.
/// @return The effect, or nothing if there is none of that name. `none` is no effect.
[[nodiscard]] std::optional<Effect> effectNamed(std::string_view name) noexcept;

/// @param effects Some effects.
/// @return These and those that they imply: all, if `Process` is among them.
[[nodiscard]] EffectSet withImplied(EffectSet effects) noexcept;

/// @param effects Some effects.
/// @return The fewest that imply the same: only `Process`, if it is among them.
[[nodiscard]] EffectSet shortest(EffectSet effects) noexcept;

/// @param effects Some effects.
/// @return Their names as they stand behind `uses`: `console, fs.read`, or `none`.
[[nodiscard]] std::string toString(EffectSet effects);

} // namespace endo::typedtree
