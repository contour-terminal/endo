// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <codegen/Compiler.hpp>
#include <commands/Pipeline.hpp>
#include <frontend/prompt/PromptTypes.hpp>
#include <typedtree/Tree.hpp>

/// @file Engine.hpp
/// Runs the trees of a prompt on Isoline, in one session. The shell knows nothing of src/codegen and
/// src/runtime but this.

namespace core::tui
{
class KeyBindings;
}

namespace endo::runtime
{
class Host;
class ShellProperties;
class ValueDisplay;

namespace natives
{
    class Library;
} // namespace natives
} // namespace endo::runtime

namespace endo::engine
{

/// Where a check failed.
struct FailurePlace
{
    /// The prompt command it is in, which can be an earlier one than that which ran; empty for a module.
    std::string session;
    std::string file;             ///< The file it is in; empty for a typed line.
    typedtree::SourceRange range; ///< The place there.
    bool operator==(FailurePlace const&) const = default;
};

/// Why something that a command had left open was not closed properly.
struct ClosingFailure
{
    std::string message;               ///< Why, for people, without the place.
    std::optional<FailurePlace> place; ///< The place, if it is known.
    bool operator==(ClosingFailure const&) const = default;
};

/// How a prompt command, a session file or a call ended.
struct Outcome
{
    /// What it was.
    enum class Kind : uint8_t
    {
        Completed,   ///< It ran to its end.
        Failed,      ///< It left with an `Error` or a `None`, such as that of a command that failed.
        CheckFailed, ///< A check failed.
        Exited,      ///< It called `exit`, so the shell ends.
        Cancelled,   ///< Ctrl-C ended it, or nobody reads its output any more.
        Abandoned,   ///< It was stopped on the spot, took longer than its limit, or could not run at all.
    };

    Kind kind = Kind::Completed; ///< How it ended.
    int exitCode = 0;            ///< `$?`.
    /// Why, for people, without the place. Empty if there is nothing to say, also if a program or command
    /// failed that ran, as it has normally said why.
    std::string message;
    /// The message of the `Error` that it left with, with the place in front if it is a file. Also if nobody
    /// needs to show it, as a program that ran has said why it failed. Empty if it ended otherwise.
    std::string failure;
    /// The numbers of the exported definitions that count; nothing if the tree could not run at all. Only
    /// from Engine::run().
    std::optional<std::vector<typedtree::BindingId>> counted;
    /// The same, but also those of a directory config that did not run to its end and so has none that count.
    /// They tell how far it came.
    std::optional<std::vector<typedtree::BindingId>> reached;
    std::optional<FailurePlace> place; ///< Only for CheckFailed, and not for all of them.
    /// What went wrong while a directory config was left at once that did not run to its end.
    std::vector<ClosingFailure> closing;
    bool operator==(Outcome const&) const = default;
};

/// A suggestion of a function that completes arguments.
struct Completion
{
    std::string text;        ///< What it inserts.
    std::string description; ///< What it is; can be empty.
    std::string detail;      ///< More about it; can be empty.
    bool operator==(Completion const&) const = default;
};

/// What an engine works with. All of it must outlive the engine.
struct Surroundings
{
    runtime::Host& host;                ///< Output, errors and Ctrl-C.
    runtime::natives::Library& library; ///< The system, for the library.
    commands::Services services;        ///< The system, for commands. Must know the same variables.
    runtime::ShellProperties* properties = nullptr; ///< The properties of the shell; null if there are none.
    /// The keys of the input line, which programs change by way of the services; null if there is none.
    core::tui::KeyBindings* bindings = nullptr;
    /// Shows the values of bare expressions; null if they are printed as text.
    runtime::ValueDisplay* display = nullptr;
    /// Where programs keep their values. Only tests use the other kind, to compare both.
    codegen::ValueMemory memory = codegen::ValueMemory::Counted;
};

/// The session of a prompt. Belongs to the thread that made it.
///
/// What outlives a command belongs to a layer: that of the prompt, or that of a directory config. Names are
/// up to the front end; the engine keeps values, open resources and variables.
class Engine
{
  public:
    /// Starts a session. From then on, writing to a pipe that nobody reads is an error in this process and
    /// not its end.
    /// @param surroundings What it works with.
    /// @return The engine; or why programs cannot run here.
    [[nodiscard]] static std::expected<Engine, std::string> create(Surroundings const& surroundings);

    Engine(Engine&& other) noexcept;
    Engine& operator=(Engine&& other) noexcept;
    Engine(Engine const&) = delete;
    Engine& operator=(Engine const&) = delete;

