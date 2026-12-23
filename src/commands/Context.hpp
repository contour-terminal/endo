// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>
#include <core/platform/FileSystem.hpp>
#include <core/platform/Types.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/tui/ClipboardWriter.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>

#include <commands/Reader.hpp>
#include <platform/Process.hpp>
#include <platform/ProcessProvider.hpp>
#include <platform/Streams.hpp>
#include <platform/SystemInformation.hpp>

namespace endo::commands
{

/// What a command may know about the terminal. All sizes are 0 if they are not known.
struct TerminalProperties
{
    int columns = 0;              ///< Width in cells.
    int rows = 0;                 ///< Height in cells.
    int widthInPixels = 0;        ///< Width in pixels.
    int heightInPixels = 0;       ///< Height in pixels.
    bool inputIsTerminal = false; ///< Whether a user can answer questions.
    bool hyperlinks = false;      ///< Whether output for the terminal may contain links (OSC 8).
    std::function<bool()> sixel;  ///< Whether it shows Sixel pictures. May ask the terminal; empty means no.
};

/// What today's shell has to know about the programs a command deals with.
struct ShellHooks
{
    /// Gives the process group of the job with this number, or nothing if there is no such job.
    std::function<std::optional<core::platform::ProcessId>(int job)> jobGroup;
    /// Called when a program that the command started has ended, with the exit code the command makes of it.
    std::function<void(platform::WaitResult const& result, int exitCode)> childEnded;
};

/// How long Context::write() waits for a slow reader.
enum class WriteWait : std::uint8_t
{
    UntilWritten, ///< For ever.
    UntilStopped, ///< Until the command has to end. Asks `stop` for each block.
};

/// What a command works with. One per running command; what it refers to may be shared between threads.
struct Context
{
    core::platform::FileSystem& files;                  ///< All files.
    core::platform::WorkingDirectory& workingDirectory; ///< What `cd` changes.
    core::Environment const& environment;               ///< The environment variables.
    platform::EnvironmentOverlay const& variables;      ///< `& { A = "1" }`; only `timeout` hands them on.
    platform::ProcessManager& processes;                ///< Starts programs and sends signals.
    platform::ProcessProvider const& processList;       ///< All processes of the system.
    platform::SystemInformation const& system;          ///< Names, the user, the time.
    core::tui::SyntaxHighlighterRegistry const& highlighters; ///< Languages to highlight.
    /// Copies to the clipboard. The only one that must not be shared: it remembers what the terminal
    /// answered.
    core::tui::ClipboardWriter& clipboard;
    core::platform::NativeHandle input = core::platform::InvalidHandle;  ///< Standard input.
    core::platform::NativeHandle output = core::platform::InvalidHandle; ///< Standard output.
    core::platform::NativeHandle errors = core::platform::InvalidHandle; ///< Standard error.
    TerminalProperties terminal = {};                                    ///< The terminal.
    std::function<bool()> const& stop; ///< Whether the command has to end soon.
    ShellHooks const* shell = nullptr; ///< Only today's shell sets them.

    /// What the last write() ended with, for whoever runs the command: writing to a pipe that nobody reads
    /// any more is no failure, a full disk is one.
    platform::WriteResult written = platform::WriteResult::Complete;
    WriteWait writeWait = WriteWait::UntilWritten;   ///< How long to wait for a slow reader.
    bool wasWriteStopped = false;                    ///< Whether a write ended because of `stop`.
    std::optional<LineReader> reader = std::nullopt; ///< Made by lines().

    /// Writes to the standard output.
    /// @param text The bytes to write.
    /// @return False once that is no longer possible, mostly because nobody reads any more. The command then
    /// ends.
    [[nodiscard]] bool write(std::string_view text);

    /// Writes a message and a line break to the standard error.
    /// @param message The message without the line break.
    void error(std::string_view message) const;

    /// @return The standard input. It is read block by block and wakes up for `stop`.
    [[nodiscard]] LineReader& lines();
};

} // namespace endo::commands
