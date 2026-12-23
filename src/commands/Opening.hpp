// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/PlatformError.hpp>
#include <core/platform/Types.hpp>

#include <expected>
#include <filesystem>
#include <functional>
#include <optional>

#include <platform/Process.hpp>

namespace endo::commands
{

/// Opens a file that may be a named pipe, for which the system waits until somebody opens its other end.
///
/// A thread does that. If the wait is stopped, it stays behind until the system lets it go. Then it closes
/// what it got and ends. All it uses is its own, except the ProcessManager, which it has already called by
/// then.
/// @param processes Opens the file. Must live as long as the process.
/// @param path The file.
/// @param flags As for ProcessManager::openFile().
/// @param stop Whether to give up. Asked again and again while it takes long.
/// @return The handle or why there is none, or nothing if it was stopped.
[[nodiscard]] std::optional<std::expected<core::platform::NativeHandle, core::platform::PlatformError>>
openUnlessStopped(platform::ProcessManager& processes,
                  std::filesystem::path const& path,
                  int flags,
                  std::function<bool()> const& stop);

} // namespace endo::commands