    /// Closes nothing that outlives its command; see leaveAll().
    ~Engine();

    /// Compiles and runs a prompt command or a session file, and sets `$?`.
    ///
    /// If a directory config, so anything of another layer than Layer::Prompt, does not run to its end, it
    /// leaves nothing open and nothing defined: it is left at once, see leave(), and none of its definitions
    /// counts.
    /// @param tree The tree, of kind session.
    /// @param modules The modules it needs. Those that ran to their end before are not run again. But if
    ///                leaving a config has undone what they had set, variables and functions that complete
    ///                arguments, that is set again, also if the modules are not given here.
    /// @param layer What its resources and variables belong to.
    /// @return How it ended; if a module did not run to its end, how that ended.
    [[nodiscard]] Outcome run(typedtree::Tree const& tree,
                              std::span<typedtree::Tree const> modules,
                              frontend::Layer layer);

    /// Forgets a Ctrl-C that nothing has reacted to. For the start of each line, so that an older press does
    /// not end it.
    void forgetInterrupt();

    /// Sets `$?` for the next trees, for what fails without the engine, such as a line with a mistake.
    /// @param code The exit code.
    void setLastExitCode(int code) noexcept;

    /// Sets what commands know about the terminal from now on. For the start of each line, as the window can
    /// have another size by then; at first it is what Surroundings::services say.
    /// @param terminal The terminal.
    void setTerminal(commands::TerminalProperties terminal) noexcept;

    /// @return `$?`.
    [[nodiscard]] int lastExitCode() const noexcept;

    /// Drops the values of definitions that no name reaches any more.
    /// @param definitions The definitions, as the front end names them.
    void release(std::span<frontend::ReleasedDefinition const> definitions);

    /// @return Whether a program has registered a function that completes the arguments of a command.
    [[nodiscard]] bool completes(std::string_view command) const;

    /// Lets the function complete that a program has registered for a command.
    /// @param command The command.
    /// @param arguments Its arguments in front of the cursor, without the one that is being typed.
    /// @param prefix The start of that.
    /// @param limit How long it may take. After that it ends with all programs that it has started.
    /// @return The suggestions, none if there is no such function; or how it ended.
    [[nodiscard]] std::expected<std::vector<Completion>, Outcome> complete(
        std::string_view command,
        std::vector<std::string> const& arguments,
        std::string const& prefix,
        std::chrono::milliseconds limit);

    /// Calls the function that a program has set as a property of the shell, such as the one that makes the
    /// prompt. Nothing that it prints gets out.
    /// @param name The property, such as `Prompt.indicator`.
    /// @param limit How long it may take. After that it ends with all programs that it has started.
    /// @return What it returned; nothing if no function is set; or how it ended. Then the message says why,
    /// or
    ///         is what was written as errors.
    [[nodiscard]] std::expected<std::optional<std::string>, Outcome> callProperty(
        std::string_view name, std::chrono::milliseconds limit);

    /// @param property The property, such as `Prompt.indicator`.
    /// @return Which function is set as it, to tell it from another one; null if there is none.
    [[nodiscard]] std::shared_ptr<void const> functionOf(std::string_view property) const;

    /// Closes what the commands of a layer have left open, the last first. What a config has set, replaced or
    /// removed gets back what was there before: variables, properties of the shell, key bindings, and
    /// functions for completion. But what somebody else has changed since then stays, and so do `$?`, the
    /// working directory and its variables `PWD` and `OLDPWD`. If a later layer has changed the same, its
    /// value stays, and the one from before comes back when that is left.
    ///
    /// Ctrl-C ends the closing at the second press, wherever the first one was. What is still open then is
    /// not closed any more.
    /// @param layer The layer.
    /// @return What was not closed properly. The others are closed all the same.
    [[nodiscard]] std::vector<ClosingFailure> leave(frontend::Layer layer);

    /// Leaves all layers, the last first and the prompt at the end. For the end of the shell.
    /// @return As leave(); also for Ctrl-C, all layers count as one.
    [[nodiscard]] std::vector<ClosingFailure> leaveAll();

    /// @param layer That of a directory config.
    /// @param name A variable of the environment.
    /// @return Whether the variable was set before the config set or removed it; nothing if the config has
    /// not
    ///         changed it.
    [[nodiscard]] std::optional<bool> hadVariable(frontend::Layer layer, std::string_view name) const;

  private:
    struct State;

    explicit Engine(std::unique_ptr<State> state) noexcept;

    std::unique_ptr<State> _state; ///< Null only after a move.
};

} // namespace endo::engine
