// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/engine/Engine.hpp>
#include <shell/engine/SourceRequests.hpp>

#include <core/platform/Clock.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/testing/ScopedTempDir.hpp>
#include <core/tui/ClipboardWriter.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>

#include <catch2/catch_test_macros.hpp>

#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include <commands/CommandError.hpp>
#include <commands/Jobs.hpp>
#include <commands/PromptCommands.hpp>
#include <commands/SystemText.hpp>
#include <commands/TestServices.hpp>
#include <platform/PosixCompat.hpp>
#include <platform/Streams.hpp>
#include <platform/testing/MockProcessProvider.hpp>
#include <runtime/Host.hpp>
#include <runtime/TestLibrary.hpp>
#include <typedtree/Text.hpp>
#include <typedtree/Tree.hpp>

/// What the tests of the engine and of the loop over it share.
namespace endo::engine::testing
{

/// A file that programs and commands write to.
class WrittenFile
{
  public:
    explicit WrittenFile(std::filesystem::path path):
        _path { std::move(path) },
        _handle {
            commands::testing::nativeProcesses().openFile(_path, O_WRONLY | O_CREAT | O_APPEND).value()
        }
    {
    }

    ~WrittenFile() { commands::testing::nativeProcesses().closeHandle(_handle); }

    WrittenFile(WrittenFile const&) = delete;
    WrittenFile(WrittenFile&&) = delete;
    WrittenFile& operator=(WrittenFile const&) = delete;
    WrittenFile& operator=(WrittenFile&&) = delete;

    [[nodiscard]] core::platform::NativeHandle handle() const noexcept { return _handle; }

    /// What was written since the last time.
    [[nodiscard]] std::string take()
    {
        auto file = std::ifstream { _path, std::ios::binary };
        auto const content = std::string { std::istreambuf_iterator<char> { file }, {} };
        return content.substr(std::exchange(_taken, content.size()));
    }

  private:
    std::filesystem::path _path;
    core::platform::NativeHandle _handle;
    std::size_t _taken = 0;
};

/// Writes to the files at once, so that the order of all output is kept.
class TestHost final: public runtime::Host
{
  public:
    TestHost(WrittenFile& output, WrittenFile& errors): _output { &output }, _errors { &errors } {}

    [[nodiscard]] platform::WriteResult write(runtime::Stream stream, std::string_view text) noexcept override
    {
        isFlushed = false;
        return platform::writeAll((stream == runtime::Stream::Output ? _output : _errors)->handle(), text);
    }

    [[nodiscard]] platform::WriteResult flush() noexcept override
    {
        isFlushed = true;
        return platform::WriteResult::Complete;
    }

    [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override
    {
        return isPressed && isPressed() ? runtime::CtrlC::Pressed : runtime::CtrlC::NotPressed;
    }

    bool isFlushed = true;           ///< Whether flush() was called after the last write().
    std::function<bool()> isPressed; ///< Whether Ctrl-C is pressed when somebody asks.

  private:
    WrittenFile* _output;
    WrittenFile* _errors;
};

/// The part of a shell that commands of the prompt need: only `source` works.
class TestShell final: public commands::PromptCommands
{
  public:
    explicit TestShell(SourceRequests& requests) noexcept: _requests { &requests } {}

    [[nodiscard]] std::expected<std::string, commands::CommandError> run(
        commands::PromptRequest request,
        std::span<commands::CommandWord const> arguments,
        commands::OutputPlace /*place*/) override
    {
        if (request == commands::PromptRequest::Source)
            return _requests->add(arguments.front().text);
        return std::unexpected { commands::CommandError { .code = 1, .message = "no shell" } };
    }

    void setUserVariable(std::string_view /*name*/, std::string_view /*value*/) override {}

  private:
    SourceRequests* _requests;
};

/// The system of a test: variables of its own, real files and real programs, of which it finds only
/// `endo-test-program`.
struct TestSurroundings
{
    TestSurroundings()
    {
        auto const programs = std::filesystem::path { ENDO_TEST_PROGRAM }.parent_path();
        REQUIRE(system.variables.set("PATH", commands::fromSystemPath(programs)));
    }

