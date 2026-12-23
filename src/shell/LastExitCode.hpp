// SPDX-License-Identifier: Apache-2.0
#pragma once

namespace endo
{

/// The exit code of the last command, `$?`. Knows whether anything has set it since it was last asked to
/// watch, since a command can end with the same code as the one before it.
class LastExitCode
{
  public:
    /// Sets the code, as every command does.
    /// @param code The exit code.
    LastExitCode& operator=(int code) noexcept
    {
        _code = code;
        _isNew = true;
        return *this;
    }

    /// @return The code.
    operator int() const noexcept { return _code; }

    /// Starts to watch for a new code. The old one stays until then.
    void watch() noexcept { _isNew = false; }

    /// @return Whether a code was set since watch(), be it the same as before.
    [[nodiscard]] bool isNew() const noexcept { return _isNew; }

  private:
    int _code = -1; ///< No command has run yet.
    bool _isNew = false;
};

} // namespace endo
