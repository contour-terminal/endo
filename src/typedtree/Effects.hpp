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
    Process, ///< Starts programs or sends them signals. They can do anything except reach the data of this
             ///< program, so it implies all others but `State`, `Gc` and `Threads`.
    Env,     ///< Environment variables, the working directory, the user, the computer and its processes.
    Clock,   ///< Asks for the time, or waits.
    Random,  ///< Random numbers, also in the name of a new file.
    State,   ///< Data that other parts of a program or the shell can change.
    Diverge, ///< May never finish.
    Gc,      ///< Builds a value that can reach itself, so that a collector has to free it.
    Threads, ///< Runs code on several threads at once.
};

/// Several effects.
using EffectSet = EnumSet<Effect>;

/// An effect, its name and what it implies.
struct EffectInfo
{
    Effect effect {};      ///< The effect.
    std::string_view name; ///< What `uses` calls it.
    EffectSet implies;     ///< Other effects that it can have as well, so that they need not be written.
};

/// All effects, in the order in which they are written.
inline constexpr auto EffectInfos = std::to_array<EffectInfo>({
    { .effect = Effect::Console, .name = "console", .implies = {} },
    { .effect = Effect::FsRead, .name = "fs.read", .implies = {} },
    { .effect = Effect::FsWrite, .name = "fs.write", .implies = {} },
    { .effect = Effect::Net, .name = "net", .implies = {} },
    { .effect = Effect::Process,
      .name = "process",
      .implies = { Effect::Console,
                   Effect::FsRead,
                   Effect::FsWrite,
                   Effect::Net,
                   Effect::Env,
                   Effect::Clock,
                   Effect::Random,
                   Effect::Diverge } },
    { .effect = Effect::Env, .name = "env", .implies = {} },
    { .effect = Effect::Clock, .name = "clock", .implies = {} },
    { .effect = Effect::Random, .name = "random", .implies = {} },
    { .effect = Effect::State, .name = "state", .implies = {} },
    { .effect = Effect::Diverge, .name = "diverge", .implies = {} },
    { .effect = Effect::Gc, .name = "gc", .implies = {} },
    { .effect = Effect::Threads, .name = "threads", .implies = {} },
});

/// @param name The name of an effect, such as `fs.read`.
/// @return The effect, or nothing if there is none of that name. `none` is no effect.
[[nodiscard]] std::optional<Effect> effectNamed(std::string_view name) noexcept;

/// @param effects Some effects.
/// @return These and those that they imply.
[[nodiscard]] EffectSet withImplied(EffectSet effects) noexcept;

/// @param effects Some effects.
/// @return The fewest that imply the same, such as `Process` for `Process` and `Net`.
[[nodiscard]] EffectSet shortest(EffectSet effects) noexcept;

/// @param effects Some effects.
/// @return Their names as they stand behind `uses`: `console, fs.read`, or `none`.
[[nodiscard]] std::string toString(EffectSet effects);

} // namespace endo::typedtree
