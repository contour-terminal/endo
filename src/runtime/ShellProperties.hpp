// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

namespace endo::runtime
{

/// A case without fields of a union: the only ones that a property can hold.
struct PropertyCase
{
    uint32_t number = 0; ///< Its number, from 0, in the order of declaration.
    bool operator==(PropertyCase const&) const = default;
};

/// The value of a property of the shell: a `bool`, an integer, a case of a union or a `str`.
using PropertyValue = std::variant<bool, int64_t, PropertyCase, std::string>;

/// What became of setting a property.
enum class PropertyChange : uint8_t
{
    Refused, ///< There is no such property of this type. The program ends as faulty.
    Made,    ///< It has the value. So it is too if the shell brings a number between its limits.
    /// As Made, and the session forgets all functions that programs have given to the shell: a preset of the
    /// prompt resets its other properties.
    MadeWithoutFunctions,
};

/// The properties of the shell, such as `Prompt.layout`, which programs read and set. Which there are and
/// what type each has, only the shell and the checker know; both go by the table of the catalogue.
///
/// Called on the thread of the session while a program runs. Must not throw or run anything in that session.
class ShellProperties
{
  public:
    ShellProperties() = default;
    ShellProperties(ShellProperties const&) = delete;
    ShellProperties(ShellProperties&&) = delete;
    ShellProperties& operator=(ShellProperties const&) = delete;
    ShellProperties& operator=(ShellProperties&&) = delete;
    virtual ~ShellProperties() = default;

    /// Sets a property.
    /// @param name Its name.
    /// @param value Its value, of the type that the checker gave it.
    /// @return What became of it.
    [[nodiscard]] virtual PropertyChange set(std::string_view name, PropertyValue const& value) noexcept = 0;

    /// @param name The name of a property.
    /// @return Its value; nothing if there is no such property.
    [[nodiscard]] virtual std::optional<PropertyValue> get(std::string_view name) noexcept = 0;

    /// @return The names of the properties that are put back when a directory config is left. One that
    ///         changes others stands in front of them. The names outlive this object.
    [[nodiscard]] virtual std::span<std::string_view const> names() const noexcept { return {}; }
};

} // namespace endo::runtime
