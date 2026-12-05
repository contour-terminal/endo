// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <platform/Process.hpp>

namespace endo::platform
{

/// Whether environment variable names compare case-sensitively (POSIX) or not (Windows).
enum class EnvNameCase : std::uint8_t
{
    Sensitive,
    Insensitive,
};

/// How this platform compares environment variable names: case-insensitively on Windows,
/// case-sensitively elsewhere.
#if defined(_WIN32)
inline constexpr auto NativeEnvNameCase = EnvNameCase::Insensitive;
#else
inline constexpr auto NativeEnvNameCase = EnvNameCase::Sensitive;
#endif

/// Compares two environment variable names.
/// @param a First name.
/// @param b Second name.
/// @param nameCase How names are compared.
/// @return Whether both name the same variable.
[[nodiscard]] bool environmentNamesEqual(std::string_view a,
                                         std::string_view b,
                                         EnvNameCase nameCase) noexcept;

/// A read-only view of an environment with an overlay applied on top.
///
/// A name bound by the overlay reads the overlay's value (its last binding, when @p nameCase lets
/// several bindings name it); every other name reads @p base. Used to
/// look a program up with the `PATH` (and `PATHEXT`) its child will actually see. Neither the base
/// environment nor the overlay is copied: both must outlive the view.
class OverlayEnvironment final: public core::Environment
{
  public:
    /// @param base Environment consulted for names the overlay does not bind.
    /// @param overlay Bindings taking precedence over @p base.
    /// @param nameCase How names are compared against the overlay.
    OverlayEnvironment(core::Environment const& base,
                       EnvironmentOverlay const& overlay,
                       EnvNameCase nameCase = NativeEnvNameCase) noexcept:
        _base { base }, _overlay { overlay }, _nameCase { nameCase }
    {
    }

    [[nodiscard]] std::optional<std::string> get(std::string_view name) const override;

  private:
    core::Environment const& _base;
    EnvironmentOverlay const& _overlay;
    EnvNameCase _nameCase;
};

/// Merges an environment overlay into a base environment.
///
/// Base entries whose name is overridden by the overlay are dropped; overlay entries are
/// appended in overlay order with their values verbatim, and of several overlay entries naming
/// the same variable under @p nameCase (`FOO` and `Foo` on Windows) only the last is kept. Base entries
/// starting with `=` (Windows per-drive working directories such as `=C:=C:\x`) are kept untouched. With
/// @ref EnvNameCase::Insensitive the result is sorted case-insensitively by name, as a
/// Windows environment block requires; otherwise the order is preserved.
///
/// @param base Entries of the form `NAME=value`.
/// @param overlay Name/value pairs overriding or extending @p base.
/// @param nameCase How names are compared.
/// @return The merged entries of the form `NAME=value`.
[[nodiscard]] std::vector<std::string> mergeEnvironment(std::span<std::string const> base,
                                                        EnvironmentOverlay const& overlay,
                                                        EnvNameCase nameCase);

} // namespace endo::platform
