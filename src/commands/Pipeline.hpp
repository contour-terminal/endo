// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file Pipeline.hpp
/// @brief Runs programs and built-in commands that are connected by pipes: `& git log | head > file`.
///
/// The rules are in the specification of the typed tree, under "Commands".

#include <core/platform/FileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/Types.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/tui/ClipboardWriter.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <commands/CommandError.hpp>
#include <commands/Context.hpp>
#include <commands/Patterns.hpp>
#include <commands/PipeSupport.hpp>
#include <platform/Process.hpp>
#include <platform/ProcessProvider.hpp>
#include <platform/ProgramSearch.hpp>
#include <platform/SystemInformation.hpp>

namespace endo::commands
{

class Jobs;
class PromptCommands;

/// What the text of an argument stands for.
enum class ArgumentKind : std::uint8_t
{
    Text,    ///< Exactly itself, also if it is empty.
    Pattern, ///< One argument for each file that matches, see expand().
    Data,    ///< Itself, from a value that the program computed, see WordOrigin::Data.
    Split,   ///< Itself, out of a list that was divided, see WordOrigin::Split.
};

/// An argument as it was written.
struct Argument
{
    std::string text;                       ///< UTF-8.
    ArgumentKind kind = ArgumentKind::Text; ///< What it stands for.
};

/// What a redirect does.
enum class RedirectKind : std::uint8_t
{
    Input,          ///< `< f`
    Output,         ///< `> f`
    AppendOutput,   ///< `>> f`
    Errors,         ///< `2> f`
    AppendErrors,   ///< `2>> f`
    ErrorsToOutput, ///< `2>&1`: to where the output goes at this point.
    OutputToErrors, ///< `>&2`: to where the errors go at this point.
};

/// @param kind A kind of redirect.
/// @return Whether it opens a file.
[[nodiscard]] constexpr bool opensFile(RedirectKind kind) noexcept
{
    return kind != RedirectKind::ErrorsToOutput && kind != RedirectKind::OutputToErrors;
}

/// A redirect of a stage.
struct Redirect
{
    RedirectKind kind = RedirectKind::Output; ///< What it does.
    std::string target;                       ///< The file; used only if opensFile().
};

/// Who runs a stage.
enum class StageKind : std::uint8_t
{
    Program, ///< An external program, in a process of its own.
    Builtin, ///< A command of commandTable(), in a thread.
};

/// One part of a pipeline.
struct Stage
{
    StageKind kind = StageKind::Program; ///< Who runs it.
    std::string name;                    ///< The name or path of the program, or the name of the command.
    std::vector<Argument> arguments;     ///< Without the name.
    std::vector<Redirect> redirects;     ///< They apply in this order, on top of the pipes.
};

/// What becomes of the output of the last stage.
enum class OutputMode : std::uint8_t
{
    Print,   ///< It goes to the standard output.
    Capture, ///< It is the result.
};

/// Whether anybody waits for a pipeline.
enum class Placement : std::uint8_t
{
    Foreground, ///< run() returns once it has ended.
    Background, ///< `&`: run() returns once it has started. Needs Services::jobs. Not for
                ///< OutputMode::Capture.
};

/// Stages that run at the same time, each of which reads what the one before it writes.
struct Pipeline
{
    platform::EnvironmentOverlay variables;      ///< For the programs only.
    std::optional<std::string> input;            ///< What the first stage reads, if not the standard input.
    std::vector<Stage> stages;                   ///< At least one.
    OutputMode mode = OutputMode::Print;         ///< What becomes of the output.
    Placement placement = Placement::Foreground; ///< Whether run() waits for it.
    std::string text; ///< As the user wrote it, for `jobs`. If empty, it is made from the stages.
};

/// The standard streams of endo.
struct StandardHandles
{
    core::platform::NativeHandle input = core::platform::InvalidHandle;  ///< What the first stage reads.
    core::platform::NativeHandle output = core::platform::InvalidHandle; ///< What the last stage writes to.
    core::platform::NativeHandle errors = core::platform::InvalidHandle; ///< Where all stages write errors.
};

/// What Ctrl-C asks for, or whoever else ends a pipeline.
enum class Interrupt : std::uint8_t
{
    None,    ///< It was not pressed.
    Noted,   ///< It was pressed.
    Abandon, ///< It was pressed again during cleanup: return at once.
    /// Nobody waits for the pipeline any longer: end all stages, programs by force if need be, and return
    /// Stopped once they have ended.
    End,
};

/// In which process group a pipeline that is no job starts its programs.
enum class ProgramGroup : std::uint8_t
{
    Shared, ///< In that of endo. A terminal sends Ctrl-C to both.
    /// Each in one of its own, so that Interrupt::End also reaches what the program has started. Ctrl-C does
    /// not get there, so `takeInterrupt` should answer a press with Interrupt::End.
    Own,
};

/// What running a pipeline needs. Everything it refers to is used by several threads at once.
struct Services
{
    core::platform::FileSystem& files;                  ///< All files, but not those of redirects.
    core::platform::WorkingDirectory& workingDirectory; ///< What `cd` changes.
    core::platform::ProcessEnvironment& environment;    ///< What programs inherit. Only `cd` changes it.
    /// Starts programs and opens files for them. Must live as long as the process, since threads that wait
    /// for the system can use it after run() has returned. They use nothing else of this.
    platform::ProcessManager& processes;
    platform::ProcessProvider const& processList;             ///< All processes of the system.
    platform::SystemInformation const& system;                ///< Names, the user, the time.
    core::tui::SyntaxHighlighterRegistry const& highlighters; ///< Languages to highlight.
    /// Makes what copies to the clipboard. Each command gets its own, since it cannot be shared.
    std::function<core::tui::ClipboardWriter()> makeClipboard;
    PathStyle patternStyle = NativePathStyle; ///< How patterns are written.
    TerminalProperties terminal = {};  ///< The terminal. Its functions are never called at the same time.
    std::filesystem::path endoProgram; ///< Runs `.endo` and WebAssembly files.
    StandardHandles standard;          ///< The streams of endo.
    platform::ProgramRules programRules = platform::nativeProgramRules(); ///< How programs are found.
    ClosedPipeRule closedPipeRule = nativeClosedPipeRule();               ///< When a stage has not failed.
    std::size_t captureLimit = 0x7FFF'FFFF;                               ///< The most bytes to capture.

