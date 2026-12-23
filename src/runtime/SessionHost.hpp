// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <runtime/Host.hpp>

namespace endo::runtime
{

/// The host as the programs of a session see it: the one that the session was created with. While a function
/// is called that the session keeps, nothing gets out: its output is dropped and its errors are collected.
class SessionHost final: public Host
{
  public:
    /// Where the texts of a program go.
    enum class Mode : uint8_t
    {
        Connected, ///< To the host.
        Detached,  ///< Nowhere, and errors are collected.
    };

    /// @param host The host; must outlive this object.
    explicit SessionHost(Host& host);

    [[nodiscard]] platform::WriteResult write(Stream stream, std::string_view text) noexcept override;
    [[nodiscard]] platform::WriteResult flush() noexcept override;

    [[nodiscard]] CtrlC takeInterrupt() noexcept override { return _host->takeInterrupt(); }

    /// @return Where texts go at present.
    [[nodiscard]] Mode mode() const noexcept { return _mode; }

    /// Changes where texts go.
    /// @param mode Where to. Detached starts with no errors.
    void setMode(Mode mode) noexcept;

    /// @return The errors since the last time that the mode became Detached, as valid UTF-8.
    [[nodiscard]] std::string errors() const;

  private:
    Host* _host; ///< Never null.
    Mode _mode = Mode::Connected;
    std::string _errors; ///< Has room for all it may hold from the start, so that write() cannot fail.
};

} // namespace endo::runtime