    /// What an engine works with here. It refers to this object.
    [[nodiscard]] Surroundings get()
    {
        return { .host = host,
                 .library = system.library,
                 .services = {
                     .files = files,
                     .workingDirectory = system.directory,
                     .environment = system.variables,
                     .processes = commands::testing::nativeProcesses(),
                     .processList = _processList,
                     .system = _names,
                     .highlighters = _highlighters,
                     .makeClipboard =
                         [] {
                             return core::tui::ClipboardWriter {
                                 [] -> core::tui::TerminalChannelResult {
                                     return std::unexpected(core::tui::TerminalChannelError::NoTerminal);
                                 },
                                 core::platform::defaultSteadyClock()
                             };
                         },
                     .endoProgram = ENDO_TEST_PROGRAM,
                     .standard = { .input = _input.handle,
                                   .output = output.handle(),
                                   .errors = errors.handle() },
                     .takeInterrupt = {},
                     .jobs = &jobs,
                     .promptCommands = &shell,
                 } };
    }

    core::testing::ScopedTempDir directory { "endo_engine" };
    runtime::testing::TestLibrary system { &commands::testing::nativeProcesses() };
    WrittenFile output { directory / "output" };
    WrittenFile errors { directory / "errors" };
    TestHost host { output, errors };
    core::platform::NativeFileSystem files;
    SourceRequests requests { files, system.directory };
    TestShell shell { requests };
    commands::Jobs jobs { commands::testing::nativeProcesses(), nullptr };

  private:
    /// Opened by hand, so that a command can read what a test has written into it.
    struct Input
    {
        explicit Input(std::filesystem::path const& path):
            handle { commands::testing::nativeProcesses().openFile(path, O_RDONLY | O_CREAT).value() }
        {
        }

        ~Input() { commands::testing::nativeProcesses().closeHandle(handle); }

        Input(Input const&) = delete;
        Input(Input&&) = delete;
        Input& operator=(Input const&) = delete;
        Input& operator=(Input&&) = delete;

        core::platform::NativeHandle handle;
    };

    Input _input { directory / "input" };
    platform::testing::MockProcessProvider _processList;
    commands::testing::FixedSystem _names;
    core::tui::SyntaxHighlighterRegistry _highlighters;
};

/// Reads a tree.
inline typedtree::Tree treeOf(std::string_view text)
{
    auto tree = typedtree::fromText(text);
    INFO(text);
    INFO((tree ? std::string {}
               : std::format("line {}: {}", tree.error().front().line, tree.error().front().message)));
    REQUIRE(tree.has_value());
    return *std::move(tree);
}

/// Reads a tree of tests-trees/.
inline typedtree::Tree treeFile(std::string_view name)
{
    auto file = std::ifstream { std::filesystem::path { ENDO_TREES_FOLDER } / std::format("{}.tree", name) };
    REQUIRE(file.is_open());
    return treeOf(std::string { std::istreambuf_iterator<char> { file }, {} });
}

/// What a tree made by sessionTree() is made of.
struct SessionText
{
    std::string name;         ///< Behind `session:`.
    std::string file;         ///< The file name; empty for a typed line.
    std::string modules;      ///< The `module` entries of `uses`.
    std::string records;      ///< Its `record` entries, besides `Error`.
    std::string uses;         ///< The rest of them, besides `println`.
    std::string commands;     ///< Its `command` entries, which come last.
    std::string declarations; ///< Of types and bindings.
    std::string cleanup;      ///< The entries of `cleanup` in `main`.
    std::string statements;   ///< The top-level statements.
};

/// Makes a tree of a prompt command, whose types have these numbers: 0 `unit`, 1 `i64`, 2 `str`, 3 `bool`,
/// 6 the built-in `Error`, 7 `result<unit, Error>`, 8 `str -> unit`, 9 `str -> str -> unit`, 18
/// the type `Door` of the command itself, if it declares one, 26 `str -> 'a -> unit`.
inline typedtree::Tree sessionTree(SessionText const& text)
{
    return treeOf(std::format(R"((tree 4 "{}" session "session:{}"
  (types (0 unit) (1 i64) (2 str) (3 bool) (4 (var 0)) (5 (fun 4 0)) (6 (named "builtin" "Error"))
    (7 (result 0 6)) (8 (fun 2 0)) (9 (fun 2 8)) (10 (named "builtin" "Completion")) (11 (list 10))
    (12 (fun 2 11)) (13 (list 2)) (14 (fun 13 12)) (15 (fun 14 0)) (16 (fun 2 15)) (17 (fun 2 10))
    (18 (named "session:{}" "Door")) (19 (fun 18 0))
    (20 (fun 0 2)) (21 (fun 20 0)) (22 (fun 2 21)) (23 (fun 2 2)) (24 (fun 2 23)) (25 (fun 1 23))
    (26 (fun 2 5)))
  (uses {} (record "builtin" "Error" 0 (field "code" 1) (field "message" 2)) {}
    (builtin "println" (type 5) (arity 1) (generics ())) {} {})
  {}
  (main (notChecked) (cleanup {}) {})))",
                              text.file,
                              text.name,
                              text.name,
                              text.modules,
                              text.records,
                              text.uses,
                              text.commands,
                              text.declarations,
                              text.cleanup,
                              text.statements));
}

