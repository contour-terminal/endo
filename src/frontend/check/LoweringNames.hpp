// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <string_view>

namespace endo::frontend
{

/// Every function of the library that the lowering calls although the program does not name it. A program
/// cannot replace them, and the library must have them all.
inline constexpr auto CalledFunctions = std::to_array<std::string_view>({
    "Command.data",
    "Command.dataWords",
    "Command.endLine",
    "Command.home",
    "Command.quote",
    "Env.set",
    "Prompt.expand",
    "Prompt.get",
    "Prompt.set",
    "Prompt.setFunction",
    "Prompt.show",
    "Size.fromBytes",
    "TimeSpan.fromMilliseconds",
    "append",
    "charRange",
    "concat",
    "flatten",
    "print",
    "range",
    "rangeStep",
    "reverse",
    "toText",
});

/// The name of one of CalledFunctions. Any other name does not compile.
class CalledFunction
{
  public:
    /// Not explicit, so that a call can simply have the name.
    consteval CalledFunction(char const* name): _name { name }
    {
        if (!std::ranges::contains(CalledFunctions, _name))
            throw "this function is not in CalledFunctions";
    }

    [[nodiscard]] constexpr std::string_view name() const noexcept { return _name; }

  private:
    std::string_view _name;
};

} // namespace endo::frontend
