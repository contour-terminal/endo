// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>

/// @file InterruptKey.hpp
/// Ctrl-C while the terminal is in the mode of the prompt, where keys are only read.

namespace endo::interactive
{

/// As long as it exists, Ctrl-C is a signal although the prompt has the terminal. All other keys stay what
/// they are, also those that were typed and not read yet.
class InterruptKey
{
  public:
    InterruptKey();
    InterruptKey(InterruptKey const&) = delete;
    InterruptKey(InterruptKey&&) = delete;
    InterruptKey& operator=(InterruptKey const&) = delete;
    InterruptKey& operator=(InterruptKey&&) = delete;
    ~InterruptKey();

  private:
    struct Mode;

    std::unique_ptr<Mode> _before; ///< The mode to go back to; null if there is no terminal.
};

} // namespace endo::interactive