/// Makes a tree of a module, whose types have the numbers of sessionTree() up to 9.
/// @param imports The modules it imports, as `module` entries.
inline typedtree::Tree moduleTree(std::string_view name,
                                  std::string_view statements,
                                  std::string_view imports = {})
{
    return treeOf(std::format(R"((tree 3 "{}.endo" module
  (types (0 unit) (1 i64) (2 str) (3 bool) (4 (var 0)) (5 (fun 4 0)) (6 (named "builtin" "Error"))
    (7 (result 0 6)) (8 (fun 2 0)) (9 (fun 2 8)) (10 (fun 1 4))
    (11 (named "builtin" "Completion")) (12 (list 11)) (13 (fun 2 12)) (14 (list 2)) (15 (fun 14 13)) (16 (fun 15 0))
    (17 (fun 2 16)))
  (uses {} (record "builtin" "Error" 0 (field "code" 1) (field "message" 2))
    (record "builtin" "Completion" 0 (field "text" 2) (field "description" 2) (field "detail" 2))
    (builtin "Completion.register" (type 17) (arity 2) (generics))
    (builtin "Env.set" (type 9) (arity 2) (generics))
    (builtin "exit" (type 10) (arity 1) (generics ()))
    (builtin "println" (type 5) (arity 1) (generics ())))
  (main (notChecked) (cleanup) {})))",
                              name,
                              imports,
                              statements));
}

/// A statement that sets a variable; the tree must use `Env.set`.
inline std::string setVariable(std::string_view name, std::string_view value)
{
    return std::format(R"((callDirect (builtin "Env.set") 0 @1:1-1:9 (typeArgs)
    (string "{}" 2 @1:1-1:9) (string "{}" 2 @1:1-1:9)))",
                       name,
                       value);
}

/// A statement that prints a text.
inline std::string printText(std::string_view text)
{
    return std::format(R"((callDirect (builtin "println") 0 @1:1-1:9 (typeArgs 2) (string "{}" 2 @1:1-1:9)))",
                       text);
}

/// A tree that prints a text.
inline typedtree::Tree printing(std::string const& name, std::string_view text)
{
    return sessionTree({ .name = name, .statements = printText(text) });
}

/// A tree that prints `$?`.
inline typedtree::Tree printingLastExitCode(std::string const& name)
{
    return sessionTree({ .name = name,
                         .uses = R"((builtin "Prompt.lastExitCode" (type 1) (arity 0) (generics)))",
                         .statements = R"((callDirect (builtin "println") 0 @1:1-1:9 (typeArgs 1)
                             (builtin "Prompt.lastExitCode" 1 @1:1-1:9 (typeArgs))))" });
}

/// A statement that runs one command and leaves with its `Error`, as a command line does.
/// @param stage The stage of the command.
/// @param local The first of two free numbers of locals.
/// @param placement `background`, or empty.
inline std::string runStage(std::string_view stage, int local = 0, std::string_view placement = "")
{
    return std::format(R"((match 0 @1:1-1:9 (command print {} 7 @1:1-1:9 {})
        (arm (case "Ok" 7 @1:1-1:9 (bind {} "" 0 @1:1-1:9)) (local {} 0 @1:1-1:9))
        (arm (case "Error" 7 @1:1-1:9 (bind {} "" 6 @1:1-1:9))
          (exitWith function 0 @1:1-1:9 (case "Error" 7 @1:1-1:9 (local {} 6 @1:1-1:9))))))",
                       placement,
                       stage,
                       local,
                       local,
                       local + 1,
                       local + 1);
}

/// The arguments of a stage.
/// @param words Them, divided by blanks.
inline std::string argumentsOf(std::string_view words)
{
    auto texts = std::string {};
    if (!words.empty())
        for (auto const word: words | std::views::split(' '))
            texts += std::format(R"((string "{}" 2 @1:1-1:9))", std::string_view { word });
    return texts;
}