    /// Starts a thread, or throws std::system_error as std::thread does.
    std::function<std::thread(std::function<void()> run)> startThread = [](std::function<void()> run) {
        return std::thread { std::move(run) };
    };

    /// Whether Ctrl-C was pressed since the last question. Must not be empty.
    ///
    /// During cleanup, the caller prints a warning for the first press and answers None, so that the pipeline
    /// goes on: `& rm -r tmp` in a cleanup has to do its work. For the second press it answers Abandon.
    std::function<Interrupt()> takeInterrupt;

    /// Called by run() before it returns, if a built-in command could not write because nobody reads the
    /// standard output any more. That is no failure of the command. Empty if it does not matter.
    std::function<void()> readerIsGone;

    /// Notes a Ctrl-C that endo did not see, so that the next takeInterrupt() answers as for any other. While
    /// a job owns the terminal, the key only reaches the job. If empty, such a press counts as
    /// Interrupt::Noted.
    std::function<void()> noteInterrupt;

    /// Gets the name of a program that does not exist, and says what stands behind `'name' was not found`.
    /// Empty if there is never more to say.
    std::function<std::string(std::string_view name)> explainMissing;

    /// Gets a folder that `cd` did not find, as it was written, and says what stands behind the message, as
    /// @ref explainMissing.
    std::function<std::string(std::string_view folder)> explainMissingFolder;

    /// Job control, or null where there is none: in scripts, files and `endo -c`. With it, printed pipelines
    /// that contain a program become jobs, see Jobs.
    Jobs* jobs = nullptr;

    /// What `jobs` shows where there is no job control: a function that draws the prompt can count jobs, but
    /// not touch them. Not used if there are @ref jobs.
    Jobs const* listedJobs = nullptr;

    /// What `history`, `source` and others ask for. Null where there is no prompt, or where nothing may
    /// change it. Then `unset` is refused as well.
    PromptCommands* promptCommands = nullptr;

    /// Tells the terminal a variable, for `set-user-var` in programs that have no @ref promptCommands: a
    /// script can do this, but nothing else to the shell. Empty where nothing may do it.
    std::function<void(std::string_view name, std::string_view value)> setUserVariable;

    ProgramGroup programGroup = ProgramGroup::Shared; ///< Where programs start that are no jobs.
};

/// Ctrl-C was pressed again during cleanup.
struct Abandoned
{
    /// All are equal.
    [[nodiscard]] bool operator==(Abandoned const&) const = default;
};

/// More was captured than a text can hold, or than the memory allows. All stages were ended.
struct TooLarge
{
    /// All are equal.
    [[nodiscard]] bool operator==(TooLarge const&) const = default;
};

/// How a pipeline ended: with the captured output, which is empty for OutputMode::Print, or otherwise.
using PipelineResult = std::variant<std::string, CommandError, Stopped, Abandoned, TooLarge>;

/// Runs a pipeline and waits for all of its stages.
///
/// If it is a job, see Services::jobs, it can also be stopped. The error then has the code 148 on every
/// system, although the number of `SIGTSTP` differs. A job in the background gives an
/// empty text, or the error of the last stage that did not start; the others run on.
///
/// A command of the prompt, see PromptCommands.hpp, is done here before anything starts, so it can only come
/// first. What it prints is what the next stage reads.
///
/// The process has to have called ignoreClosedPipes() before. What the caller has buffered for the standard
/// output has to be written before. If a pattern matches
/// nothing, a program is not found, or a file of a redirect cannot be opened, nothing starts.
/// @param pipeline What to run.
/// @param services What it needs.
/// @return How it ended. All texts are UTF-8. If stages failed, the error is that of the last one in the
/// order
///         of the pipeline.
[[nodiscard]] PipelineResult run(Pipeline const& pipeline, Services& services);

} // namespace endo::commands
