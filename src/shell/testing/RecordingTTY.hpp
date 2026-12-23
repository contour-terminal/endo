// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/Error.hpp>
#include <shell/TTY.hpp>

#include <core/platform/Types.hpp>

#include <chrono>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace endo::testing
{

/// A TTY that records everything written to stdout.
class RecordingTTY final: public TTY
{
  public:
    explicit RecordingTTY(bool terminal): _terminal { terminal } {}

    [[nodiscard]] core::platform::NativeHandle inputFd() const noexcept override
    {
        return core::platform::InvalidHandle;
    }

    [[nodiscard]] core::platform::NativeHandle outputFd() const noexcept override
    {
        return core::platform::InvalidHandle;
    }

    [[nodiscard]] core::platform::NativeHandle errorFd() const noexcept override
    {
        return core::platform::InvalidHandle;
    }

    [[nodiscard]] bool isTerminal() const noexcept override { return _terminal; }

    [[nodiscard]] std::expected<TerminalSize, ShellError> getSize() const override { return TerminalSize {}; }

    void setRawMode() override {}

    void restoreMode() override {}

    void setEchoEnabled(bool /*enabled*/) override {}

    [[nodiscard]] std::optional<char> readCharWithTimeout(std::chrono::milliseconds /*timeout*/) override
    {
        return std::nullopt;
    }

    void writeToStdout(std::string_view str) const override { _output += str; }

    void writeToStderr(std::string_view /*str*/) const override {}

    [[nodiscard]] bool isStderrTerminal() const noexcept override { return _terminal; }

    void writeToStdin(std::string_view /*str*/) const override {}

    [[nodiscard]] std::string const& output() const noexcept { return _output; }

    void clear() { _output.clear(); }

  private:
    bool _terminal;
    mutable std::string _output;
};

} // namespace endo::testing
