// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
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
             ///< program, so it implies all others but `State`, `Gc`, `Threads` and
             ///< `Shared`.
    Env,     ///< Environment variables, the working directory, the user, the computer and its processes.
    Clock,   ///< Asks for the time, or waits.
    Random,  ///< Random numbers, also in the name of a new file.
    State,   ///< Data that other parts of a program or the shell can change.
    Diverge, ///< May never finish.
    Gc,      ///< Builds a value that can reach itself, so that a collector has to free it.
    Threads, ///< Runs code on several threads at once.
    Shared,  ///< Uses what several threads change together: a `Lock`.
};

/// Several effects. With Effect::Shared, the set also knows the lowest level of the locks that are taken:
/// whoever holds a lock may only take one with a higher level, so that no circle of threads waits for each
/// other.
class EffectSet
{
  public:
    /// The highest level of a lock, and the lowest is 0.
    static constexpr auto HighestLevel = uint32_t { 0xFFFF'FFFE };

    constexpr EffectSet() = default;

    /// @param effects What is in the set. Effect::Shared alone takes no lock.
    constexpr EffectSet(std::initializer_list<Effect> effects): _effects { effects } {}

    /// @param lowest The level of a lock.
    /// @return The effect of taking locks with this level or a higher one.
    [[nodiscard]] static constexpr EffectSet locksFrom(uint32_t lowest) noexcept
    {
        auto set = EffectSet { Effect::Shared };
        set._lowest = lowest;
        return set;
    }

    /// @return The lowest level of a lock that is taken; nothing if none is.
    [[nodiscard]] constexpr std::optional<uint32_t> lowestLock() const noexcept
    {
        return _lowest == NoLock ? std::nullopt : std::optional { _lowest };
    }

    /// @return Whether an effect is in the set.
    [[nodiscard]] constexpr bool contains(Effect effect) const noexcept { return _effects.contains(effect); }

    /// @return Whether nothing is in the set.
    [[nodiscard]] constexpr bool empty() const noexcept { return _effects.empty(); }

    /// @return Whether another set allows everything that is in this one.
    [[nodiscard]] constexpr bool isSubsetOf(EffectSet other) const noexcept
    {
        return _effects.isSubsetOf(other._effects) && other._lowest <= _lowest;
    }

    /// @return What is in at least one of two sets.
    [[nodiscard]] constexpr EffectSet operator|(EffectSet other) const noexcept
    {
        return { _effects | other._effects, std::min(_lowest, other._lowest) };
    }

    /// @return What is in this set and what the other one does not allow.
    [[nodiscard]] constexpr EffectSet operator-(EffectSet other) const noexcept
    {
        auto const rest = _effects - other._effects;
        if (other._lowest <= _lowest)
            return { rest, rest.contains(Effect::Shared) ? _lowest : NoLock };
        return { rest | EnumSet<Effect> { Effect::Shared }, _lowest };
    }

    /// @return The set without an effect; without Effect::Shared, it takes no locks of any level.
    [[nodiscard]] constexpr EffectSet without(Effect effect) const noexcept
    {
        return { _effects - EnumSet<Effect> { effect }, effect == Effect::Shared ? NoLock : _lowest };
    }

    /// @return Nothing but one effect of the set, with the level of its locks; empty if the set does not have
    /// it.
    [[nodiscard]] constexpr EffectSet only(Effect effect) const noexcept
    {
        if (!contains(effect))
            return {};
        return { EnumSet<Effect> { effect }, effect == Effect::Shared ? _lowest : NoLock };
    }

    constexpr bool operator==(EffectSet const&) const = default;

  private:
    static constexpr auto NoLock = HighestLevel + 1;

    constexpr EffectSet(EnumSet<Effect> effects, uint32_t lowest): _effects { effects }, _lowest { lowest } {}

    EnumSet<Effect> _effects;
    uint32_t _lowest = NoLock; ///< NoLock without Effect::Shared.
};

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
    { .effect = Effect::Shared, .name = "shared", .implies = {} },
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