/// A statement that runs `endo-test-program`; see runStage().
/// @param arguments Its arguments, divided by blanks.
inline std::string runProgram(std::string_view arguments, int local = 0, std::string_view placement = "")
{
    return runStage(std::format(R"((program @1:1-1:9 (string "endo-test-program" 2 @1:1-1:9) {}))",
                                argumentsOf(arguments)),
                    local,
                    placement);
}

/// A tree that runs a built-in command.
/// @param arguments Its arguments, divided by blanks.
inline typedtree::Tree runningBuiltin(std::string const& name,
                                      std::string_view command,
                                      std::string_view arguments = {})
{
    return sessionTree({ .name = name,
                         .commands = std::format(R"((command "{}"))", command),
                         .statements = runStage(std::format(
                             R"((builtinCommand "{}" @1:1-1:9 {}))", command, argumentsOf(arguments))) });
}

/// A file that sets the variable OF_CONFIG and opens something, whose closing function prints `close` and the
/// name.
inline SessionText opening(std::string const& name)
{
    auto declarations = std::format(R"((record "session:{}" "Door" 0 (closedBy (topLevel 0)) (field "name" 2))
  (function 0 "close" outlivesCommand (type 19) (arity 1) (generics) (params (0 "door" 18)) (captures) (notChecked)
    (callDirect (builtin "println") 0 @1:1-1:9 tail (typeArgs 2) (field "name" 2 @1:1-1:9 (local 0 18 @1:1-1:9))))
  (value 1 "door" outlivesCommand (type 18) (generics)))",
                                    name);
    auto statements = std::format(R"((callDirect (builtin "Env.set") 0 @1:1-1:9 (typeArgs)
    (string "OF_CONFIG" 2 @1:1-1:9) (string "1" 2 @1:1-1:9))
  (initTopLevel 1 0 @1:1-1:9 (record ("name") 18 @1:1-1:9 (string "close {}" 2 @1:1-1:9))))",
                                  name);
    return { .name = name,
             .file = ".local-env.endo",
             .modules = {},
             .records = {},
             .uses = R"((builtin "Env.set" (type 9) (arity 2) (generics)))",
             .declarations = std::move(declarations),
             .cleanup = "(1 (topLevel 0))",
             .statements = std::move(statements) };
}

/// The same, but the closing function prints the name and then does something.
/// @param closing What it does: an expression of the type `unit`, in the place of a tail call.
inline SessionText leavingOpenText(std::string const& name, std::string_view closing)
{
    auto text = opening(name);
    text.declarations =
        std::format(R"((record "session:{0}" "Door" 0 (closedBy (topLevel 0)) (field "name" 2))
  (function 0 "close" outlivesCommand (type 19) (arity 1) (generics) (params (0 "door" 18)) (captures) (notChecked)
    (block 0 @1:1-1:9 (cleanup) (callDirect (builtin "println") 0 @1:1-1:9 (typeArgs 2) (string "{0}" 2 @1:1-1:9)) {1}))
  (value 1 "door" outlivesCommand (type 18) (generics)))",
                    name,
                    closing);
    return text;
}

inline typedtree::Tree leavingOpen(std::string const& name, std::string_view closing)
{
    return sessionTree(leavingOpenText(name, closing));
}

/// Fails a check, for leavingOpenText().
constexpr auto BrokenClosing =
    std::string_view { R"((callDirect (builtin "println") 0 @1:1-1:9 tail (typeArgs 1)
        (arith mod 1 @1:1-1:9 (marks (0 divisionByZero)) (int 1 1 @1:1-1:9) (int 0 1 @1:1-1:9))))" };

/// A statement that never ends.
constexpr auto EndlessLoop =
    std::string_view { "(while 0 @1:1-1:9 (bool true 3 @1:1-1:9) (unit 0 @1:1-1:9))" };

/// The names of the kinds, for messages.
inline std::string_view nameOf(Outcome::Kind kind)
{
    using enum Outcome::Kind;
    switch (kind)
    {
        case Completed: return "completed";
        case Failed: return "failed";
        case CheckFailed: return "check failed";
        case Exited: return "exited";
        case Cancelled: return "cancelled";
        case Abandoned: return "abandoned";
    }
    return "?";
}

} // namespace endo::engine::testing
