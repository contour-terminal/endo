// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/Types.hpp>

#include <atomic>
#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#include <commands/Pipeline.hpp>
#include <platform/Pipe.hpp>
#include <platform/Process.hpp>

namespace endo::commands
{

/// How many bytes of the errors are collected of something that nobody watches. The rest is dropped.
inline constexpr auto CollectedErrorsLimit = std::size_t { 4096 };

/// Appends as much of a text to collected errors as there is room for.
/// @param errors At most CollectedErrorsLimit bytes.
/// @param text What to append.
void appendErrors(std::string& errors, std::string_view text);

/// The standard streams for a command that nobody watches: input and output are the null device, and a thread
/// collects the errors.
class DetachedStreams
{
  public:
    /// @param processes Opens the null device; must outlive this object.
    /// @return The streams, or why the system does not provide them, for people.
    [[nodiscard]] static std::expected<std::unique_ptr<DetachedStreams>, std::string> open(
        platform::ProcessManager& processes);

    DetachedStreams(DetachedStreams const&) = delete;
    DetachedStreams(DetachedStreams&&) = delete;
    DetachedStreams& operator=(DetachedStreams const&) = delete;
    DetachedStreams& operator=(DetachedStreams&&) = delete;
    ~DetachedStreams();

    /// @return The handles, valid until finish().
    [[nodiscard]] StandardHandles handles() const noexcept;

    /// To be called once the command has ended. Does not wait for processes that it left behind.
    /// @return The first bytes of what was written as errors.
    [[nodiscard]] std::string finish();

  private:
    DetachedStreams(platform::ProcessManager& processes,
                    core::platform::NativeHandle nullDevice,
                    std::unique_ptr<platform::Pipe> pipe) noexcept;

    void collect();

    platform::ProcessManager* _processes; ///< Never null.
    core::platform::NativeHandle _nullDevice;
    std::unique_ptr<platform::Pipe> _pipe; ///< For the errors.
    std::string _errors;                   ///< Belongs to the thread while that runs.
    std::atomic<bool> _hasEnded = false;   ///< Whether the command has ended.
    std::thread _collector;
};

} // namespace endo::commands
