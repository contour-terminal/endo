// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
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
    /// @return Whether there is such a property of this type. If not, the program ends as faulty.
    [[nodiscard]] virtual bool set(std::string_view name, PropertyValue const& value) noexcept = 0;

    /// @param name The name of a property.
    /// @return Its value; nothing if there is no such property.
    [[nodiscard]] virtual std::optional<PropertyValue> get(std::string_view name) noexcept = 0;
};

} // namespace endo::runtime
