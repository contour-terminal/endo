// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>
#include <core/platform/FileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/Types.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/tui/ClipboardWriter.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>

#include <cstdint>
#include <filesystem>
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

/// What a command and the owner of the jobs have to tell each other.
struct ShellHooks
{
    /// Gives the process group of the job with this number, or nothing if there is no such job.
    std::function<std::optional<core::platform::ProcessId>(int job)> jobGroup;
    /// Called when a program that the command started has ended, with the exit code the command makes of it.
    std::function<void(platform::WaitResult const& result, int exitCode)> childEnded;
};

/// In which process group a command starts programs.
enum class ChildGroup : std::uint8_t
{
    Own,    ///< In a new one, so the command has to pass on Ctrl-C. Its options can say otherwise.
    Shared, ///< In the one of the command. For a command that is part of a job: keys and signals reach both.
    AlwaysOwn, ///< As Own, whatever the options say: the command may have to end all that the program starts.
};

/// What a command works with. One per running command; what it refers to may be shared between threads.
struct Context
{
    core::platform::FileSystem& files;                  ///< All files.
    core::platform::WorkingDirectory& workingDirectory; ///< What `cd` changes.
    core::Environment const& environment;               ///< The environment variables.
    platform::EnvironmentOverlay const& variables;      ///< `& { A = "1" }`; only `timeout` hands them on.
    platform::ProcessManager& processes;                ///< Starts programs and sends signals.
    std::filesystem::path const& endoProgram;           ///< Runs WebAssembly files.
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
    /// Whether the command has to end soon. For a command that runs a program (`spawnsChild`) it says yes
    /// only once for each Ctrl-C, since every press is passed on to the program.
    std::function<bool()> const& stop;
    /// Whether a command that runs a program has to end that by force if need be, and then itself. Empty
    /// means never. Unlike @ref stop, it goes on saying yes.
    std::function<bool()> mustEnd;
    ShellHooks const* shell = nullptr; ///< Set where there are jobs.
    /// The variables of the process, the same as @ref environment. Only `cd` sets some, and it fails without
    /// them.
    core::platform::ProcessEnvironment* variablesToChange = nullptr;

    /// See Services::explainMissingFolder; empty or null if there is never more to say.
    std::function<std::string(std::string_view folder)> const* explainMissingFolder = nullptr;

    ChildGroup childGroup = ChildGroup::Own; ///< Where `timeout` starts its program.

    /// What the last write() ended with, for whoever runs the command: writing to a pipe that nobody reads
    /// any more is no failure, a full disk is one.
    platform::WriteResult written = platform::WriteResult::Complete;

    /// What went wrong when error() wrote for the first time that it did; Complete if all went well.
    platform::WriteResult writtenErrors = platform::WriteResult::Complete;
    std::optional<LineReader> reader = std::nullopt; ///< Made by lines().

    /// Writes to the standard output.
    /// @param text The bytes to write.
    /// @return False once that is no longer possible, mostly because nobody reads any more. The command then
    /// ends.
    [[nodiscard]] bool write(std::string_view text);

    bool wroteError = false; ///< Whether error() was called.

    /// Writes a message and a line break to the standard error.
    /// @param message The message without the line break.
    void error(std::string_view message);

    /// @return The standard input. It is read block by block and wakes up for `stop`.
    [[nodiscard]] LineReader& lines();
};

} // namespace endo::commands
