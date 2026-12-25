// SPDX-License-Identifier: Apache-2.0
#include <core/Environment.hpp>
#include <core/platform/Clock.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>
#include <core/testing/ScopedTempDir.hpp>
#include <core/tui/ClipboardWriter.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/interfaces/catch_interfaces_capture.hpp>

#if !defined(_WIN32)
    #include <sys/stat.h>

    #include <fcntl.h>
    #include <unistd.h>
#endif

#include <array>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <commands/Jobs.hpp>
#include <commands/Pipeline.hpp>
#include <commands/PromptCommands.hpp>
#include <commands/SourceEnvironment.hpp>
#include <commands/SystemText.hpp>
#include <platform/Pipe.hpp>
#include <platform/PosixCompat.hpp>
#include <platform/testing/MockProcessManager.hpp>
#include <platform/testing/MockProcessProvider.hpp>

using namespace endo::commands;
using namespace std::string_literals;
using namespace std::string_view_literals;
using core::platform::NativeHandle;

namespace
{

endo::platform::ProcessManager& nativeProcesses()
{
#if defined(_WIN32)
    return endo::platform::WindowsProcessManager::instance();
#else
    return endo::platform::PosixProcessManager::instance();
#endif
}

/// Runs something that can hang itself on a thread of its own, and waits for it for a while.
/// @param work What to run. If it takes longer, it goes on, so it may not use anything that ends before.
/// @return Whether it is done.
bool isDoneWithin(std::chrono::seconds limit, std::function<void()> work)
{
    auto done = std::make_shared<std::promise<void>>();
    auto const future = done->get_future();
    std::thread { [done, run = std::move(work)] {
        run();
        done->set_value();
    } }.detach();
    return future.wait_for(limit) == std::future_status::ready;
}

/// Ends the tests if one of them hangs, which is how most mistakes in a pipeline show. First it says which
/// one, and what tells such a mistake from a system that holds programs back: whether another program starts,
/// which programs are left, and whether the pipeline ends after all.
class Watchdog
{
  public:
    /// @param pipeline What runs, for the message.
    explicit Watchdog(std::string pipeline):
        _test { Catch::getResultCapture().getCurrentTestName() },
        _pipeline { std::move(pipeline) },
        _thread { [this] { watch(); } }
    {
    }

    ~Watchdog()
    {
        {
            auto const lock = std::scoped_lock { _mutex };
            _isDone = true;
        }
        _hasEnded.notify_all();
        _thread.join();
    }

    Watchdog(Watchdog const&) = delete;
    Watchdog(Watchdog&&) = delete;
    Watchdog& operator=(Watchdog const&) = delete;
    Watchdog& operator=(Watchdog&&) = delete;

  private:
    /// How long a pipeline may take, and how long it is watched after that.
    static constexpr auto Patience = std::chrono::seconds { 90 };
    static constexpr auto LongerLook = std::chrono::seconds { 30 };
    /// How long the questions to the system may take.
    static constexpr auto QuestionPatience = std::chrono::seconds { 20 };

    void watch()
    {
        auto const start = std::chrono::steady_clock::now();
        if (endsWithin(Patience))
            return;
        std::cerr << std::format("A pipeline hangs in '{}': {}\n", _test, _pipeline) << std::flush;
        auto const mayStart = isDoneWithin(QuestionPatience, [] {
            auto config = endo::platform::SpawnConfig {};
            config.program = ENDO_TEST_PROGRAM;
            config.arguments = { "exit", "0" };
            if (auto const process = nativeProcesses().spawn(config))
                std::ignore = nativeProcesses().wait(*process);
        });
        // The system can hold some programs back and not this one.
        std::cerr << (mayStart ? "Another program starts and ends as usual.\n"
                               : "Another program does not start or end either: the system holds it back.\n")
                  << std::flush;
        if (!isDoneWithin(QuestionPatience, [] {
                auto const own = endo::platform::nativeSystemInformation().ownProcess();
                for (auto const& each: endo::platform::createNativeProcessProvider()->listProcesses())
                    if (std::cmp_equal(each.ppid, own))
                        std::cerr << std::format(
                            "Left: {} {}{}\n",
                            each.pid,
                            each.command,
                            each.command.contains("test-endo-com")
                                ? " (has not begun its program, so the system holds it back)"
                                : "")
                                  << std::flush;
            }))
            std::cerr << "The system does not tell which programs are left.\n" << std::flush;
        auto const hasEnded = endsWithin(LongerLook);
        auto const took =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start);
        // If this process is there much longer than that, the system does not let it go.
        std::cerr << std::format("After {} s it {}. This process ends at {:%T} UTC.\n",
                                 took.count(),
                                 hasEnded ? "has ended by itself" : "still hangs",
                                 std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()))
                  << std::flush;
        std::_Exit(EXIT_FAILURE);
    }

    bool endsWithin(std::chrono::seconds limit)
    {
        auto lock = std::unique_lock { _mutex };
        return _hasEnded.wait_for(lock, limit, [this] { return _isDone; });
    }

    std::string _test;
    std::string _pipeline;
    std::mutex _mutex;
    std::condition_variable _hasEnded;
    bool _isDone = false;
    std::thread _thread; ///< The last one, as it uses the others.
};

using Texts = std::vector<std::string>;

/// An argument that is a pattern.
Argument pattern(std::string text)
{
    return { .text = std::move(text), .kind = ArgumentKind::Pattern };
}

Stage stage(StageKind kind, std::string name, Texts const& arguments, std::vector<Redirect> redirects)
{
    auto result = Stage { .kind = kind, .name = std::move(name), .redirects = std::move(redirects) };
    for (auto const& text: arguments)
        result.arguments.push_back({ .text = text });
    return result;
}

/// A built-in command.
Stage command(std::string name, Texts const& arguments = {}, std::vector<Redirect> redirects = {})
{
    return stage(StageKind::Builtin, std::move(name), arguments, std::move(redirects));
}

/// The external program of these tests, see TestProgram.cpp.
Stage program(Texts const& arguments, std::vector<Redirect> redirects = {})
{
    return stage(StageKind::Program, ENDO_TEST_PROGRAM, arguments, std::move(redirects));
}

/// A program that has to be looked up.
Stage programNamed(std::string name, Texts const& arguments = {})
{
    return stage(StageKind::Program, std::move(name), arguments, {});
}

/// The result of a pipeline as a text: `ok: …`, or the code and the message. The path of the program is `P`.
std::string describe(PipelineResult const& result)
{
    auto text = std::visit(
        [](auto const& value) -> std::string {
            using Value = std::remove_cvref_t<decltype(value)>;
            if constexpr (std::is_same_v<Value, std::string>)
                return "ok: " + value;
            else if constexpr (std::is_same_v<Value, CommandError>)
                return std::format("{}: {}", value.code, value.message);
            else if constexpr (std::is_same_v<Value, TooLarge>)
                return "too large";
            else if constexpr (std::is_same_v<Value, Abandoned>)
                return "abandoned";
            else
                return "stopped";
        },
        result);
    auto const path = std::string_view { ENDO_TEST_PROGRAM };
    if (auto const position = text.find(path); position != std::string::npos)
        text.replace(position, path.size(), "P");
    return text;
}

/// The stages of a pipeline with their arguments, for messages.
std::string textOf(Pipeline const& pipeline)
{
    auto text = std::string {};
    for (auto const& each: pipeline.stages)
    {
        text += (text.empty() ? "" : " | ") + (each.name == ENDO_TEST_PROGRAM ? "P" : each.name);
        for (auto const& argument: each.arguments)
            text += " " + argument.text.substr(0, 40);
    }
    return text;
}

/// A directory, and streams that are files in it.
class Fixture
{
  public:
    Fixture(): input { open("input", "") }, output { open("output", "") }, errors { open("errors", "") }
    {
        ignoreClosedPipes();
    }

    ~Fixture()
    {
        for (auto const handle: { input, output, errors })
            nativeProcesses().closeHandle(handle);
    }

    Fixture(Fixture const&) = delete;
    Fixture(Fixture&&) = delete;
    Fixture& operator=(Fixture const&) = delete;
    Fixture& operator=(Fixture&&) = delete;

    /// Runs a pipeline and describes its result.
    std::string run(std::vector<Stage> stages, OutputMode mode = OutputMode::Capture)
    {
        return run(Pipeline { .stages = std::move(stages), .mode = mode });
    }

    std::string run(Pipeline const& pipeline)
    {
        auto const watchdog = Watchdog { textOf(pipeline) };
        auto services = Services {
            .files = files,
            .workingDirectory = _workingDirectory,
            .environment = environment,
            .processes = *processes,
            .processList = _processList,
            .system = endo::platform::nativeSystemInformation(),
            .highlighters = _highlighters,
            .makeClipboard =
                [this] {
                    beforeCommand();
                    return core::tui::ClipboardWriter { [] -> core::tui::TerminalChannelResult {
                                                           return std::unexpected(
                                                               core::tui::TerminalChannelError::NoTerminal);
                                                       },
                                                        core::platform::defaultSteadyClock() };
                },
            .endoProgram = ENDO_TEST_PROGRAM,
            .standard = { .input = input, .output = output, .errors = errors },
            .closedPipeRule = closedPipeRule,
            .captureLimit = captureLimit,
            .takeInterrupt = takeInterrupt,
            .readerIsGone = [this] { ++timesWithoutReader; },
            .noteInterrupt = noteInterrupt,
            .jobs = jobs,
            .promptCommands = promptCommands,
            .setUserVariable = setUserVariable,
            .programGroup = programGroup,
        };
        if (startThread)
            services.startThread = startThread;
        return describe(endo::commands::run(pipeline, services));
    }

    /// The path of a file in the directory.
    [[nodiscard]] std::string path(std::string_view name) const { return fromSystemPath(directory / name); }

    void write(std::string_view name, std::string_view content) const
    {
        REQUIRE(files.writeFile(directory / name, content));
    }

    /// The content of a file in the directory.
    [[nodiscard]] std::string read(std::string_view name) const
    {
        return files.readFile(directory / name).value_or("(no file)");
    }

    core::testing::ScopedTempDir directory { "endo_pipeline" };
    core::platform::NativeFileSystem files;
    core::platform::testing::TestProcessEnvironment environment;
    endo::platform::ProcessManager* processes = &nativeProcesses();
    std::function<Interrupt()> takeInterrupt = [] {
        return Interrupt::None;
    };
    std::function<void()> noteInterrupt;
    Jobs* jobs = nullptr; ///< Without them, as in a script.
    PromptCommands* promptCommands = nullptr;
    std::function<void(std::string_view, std::string_view)> setUserVariable; ///< Services::setUserVariable.
    ProgramGroup programGroup = ProgramGroup::Shared;
    /// Called in the thread of each built-in command before it runs.
    std::function<void()> beforeCommand = [] {
    };
    std::function<std::thread(std::function<void()>)> startThread; ///< If not the usual way.
    ClosedPipeRule closedPipeRule = nativeClosedPipeRule();
    std::size_t captureLimit = 1'000'000;
    int timesWithoutReader = 0; ///< How often nobody read the standard output.
    NativeHandle input;
    NativeHandle output;
    NativeHandle errors;

  private:
    /// Makes a file and opens it for reading and writing.
    [[nodiscard]] NativeHandle open(std::string_view name, std::string_view content) const
    {
        write(name, content);
        auto const handle = nativeProcesses().openFile(directory / name, O_RDWR);
        REQUIRE(handle);
        return *handle;
    }

    core::platform::testing::TestWorkingDirectory _workingDirectory { directory.string() };
    endo::platform::testing::MockProcessProvider _processList;
    core::tui::SyntaxHighlighterRegistry _highlighters;
};

/// Ctrl-C is pressed once, right before the runner asks for the n-th time.
std::function<Interrupt()> pressAt(int question, Interrupt press = Interrupt::Noted)
{
    return [question, press, asked = 0]() mutable {
        return ++asked == question ? press : Interrupt::None;
    };
}

constexpr auto Windows = NativePathStyle == PathStyle::Windows;

} // namespace

TEST_CASE("commands.Pipeline.stages")
{
    auto fixture = Fixture {};
    // Programs and commands on both sides of a pipe, and far more than fits into one.
    auto const large = std::string(500'000, 'x') + "\n";
    CHECK(fixture.run({ program({ "a b", "", "c" }) }) == "ok: [a b][][c]");
    CHECK(fixture.run({ command("echo", { "b\na" }), command("sort") }) == "ok: a\nb");
    CHECK(fixture.run({ program({ "x" }), command("cat"), program({ "copy" }) }) == "ok: [x]");
    CHECK(fixture.run(Pipeline { .input = large,
                                 .stages = { program({ "copy" }), command("cat") },
                                 .mode = OutputMode::Capture })
          == "ok: " + large.substr(0, 500'000));

    // A stage that never reads stops neither the input nor the stage in front of it.
    CHECK(fixture.run(Pipeline { .input = large, .stages = { program({ "exit", "0" }) } }) == "ok: ");
    CHECK(fixture.run({ command("echo", { large }), program({ "x" }) }) == "ok: [x]");
    // Errors do not belong to the captured output.
    CHECK(fixture.run({ program({ "both" }) }) == "ok: output");
    CHECK(fixture.read("errors") == "errors\n");
}

TEST_CASE("commands.Pipeline.standardStreams")
{
    auto fixture = Fixture {};
    fixture.write("input", "from input\n");
    CHECK(fixture.run({ program({ "copy" }) }, OutputMode::Print) == "ok: ");
    CHECK(fixture.read("output") == "from input\n");
}

TEST_CASE("commands.Pipeline.capture")
{
    auto fixture = Fixture {};
    CHECK(fixture.run({ command("echo", { "-n", "a\r\n\r\n" }) }) == "ok: a\r\n");
    CHECK(fixture.run({ command("echo", { "-n", "a\r" }) }) == "ok: a\r");
    CHECK(fixture.run({ command("echo", { "-n", "ab\xFFz" }) })
          == "1: the output is not UTF-8, as byte 3 shows");
    CHECK(fixture.run({ command("echo", { "dropped" }), program({ "exit", "2" }) })
          == "2: 'P' failed with exit code 2");

    fixture.captureLimit = 1'000;
    CHECK(fixture.run({ program({ "endless" }), command("cat") }) == "too large");
}

TEST_CASE("commands.Pipeline.variables")
{
    auto fixture = Fixture {};
    auto const withVariable = [&](std::string const& name, std::string const& value, Stage const& stage) {
        return fixture.run(
            Pipeline { .variables = { { name, value } }, .stages = { stage }, .mode = OutputMode::Capture });
    };
    CHECK(withVariable("ENDO_TEST", "1", program({ "variable", "ENDO_TEST" })) == "ok: 1");
    CHECK(fixture.run({ program({ "variable", "ENDO_TEST" }) }) == "ok: (none)");

    auto const path = std::filesystem::path { ENDO_TEST_PROGRAM };
    CHECK(fixture.run({ programNamed(path.stem().string()) }).starts_with("127: "));
    CHECK(withVariable("PATH", path.parent_path().string(), programNamed(path.stem().string(), { "found" }))
          == "ok: [found]");
}

TEST_CASE("commands.Pipeline.systemProgram")
{
    auto fixture = Fixture {};
    // Without a program, the command says what it does not know.
    REQUIRE(fixture.environment.set("PATH", fromSystemPath(fixture.directory.path())));
    CHECK(fixture.run({ command("ls", { "-la" }) }).starts_with("1: "));
    CHECK(fixture.read("errors").contains("ls: unknown option '-la'"));
    CHECK(fixture.run({ command("head", { "-n", "-1" }) }).starts_with("1: "));
    CHECK(fixture.read("errors").contains("head: invalid number of lines: '-1'"));

    auto const test = std::filesystem::path { ENDO_TEST_PROGRAM };
    auto const pathOf = [&](std::string const& name) {
        return fixture.directory / (name + test.extension().string());
    };
    for (auto const* const name: { "ls", "ps", "head", "find", "mkdir" })
        std::filesystem::copy_file(test, pathOf(name));

    CHECK(fixture.run({ command("ls", { "-la", "a b" }) }) == "ok: [-la][a b]");
    CHECK(fixture.run({ command("ps", { "aux" }), command("cat") }) == "ok: [aux]");
    CHECK(fixture.run({ command("echo", { "x" }), command("ls", { "-l" }) }) == "ok: [-l]");

    CHECK(fixture.run({ command("head", { "-n", "-1" }) }) == "ok: [-n][-1]");
    CHECK(fixture.run({ command("find", { ".", "-delete" }) }) == "ok: [.][-delete]");

    // What a command knows stays with it.
    CHECK(fixture.run({ command("echo", { "a\nb" }), command("head", { "-n", "1" }) }) == "ok: a");
    CHECK(fixture.run({ command("ls", { "--", fixture.path("input") }) }) == "ok: " + fixture.path("input"));
    CHECK(fixture.run({ command("ps", { "--help" }) }).contains("List all processes."));
    // So does everything of one that changes files.
    CHECK(fixture.run({ command("mkdir", { "-p", fixture.path("new") }) }) == "ok: ");
    CHECK(std::filesystem::is_directory(fixture.directory / "new"));

    // The threads that wait can outlive the test.
    static auto manager = endo::platform::testing::MockProcessManager {};
    auto started = std::filesystem::path {};
    manager.onSpawn([&](endo::platform::SpawnConfig const& config)
                        -> std::expected<core::platform::ProcessId, core::platform::PlatformError> {
        started = config.program;
        return std::unexpected(core::platform::PlatformError::ExecFailed);
    });
    auto jobs = Jobs { manager, nullptr };
    fixture.jobs = &jobs;
    CHECK(fixture.run(Pipeline { .stages = { command("ls", { "-l" }) }, .placement = Placement::Background })
              .starts_with("126: "));
    CHECK(started.filename() == pathOf("ls").filename());
}

TEST_CASE("commands.Pipeline.endoScript")
{
    // Endo runs it, so it needs no permission to be executed.
    auto fixture = Fixture {};
    fixture.write("a.endo", "");
    auto const expected = std::format("ok: [{}][x]", fixture.path("a.endo"));
    CHECK(fixture.run({ programNamed(fixture.path("a.endo"), { "x" }) }) == expected);
    REQUIRE(fixture.environment.set("PATH", fromSystemPath(fixture.directory.path())));
    CHECK(fixture.run({ programNamed("a.endo", { "x" }) }) == expected);
}

TEST_CASE("commands.Pipeline.webAssembly")
{
    auto fixture = Fixture {};
    auto const file = fixture.path("tool.wasm");
    fixture.write("tool.wasm", std::string_view { "\0asm\1\0\0\0", 8 });
    REQUIRE(fixture.files.setPermissions(fixture.directory / "tool.wasm", std::filesystem::perms { 0755 }));
    CHECK(fixture.run({ programNamed(file, { "--dir", "x" }) })
          == std::format("ok: [wasm][run][--][{}][--dir][x]", file));

    // The variables of the command are for the program, so it gets to see them.
    auto const pipeline = Pipeline { .variables = { { "A", "1" } },
                                     .stages = { programNamed("tool.wasm") },
                                     .mode = OutputMode::Capture };
    REQUIRE(fixture.environment.set("PATH", fromSystemPath(fixture.directory.path())));
    CHECK(fixture.run(pipeline) == std::format("ok: [wasm][run][--env][A][--][{}]", file));
}

TEST_CASE("commands.Pipeline.nothingStarts")
{
    auto fixture = Fixture {};
    fixture.write("kept", "old");
    fixture.write("notes.txt", "");
    auto const kept = fixture.path("kept");
    auto const ran = command("tee", { fixture.path("ran") });
    auto const output = [](std::string target) {
        return std::vector { Redirect { .target = std::move(target) } };
    };

    // Patterns come first, then programs, then redirects.
    auto withPattern = command("echo", {}, output(kept));
    withPattern.arguments = { pattern("*.none"), pattern("*.nothing") };
    CHECK(fixture.run({ ran, programNamed("missing"), withPattern }) == "1: no file matches '*.none'");
    CHECK(
        fixture.run({ ran, programNamed("first"), programNamed("second"), command("echo", {}, output(kept)) })
        == "127: 'second' was not found");
    CHECK(fixture.run({ ran, command("echo", {}, output(fixture.path("missing/file"))) })
          == std::format("126: cannot open '{}': file not found", fixture.path("missing/file")));
    if (!Windows)
        CHECK(fixture.run({ ran, programNamed(fixture.path("notes.txt")) })
              == std::format("126: cannot start '{}': it is not a program", fixture.path("notes.txt")));

    // The code point 0 comes before the search for programs, wherever it is.
    auto const zero = "\0"s;
    CHECK(fixture.run({ ran, command("echo", { "a" + zero }), programNamed("missing") })
          == "126: cannot start 'echo': an argument contains the code point 0");
    CHECK(fixture.run({ ran, programNamed("a" + zero) })
          == "126: cannot start a program whose name contains the code point 0");
    CHECK(fixture.run({ ran, command("echo", {}, output(kept + zero)) })
          == "126: cannot open a file whose name contains the code point 0");
    CHECK(fixture.run(Pipeline { .variables = { { "A", zero } }, .stages = { ran } })
          == "126: cannot set 'A': its value contains the code point 0");
    CHECK(fixture.read("kept") == "old");

    // Without a thread for the input, nobody would write it.
    fixture.startThread = [](std::function<void()> const&) -> std::thread {
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
    };
    CHECK(fixture.run(Pipeline { .input = "x", .stages = { ran } })
              .starts_with("126: cannot start the commands: "));
    fixture.startThread = nullptr;

    // Files that were opened before the one that fails stay as they are.
    CHECK(fixture
              .run({ ran,
                     command("echo", {}, output(kept)),
                     command("echo", {}, output(fixture.path("missing/file"))) })
              .starts_with("126: "));
    CHECK(fixture.read("kept").empty());
    CHECK(fixture.read("ran") == "(no file)");
}

TEST_CASE("commands.Pipeline.patterns")
{
    auto fixture = Fixture {};
    fixture.write("b.c", "");
    fixture.write("a.c", "");
    auto withPattern = program({ "x" });
    withPattern.arguments.push_back(pattern("*.c"));
    withPattern.arguments.push_back({ .text = "*.c" });
    CHECK(fixture.run({ withPattern }) == "ok: [x][a.c][b.c][*.c]");
}

TEST_CASE("commands.Pipeline.redirects")
{
    auto fixture = Fixture {};
    auto const file = fixture.path("file");
    auto const both = [&](std::vector<Redirect> redirects) {
        fixture.write("file", "old\n");
        // A statement of its own, since the operands of `+` can be evaluated in any order.
        auto const result = fixture.run({ program({ "both" }, std::move(redirects)) });
        return result + "|" + fixture.read("file");
    };
    using enum RedirectKind;
    CHECK(both({ { .kind = Output, .target = file } }) == "ok: |output\n");
    CHECK(both({ { .kind = AppendOutput, .target = file } }) == "ok: |old\noutput\n");
    CHECK(both({ { .kind = Errors, .target = file } }) == "ok: output|errors\n");
    CHECK(both({ { .kind = AppendErrors, .target = file } }) == "ok: output|old\nerrors\n");
    CHECK(both({ { .kind = Output, .target = file }, { .kind = ErrorsToOutput } })
          == "ok: |output\nerrors\n");
    CHECK(both({ { .kind = ErrorsToOutput }, { .kind = Output, .target = file } }) == "ok: errors|output\n");
    CHECK(both({ { .kind = Errors, .target = file }, { .kind = OutputToErrors } })
          == "ok: |output\nerrors\n");
    // Only the errors go into the pipe.
    CHECK(
        fixture.run({ program({ "both" }, { { .kind = ErrorsToOutput }, { .kind = Output, .target = file } }),
                      command("tee", { fixture.path("read") }) })
        == "ok: errors");
    CHECK(fixture.read("read") == "errors\n");

    fixture.write("file", "content\n");
    CHECK(fixture.run(
              { command("echo", { "dropped" }), command("cat", {}, { { .kind = Input, .target = file } }) })
          == "ok: content");
    // The next stage reads empty input.
    CHECK(fixture.run({ program({ "x" }, { { .target = file } }), command("wc", { "-c" }) }).contains("0"));
    CHECK(fixture.read("file") == "[x]\n");
}

TEST_CASE("commands.Pipeline.failure")
{
    auto fixture = Fixture {};
    // The last one in the pipeline counts, whichever ended first.
    CHECK(fixture.run({ program({ "exit", "3" }), program({ "copy" }) }) == "3: 'P' failed with exit code 3");
    CHECK(fixture.run({ program({ "exit", "3" }), program({ "exit", "4" }), command("cat") })
          == "4: 'P' failed with exit code 4");
    CHECK(fixture.run({ command("cat", { fixture.path("missing") }) }) == "1: 'cat' failed with exit code 1");
    if (!Windows)
        CHECK(fixture.run({ program({ "signal", "15" }) }) == "143: 'P' was ended by signal 15");
    CHECK(toErrorCode(std::bit_cast<int>(0xC000'013AU)) == 3'221'225'786);
}

TEST_CASE("commands.Pipeline.nobodyReads")
{
    auto fixture = Fixture {};
    CHECK(fixture.run({ program({ "endless" }), command("head", { "-n", "1" }) }) == "ok: y");
    CHECK(fixture.run({ program({ "endless" }), program({ "x" }) }) == "ok: [x]");
    if (!Windows)
        CHECK(fixture.run({ program({ "exit", "141" }), command("cat") }) == "ok: ");

    // Windows only knows which stage ended first. Whoever does not write into the pipe is not excused.
    fixture.closedPipeRule = ClosedPipeRule::Order;
    CHECK(fixture.run({ program({ "endless" }), command("head", { "-n", "1" }) }) == "ok: y");
    CHECK(fixture.run({ program({ "exit", "3" }), command("cat") }) == "3: 'P' failed with exit code 3");

    // The standard output of endo is closed.
    CHECK(fixture.timesWithoutReader == 0);
    auto const pipe = endo::platform::createPipe();
    REQUIRE(pipe);
    (*pipe)->closeReader();
    auto const previous = std::exchange(fixture.output, (*pipe)->writer());
    fixture.closedPipeRule = nativeClosedPipeRule();
    CHECK(fixture.run({ command("echo", { "x" }) }, OutputMode::Print) == "ok: ");
    CHECK(fixture.timesWithoutReader == 1);
    if (!Windows)
        CHECK(fixture.run({ program({ "endless" }) }, OutputMode::Print)
              == "141: 'P' was ended by signal 13");
    fixture.output = previous;
}

TEST_CASE("commands.Pipeline.cannotWrite")
{
    // A handle that is only for reading fails like a full disk.
    auto fixture = Fixture {};
    auto const readOnly = nativeProcesses().openFile(fixture.directory / "input", O_RDONLY);
    REQUIRE(readOnly);
    auto const previous = std::exchange(fixture.output, *readOnly);
    CHECK(fixture.run({ command("echo", { "x" }) }, OutputMode::Print)
          == "1: 'echo' could not write its output");
    nativeProcesses().closeHandle(std::exchange(fixture.output, previous));
}

TEST_CASE("commands.Pipeline.errorsThatNobodyReads")
{
    // The command writes its message once the next stage has ended, which follows its last output.
    auto fixture = Fixture {};
    fixture.beforeCommand = [&] {
        while (!fixture.read("last").contains('\n'))
            std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
        std::this_thread::sleep_for(std::chrono::milliseconds { 500 });
    };
    CHECK(fixture.run(
              { command("cat", { fixture.path("missing") }, { { .kind = RedirectKind::ErrorsToOutput } }),
                program({ "x" }, { { .target = fixture.path("last") } }) })
          == "ok: ");
}

#if !defined(_WIN32)

TEST_CASE("commands.Pipeline.namedPipeThatNobodyReads")
{
    auto fixture = Fixture {};
    auto const path = fixture.path("fifo");
    REQUIRE(mkfifo(path.c_str(), 0600) == 0);
    auto reader = open(path.c_str(), O_RDONLY | O_NONBLOCK);
    REQUIRE(reader >= 0);
    // The reader goes away after the command has opened the pipe, and before it writes.
    fixture.beforeCommand = [&] {
        close(reader);
    };
    CHECK(fixture.run({ command("echo", { "x" }, { { .target = path } }) })
          == "1: 'echo' could not write its output");
}

TEST_CASE("commands.Pipeline.interrupt.namedPipeThatNobodyOpens")
{
    // The pipeline waits for a reader or a writer before anything starts. Each has a pipe of its own, since
    // the thread that stays behind may not have ended yet.
    auto fixture = Fixture {};
    for (auto const& [kind, name]:
         { std::pair { RedirectKind::Output, "written" }, std::pair { RedirectKind::Input, "read" } })
    {
        auto const path = fixture.path(name);
        REQUIRE(mkfifo(path.c_str(), 0600) == 0);
        fixture.takeInterrupt = pressAt(2);
        CHECK(fixture.run({ command("tee", { fixture.path("ran") }, { { .kind = kind, .target = path } }) })
              == "stopped");
        // Lets that thread come to its end.
        close(open(path.c_str(), O_RDWR));
    }
    CHECK(fixture.read("ran") == "(no file)");
}

TEST_CASE("commands.Pipeline.interrupt.commandThatOpensNamedPipe")
{
    auto fixture = Fixture {};
    auto const path = fixture.path("fifo");
    REQUIRE(mkfifo(path.c_str(), 0600) == 0);
    fixture.takeInterrupt = pressAt(5);
    CHECK(fixture.run({ command("cat", { path }) }) == "stopped");
    close(open(path.c_str(), O_RDWR));

    // Nobody reads this one.
    auto const unread = fixture.path("unread");
    REQUIRE(mkfifo(unread.c_str(), 0600) == 0);
    fixture.takeInterrupt = pressAt(5);
    CHECK(fixture.run({ command("echo", { "x" }), command("tee", { unread }) }) == "stopped");
    close(open(unread.c_str(), O_RDWR));
}

TEST_CASE("commands.Pipeline.interrupt.programUnderTimeout")
{
    // It gets each press, and ends with the second one as it wants.
    auto fixture = Fixture {};
    auto const ready = fixture.path("ready");
    auto next = std::chrono::steady_clock::time_point {};
    auto presses = 0;
    fixture.takeInterrupt = [&] {
        auto const now = std::chrono::steady_clock::now();
        if (presses == 2 || now < next || !fixture.read("ready").contains('\n'))
            return Interrupt::None;
        next = now + std::chrono::milliseconds { 200 };
        ++presses;
        return Interrupt::Noted;
    };
    CHECK(fixture.run({ command("timeout", { "15", ENDO_TEST_PROGRAM, "interrupts", ready }) }) == "ok: two");
}

#endif

TEST_CASE("commands.Pipeline.programThatDoesNotStart")
{
    if (Windows)
        SKIP("there are no interpreters");
    auto fixture = Fixture {};
    fixture.write("script", "#!/nonexistent/interpreter\n");
    REQUIRE(fixture.files.setPermissions(fixture.directory / "script", std::filesystem::perms::owner_all));
    // Those around it neither wait for it nor for its ends of the pipes.
    CHECK(fixture.run({ program({ "endless" }),
                        programNamed(fixture.path("script")),
                        command("tee", { fixture.path("ran") }) })
          == std::format("126: cannot start '{}': exec failed", fixture.path("script")));
    CHECK(fixture.read("ran").empty());
}

TEST_CASE("commands.Pipeline.stagesStartWithoutWaiting")
{
    // The first one ends only once the last one has made a file, so they have to run at the same time.
    for (auto const mode: { OutputMode::Capture, OutputMode::Print })
    {
        auto fixture = Fixture {};
        auto const file = fixture.path("file");
        CHECK(
            fixture.run({ program({ "until", file }), command("cat"), program({ "wait", "0", file }) }, mode)
                .starts_with("ok: "));
        auto const other = fixture.path("other");
        CHECK(fixture.run({ program({ "until", other }), command("tee", { other }) }, mode)
                  .starts_with("ok: "));
    }
}

TEST_CASE("commands.Pipeline.exitTimes")
{
    // On Windows, the times tell which of two programs ended first, whatever the order in which that is
    // noticed.
    using endo::platform::WaitResult;
    for (auto const& [nextEnd, expected]:
         { std::pair { 200, "3: 'P' failed with exit code 3" }, std::pair { 50, "ok: " } })
    {
        auto fixture = Fixture {};
        auto manager = endo::platform::testing::MockProcessManager {};
        manager.onSpawn([](auto const& config) {
            return static_cast<core::platform::ProcessId>(config.arguments.front() == "first" ? 1 : 2);
        });
        manager.onWait([nextEnd](auto process, auto) {
            return process == 1 ? WaitResult { .exitCode = 3, .exitTime = 100 }
                                : WaitResult { .exitTime = static_cast<std::uint64_t>(nextEnd) };
        });
        fixture.processes = &manager;
        fixture.closedPipeRule = ClosedPipeRule::Order;
        CHECK(fixture.run({ program({ "first" }), program({ "second" }) }, OutputMode::Print) == expected);
    }
}

TEST_CASE("commands.Pipeline.interrupt.commands")
{
    // Rule 1: this waits for input that never comes, and the other one for a program that does not read.
    auto fixture = Fixture {};
    auto const silent = endo::platform::createPipe();
    REQUIRE(silent);
    auto const previous = std::exchange(fixture.input, (*silent)->reader());
    fixture.takeInterrupt = pressAt(3);
    CHECK(fixture.run({ command("cat") }) == "stopped");
    fixture.input = previous;

    fixture.takeInterrupt = pressAt(4);
    CHECK(fixture.run({ command("echo", { std::string(500'000, 'x') }), program({ "wait", "500" }) })
          == "stopped");

    // One that is faster than Ctrl-C has not handled it.
    fixture.takeInterrupt = pressAt(3);
    CHECK(fixture.run({ command("echo", { "x" }) }) == "stopped");

    // After a press from before the start, also while programs are searched, nothing starts.
    for (auto const question: { 1, 2 })
    {
        fixture.takeInterrupt = pressAt(question);
        CHECK(fixture.run({ command("tee", { fixture.path("ran") }), program({ "x" }) }) == "stopped");
        CHECK(fixture.read("ran") == "(no file)");
    }
}

TEST_CASE("commands.Pipeline.interrupt.programs")
{
    auto fixture = Fixture {};
    // Rule 2, also if endo learns of it a little later than the program.
    fixture.takeInterrupt = pressAt(5);
    CHECK(fixture.run({ program({ "exit", "130" }), program({ "copy" }) }) == "stopped");
    if (!Windows)
    {
        fixture.takeInterrupt = pressAt(5);
        CHECK(fixture.run({ program({ "signal", "2" }) }) == "stopped");
    }
    fixture.takeInterrupt = pressAt(0);
    CHECK(fixture.run({ program({ "exit", "130" }) }) == "130: 'P' failed with exit code 130");

    // Rule 3: it goes on.
    fixture.takeInterrupt = pressAt(4);
    CHECK(fixture.run({ program({ "wait", "300" }) }) == "ok: done");
}

TEST_CASE("commands.Pipeline.interrupt.processLeftBehind")
{
    if (Windows)
        SKIP("there is no shell that starts it");
    // Rule 4: the first press comes while the program runs, and is for that. A later one ends the waiting;
    // those that still come too early on a busy computer are for the program as well.
    auto fixture = Fixture {};
    auto const later = std::chrono::steady_clock::now() + std::chrono::milliseconds { 700 };
    fixture.takeInterrupt = [later, asked = 0]() mutable {
        return ++asked == 4 || std::chrono::steady_clock::now() > later ? Interrupt::Noted : Interrupt::None;
    };
    REQUIRE(fixture.environment.set("PATH", "/bin:/usr/bin"));
    auto const start = std::chrono::steady_clock::now();
    CHECK(fixture.run({ programNamed("sh", { "-c", "sleep 30 & sleep 0.3" }) }) == "stopped");
    auto const duration = std::chrono::steady_clock::now() - start;
    CHECK(duration > std::chrono::milliseconds { 500 });
    CHECK(duration < std::chrono::seconds { 25 });
}

TEST_CASE("commands.Pipeline.interrupt.cleanup")
{
    // As the caller answers during cleanup: a warning for the first press, and only then the end.
    auto fixture = Fixture {};
    auto asked = 0;
    auto warnings = 0;
    fixture.takeInterrupt = [&] {
        ++asked;
        if (asked == 4)
            ++warnings;
        return asked == 8 ? Interrupt::Abandon : Interrupt::None;
    };
    CHECK(fixture.run({ program({ "wait", "4000" }), command("cat") }) == "abandoned");
    CHECK(warnings == 1);
    CHECK(asked == 8);
}

TEST_CASE("commands.Pipeline.interrupt.abandon")
{
    auto fixture = Fixture {};
    fixture.takeInterrupt = pressAt(3, Interrupt::Abandon);
    auto const start = std::chrono::steady_clock::now();
    CHECK(fixture.run({ program({ "wait", "30000" }), command("cat") }) == "abandoned");
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds { 25 });
}

TEST_CASE("commands.Pipeline.end")
{
    auto fixture = Fixture {};
    auto const checkEnd = [&](std::vector<Stage> stages) {
        auto const start = std::chrono::steady_clock::now();
        auto const result = fixture.run(std::move(stages));
        CHECK(result == "stopped");
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds { 25 });
    };
    fixture.takeInterrupt = pressAt(3, Interrupt::End);
    checkEnd({ program({ "wait", "30000" }), command("cat") });
    if (Windows)
        return;

    // Also programs that do not want to end, and what they have started: a process that is left writes a
    // file. It ends by itself then, before this test does. On a busy computer it can write that before endo
    // has ended it, which is no fault: so what counts is a file from after the end of the pipeline.
    auto ends = std::map<std::string, std::filesystem::file_time_type> {};
    auto durations = std::map<std::string, std::chrono::milliseconds> {};
    REQUIRE(fixture.environment.set("PATH", "/bin:/usr/bin"));
    fixture.programGroup = ProgramGroup::Own;
    auto const ready = fixture.path("ready");
    for (auto const& [name, script]: {
             std::pair { "nobody"sv, "trap '' TERM INT; echo x > '{}'; (sleep 3; echo x > '{}') & wait"sv },
             std::pair { "child"sv, "(trap '' TERM INT; echo x > '{}'; sleep 3; echo x > '{}') & wait"sv },
         })
        for (auto const& before:
             { Texts {}, Texts { "timeout", "30" }, Texts { "timeout", "--foreground", "30" } })
        {
            auto const left = std::format("left-{}-{}", name, before.size());
            INFO(left);
            auto const leftPath = fixture.path(left);
            auto const text = std::vformat(script, std::make_format_args(ready, leftPath));
            fixture.write("ready", "");
            fixture.takeInterrupt = [&] {
                return fixture.read("ready").empty() ? Interrupt::None : Interrupt::End;
            };
            auto arguments = before;
            arguments.insert(arguments.end(), { "sh", "-c", text });
            auto const rest = Texts { arguments.begin() + 1, arguments.end() };
            auto const start = std::chrono::steady_clock::now();
            checkEnd({ before.empty() ? programNamed("sh", rest) : command("timeout", rest) });
            durations[left] = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start);
            ends[left] = std::filesystem::file_time_type::clock::now();
        }
    std::this_thread::sleep_for(std::chrono::milliseconds { 3500 });
    for (auto const* const name: { "nobody", "child" })
        for (auto const count: { 0, 2, 3 })
        {
            auto const left = std::format("left-{}-{}", name, count);
            INFO(left << ": ended after " << durations.at(left).count()
                      << " ms; the program writes after 3000");
            auto error = std::error_code {};
            auto const written = std::filesystem::last_write_time(fixture.directory / left, error);
            CHECK((error || written <= ends.at(left)));
        }
}

TEST_CASE("commands.Pipeline.interrupt.job")
{
    // Only the job sees the key, so endo notes it when a stage was ended by it. The answer is that of any
    // other press: during cleanup a warning first, and the program goes on.
    class NoTerminal final: public JobTerminal
    {
      public:
        [[nodiscard]] NativeHandle handle() const override { return core::platform::InvalidHandle; }

        void giveTo(core::platform::ProcessId /*group*/) override {}

        void takeBack() override {}

        [[nodiscard]] std::unique_ptr<TerminalMode> mode() const override { return nullptr; }

        void setMode(TerminalMode const& /*mode*/) override {}
    };

    // The thread that waits can end later than this test.
    static auto manager = endo::platform::testing::MockProcessManager {};
    manager.onSpawn([](auto const&) { return core::platform::ProcessId { 1 }; });
    manager.onWait([](auto, auto) {
        return endo::platform::WaitResult { .exitCode = 130, .signaled = true, .signal = 2 };
    });
    auto fixture = Fixture {};
    auto terminal = NoTerminal {};
    auto jobs = Jobs { manager, &terminal };
    auto noted = 0;
    fixture.jobs = &jobs;
    fixture.noteInterrupt = [&] {
        ++noted;
    };
    for (auto const& [answer, expected]: { std::pair { Interrupt::Noted, "stopped" },
                                           std::pair { Interrupt::None, "130: 'P' was ended by signal 2" },
                                           std::pair { Interrupt::Abandon, "abandoned" } })
    {
        noted = 0;
        fixture.takeInterrupt = [&noted, answer] {
            return noted != 0 ? answer : Interrupt::None;
        };
        CHECK(fixture.run({ program({ "x" }) }, OutputMode::Print) == expected);
        CHECK(noted == 1);
    }
}

TEST_CASE("commands.Pipeline.waitForJobAfterKill")
{
    // A look at the stopped process has begun before the kill, and what it finds comes only after `wait` has
    // begun. That stop is out of date.
    struct Script
    {
        std::mutex mutex;
        std::condition_variable hasChanged;
        int looks = 0;           ///< How many have begun.
        bool isReleased = false; ///< Whether the first look may end.
        bool wasStopped = false; ///< Whether the stop was reported.
        endo::platform::testing::MockProcessManager manager;
    };

    // The thread that waits can end later than this test.
    static auto script = Script {};
    script.manager.onWait([](auto, auto flags) {
        auto lock = std::unique_lock { script.mutex };
        if (!std::exchange(script.wasStopped, true))
            return endo::platform::WaitResult { .stopped = true, .signal = 20 };
        if (!flags.test(endo::platform::WaitFlag::NoHang))
            return endo::platform::WaitResult { .exitCode = 143, .signaled = true, .signal = 15 };
        auto const isFirst = ++script.looks == 1;
        script.hasChanged.notify_all();
        if (!isFirst)
            return endo::platform::WaitResult { .continued = true };
        script.hasChanged.wait(lock, [] { return script.isReleased; });
        return endo::platform::WaitResult { .running = true };
    });
    auto const release = [] {
        auto const lock = std::scoped_lock { script.mutex };
        script.isReleased = true;
        script.hasChanged.notify_all();
    };

    auto fixture = Fixture {};
    auto jobs = Jobs { script.manager, nullptr };
    fixture.jobs = &jobs;
    REQUIRE(fixture.run(Pipeline { .stages = { program({ "x" }) }, .placement = Placement::Background })
            == "ok: ");
    {
        auto lock = std::unique_lock { script.mutex };
        REQUIRE(
            script.hasChanged.wait_for(lock, std::chrono::seconds { 10 }, [] { return script.looks == 1; }));
    }
    auto const watchdog = Watchdog { "waits for a job" };
    auto const interrupts = InterruptSource { .take =
                                                  [&] {
                                                      release();
                                                      return Interrupt::None;
                                                  },
                                              .note = {} };
    CHECK(describe(jobs.wait(1, interrupts)) == "143: 'P' was ended by signal 15");
    release();
}

namespace
{

/// Notes what the commands of the prompt ask for.
class NotingShell final: public PromptCommands
{
  public:
    [[nodiscard]] std::expected<std::string, CommandError> run(PromptRequest request,
                                                               std::span<CommandWord const> arguments,
                                                               OutputPlace place) override
    {
        // In the order of PromptRequest.
        constexpr auto Names = std::array { "history", "bind", "dirconfig", "source" };
        auto text = std::string { Names.at(std::to_underlying(request)) };
        for (auto const& argument: arguments)
            text += " " + argument.text;
        if (arguments.size() == 1 && arguments.front().text == "missing")
            return std::unexpected(CommandError { .code = 1, .message = "there is no 'missing'" });
        CHECK(place == OutputPlace::Elsewhere);
        return text + "\n";
    }

    void setUserVariable(std::string_view name, std::string_view value) override
    {
        variable = std::format("{}={}", name, value);
    }

    std::string variable;
};

} // namespace

TEST_CASE("commands.Pipeline.commandsOfThePrompt")
{
    auto fixture = Fixture {};
    auto shell = NotingShell {};
    CHECK(fixture.run({ command("history") }) == "126: history: only the prompt has this command");
    // A script can tell the terminal variables, and nothing else.
    CHECK(fixture.run({ command("set-user-var", { "a", "b" }) })
          == "126: set-user-var: only the prompt has this command");
    auto variable = std::string {};
    fixture.setUserVariable = [&](std::string_view name, std::string_view value) {
        variable = std::format("{}={}", name, value);
    };
    CHECK(fixture.run({ command("set-user-var", { "a", "b" }) }) == "ok: ");
    CHECK(variable == "a=b");
    CHECK(fixture.run({ command("unset", { "A" }) }) == "126: unset: only the prompt has this command");
    fixture.promptCommands = &shell;

    SECTION("their output goes where that of other commands goes")
    {
        CHECK(fixture.run({ command("history", { "3" }) }) == "ok: history 3");
        CHECK(fixture.run({ command("history", { "3" }), program({ "copy" }) }) == "ok: history 3");
        CHECK(fixture.run({ command(
                  "bind", {}, { { .kind = RedirectKind::Output, .target = fixture.path("file") } }) })
              == "ok: ");
        CHECK(fixture.read("file") == "bind\n");
        CHECK(fixture.run({ command("source", { "a" }) }, OutputMode::Print) == "ok: ");
        CHECK(fixture.run({ command(".", { "b" }) }, OutputMode::Print) == "ok: ");
        CHECK(fixture.run({ command("dirconfig") }, OutputMode::Print) == "ok: ");
        CHECK(fixture.read("output") == "source a\nsource b\ndirconfig\n");
    }
    SECTION("their arguments can be patterns")
    {
        fixture.write("x.endo", "");
        auto stage = command("source");
        stage.arguments.push_back(pattern("*.endo"));
        CHECK(fixture.run({ stage }) == "ok: source x.endo");
        stage.arguments.front() = pattern("*.none");
        CHECK(fixture.run({ stage }).starts_with("1: "));
    }
    SECTION("what they refuse")
    {
        CHECK(fixture.run({ command("source", { "missing" }), program({ "copy" }) })
              == "1: there is no 'missing'");
        CHECK(fixture.run({ command("source") }) == "2: source: too few arguments; usage: source FILE");
        CHECK(fixture.run({ command("jobs", { "1" }) }) == "2: jobs: too many arguments; usage: jobs");
        CHECK(fixture.run({ program({ "x" }), command("jobs") })
              == "126: 'jobs' can only be the first command");
        CHECK(fixture.run(Pipeline { .stages = { command("jobs") }, .placement = Placement::Background })
              == "126: 'jobs' cannot run in the background");
    }
    SECTION("they have no effect if the rest cannot start")
    {
        REQUIRE(fixture.environment.set("A", "1"));
        CHECK(fixture
                  .run({ command(
                           "unset",
                           { "A" },
                           { { .kind = RedirectKind::Output, .target = fixture.path("no/such/file") } }) },
                       OutputMode::Print)
                  .starts_with("126: cannot open "));
        CHECK(fixture.run({ command("unset", { "A" }), programNamed("nosuchprogram") }).starts_with("127: "));
        CHECK(fixture.environment.get("A") == "1");
    }
    SECTION("variables")
    {
        REQUIRE(fixture.environment.set("A", "1"));
        REQUIRE(fixture.environment.set("B", "2"));
        CHECK(fixture.run({ command("unset", { "A", "B", "C" }) }) == "ok: ");
        CHECK(!fixture.environment.get("A"));
        CHECK(!fixture.environment.get("B"));
        CHECK(fixture.run({ command("set-user-var", { "a.b", "some text" }) }) == "ok: ");
        CHECK(shell.variable == "a.b=some text");
        CHECK(fixture.run({ command("set-user-var", { "a=b", "" }) }).starts_with("2: set-user-var: "));
    }
    SECTION("jobs")
    {
        CHECK(fixture.run({ command("jobs") }) == "ok: ");
        CHECK(fixture.run({ command("wait") }) == "126: wait: there is no job control here");
        auto jobs = Jobs { nativeProcesses(), nullptr };
        fixture.jobs = &jobs;
        auto background =
            Pipeline { .stages = { program({ "exit", "3" }) }, .placement = Placement::Background };
        background.text = "first";
        CHECK(fixture.run(background) == "ok: ");
        background.text = "second";
        background.stages = { program({ "wait", "3000" }) };
        CHECK(fixture.run(background) == "ok: ");
        CHECK(fixture.run({ command("wait", { "%1" }) }) == "3: 'P' failed with exit code 3");
        CHECK(fixture.run({ command("jobs") }) == "ok: [2]+ Running\tsecond");
        CHECK(fixture.run({ command("fg", { "9" }) }).starts_with("1: "));
        // One that does not exist is not passed over, but the others are waited for.
        background.text = "third";
        background.stages = { program({ "exit", "0" }) };
        CHECK(fixture.run(background) == "ok: ");
        CHECK(fixture.run({ command("wait", { "9", "3", "8" }) }) == "1: there is no job 9");
        CHECK(fixture.run({ command("jobs") }) == "ok: [2]+ Running\tsecond");
        CHECK(fixture.run({ command("bg") }) == "1: job 2 is not stopped");
        CHECK(fixture.run({ command("wait") }) == "ok: ");
        CHECK(fixture.run({ command("wait", { "x" }) })
              == "2: wait: 'x' is not the number of a job; usage: wait [JOB...]");
    }
}

TEST_CASE("commands.SourceEnvironment.reports")
{
    auto const mark = std::format("\n{}\n", VariablesMark);
    auto const report = [&](std::string_view before, std::string_view script, std::string_view after) {
        return std::format("{0}0\n{1}{0}{2}{0}{3}{0}end", mark, before, script, after);
    };
    using namespace std::string_view_literals;
    // A value with several lines, one that looks like a variable among them. What only describes the shell is
    // left out.
    CHECK(
        readScriptReport(report("A=1\0GONE=x\0PWD=/a\0_=x\0"sv, "text\n", "3\nA=2\nB=3\0PWD=/b\0_=y\0C=\0"sv),
                         VariableEnd::Nul)
        == ScriptReport { .output = "text\n",
                          .exitCode = 3,
                          .changes = { { .name = "A", .value = "2\nB=3" },
                                       { .name = "C", .value = "" },
                                       { .name = "GONE", .value = std::nullopt } } });
    // The marks in the output of the script are output.
    CHECK(readScriptReport(report("", std::format("a{}b", mark), "0\n"), VariableEnd::Nul)
          == ScriptReport { .output = std::format("a{}b", mark), .exitCode = 0, .changes = {} });
    CHECK(readScriptReport("A=1\n", VariableEnd::Nul) == std::nullopt);
    // As `set` of cmd.exe writes them.
    auto lines = std::string { report("A=1\nSAME=x\n", "", "0\nA=2\nmore\nSAME=x\n") };
    for (auto place = lines.find('\n'); place != std::string::npos; place = lines.find('\n', place + 2))
        lines.insert(place, 1, '\r');
    CHECK(
        readScriptReport(lines, VariableEnd::LineFeed)
        == ScriptReport { .output = "", .exitCode = 0, .changes = { { .name = "A", .value = "2\nmore" } } });
}

TEST_CASE("commands.Pipeline.sourceEnv")
{
    auto fixture = Fixture {};
    auto shell = NotingShell {};
    CHECK(fixture.run({ command("source-env", { "x.sh" }) })
          == "126: source-env: only the prompt has this command");
    fixture.promptCommands = &shell;
    CHECK(fixture.run({ command("source-env") }).starts_with("2: source-env: too few arguments"));
    CHECK(fixture.run({ command("source-env", { fixture.path("none.sh") }) })
          == std::format("1: source-env: there is no file '{}'", fixture.path("none.sh")));
    fixture.write("script.txt", "");
    CHECK(fixture.run({ command("source-env", { fixture.path("script.txt") }) })
          == std::format("1: source-env: '{}' is no script that can run here", fixture.path("script.txt")));

    if (Windows)
    {
        fixture.write("set.cmd", "@set ADDED=%1\r\n@set USERPROFILE=\r\n@echo said\r\n@exit /b 3\r\n");
        // The programs get the variables of this process, so the script removes one of those.
        REQUIRE(fixture.environment.setAndExport("USERPROFILE", "x"));
        CHECK(fixture.run({ command("source-env", { fixture.path("set.cmd"), "a" }) }).starts_with("3: "));
        CHECK(fixture.environment.get("ADDED") == "a");
        CHECK(fixture.environment.get("USERPROFILE") == std::nullopt);
        return;
    }
    // The fixture finds only the programs of the tests.
    auto const programs = fixture.environment.get("PATH").value_or("");
    REQUIRE(fixture.environment.setAndExport("PATH", programs + ":/usr/local/bin:/usr/bin:/bin"));
    // The programs get the variables of this process, so the script removes one of those.
    REQUIRE(fixture.environment.setAndExport("HOME", "/home"));
    REQUIRE(fixture.environment.setAndExport("KEPT", "it's"));
    fixture.write("it's set.sh",
                  "export LINES_OF='a\nB=2\n'\nexport \"FIRST=$1\" \"COUNT=$#\"\nunset HOME\n"
                  "HIDDEN=1\ncd /\necho said\n");
    CHECK(fixture.run({ command("source-env", { fixture.path("it's set.sh"), "a  b", "$HOME" }) })
          == "ok: said");
    CHECK(fixture.environment.get("LINES_OF") == "a\nB=2\n");
    CHECK(fixture.environment.get("FIRST") == "a  b");
    CHECK(fixture.environment.get("COUNT") == "2");
    CHECK(fixture.environment.get("KEPT") == "it's");
    for (auto const* const name: { "HOME", "HIDDEN", "B", "_", "__endo_name" })
    {
        CAPTURE(name);
        CHECK(fixture.environment.get(name) == std::nullopt);
    }
    // One that fails has set its variables all the same.
    fixture.write("fails.sh", "export FAILED=yes\nreturn 4\n");
    CHECK(fixture.run({ command("source-env", { fixture.path("fails.sh") }) })
          == std::format("4: source-env: '{0}' failed with exit code 4", fixture.path("fails.sh")));
    CHECK(fixture.environment.get("FAILED") == "yes");
    fixture.write("exits.sh", "export EXITED=yes\nexit 0\n");
    CHECK(fixture.run({ command("source-env", { fixture.path("exits.sh") }) })
              .contains("ended the shell it ran in"));
    CHECK(fixture.environment.get("EXITED") == std::nullopt);
}

TEST_CASE("commands.Pipeline.sourceEnvOfPowerShell")
{
    auto fixture = Fixture {};
    auto shell = NotingShell {};
    fixture.promptCommands = &shell;
    REQUIRE(fixture.environment.setAndExport("PATH", core::LiveEnvironment {}.get("PATH").value_or("")));
    fixture.write("it's set.ps1",
                  "$env:LINES_OF = \"a`nB=2\"\n$env:FIRST = $args[0]\n$env:COUNT = $args.Count\n"
                  "Write-Output 'said'\nexit 3\n");
    auto const result =
        fixture.run({ command("source-env", { fixture.path("it's set.ps1"), "a  b", "$HOME" }) });
    if (result.starts_with("127: "))
        SKIP("there is no PowerShell");
    CHECK(result.starts_with("3: "));
    CHECK(fixture.read("output").contains("said"));
    CHECK(fixture.environment.get("LINES_OF") == "a\nB=2");
    CHECK(fixture.environment.get("FIRST") == "a  b");
    CHECK(fixture.environment.get("COUNT") == "2");
}

TEST_CASE("commands.Pipeline.backgroundThatDoesNotStart")
{
    // As for a program that was built for another processor. The threads that wait can outlive the test.
    static auto manager = endo::platform::testing::MockProcessManager {};
    for (auto const working: { 0, 1 })
    {
        manager.onSpawn([working, spawned = 0](auto const&) mutable
                            -> std::expected<core::platform::ProcessId, core::platform::PlatformError> {
            if (++spawned > working)
                return std::unexpected(core::platform::PlatformError::ExecFailed);
            return static_cast<core::platform::ProcessId>(spawned);
        });
        auto fixture = Fixture {};
        auto jobs = Jobs { manager, nullptr };
        fixture.jobs = &jobs;
        CHECK(fixture.run(Pipeline { .stages = { program({ "x" }), program({ "copy" }) },
                                     .placement = Placement::Background })
              == "126: cannot start 'P': exec failed");
        // What has started runs on as a job.
        CHECK(jobs.list().size() == static_cast<std::size_t>(working));
    }
}

TEST_CASE("commands.Pipeline.variables.everyStage")
{
    auto fixture = Fixture {};
    auto const variable = Texts { "variable", "ENDO_TEST" };
    CHECK(fixture.run(Pipeline {
              .variables = { { "ENDO_TEST", "1" } },
              .stages = { program(variable, { { .target = fixture.path("first") } }), program(variable) },
              .mode = OutputMode::Capture })
          == "ok: 1");
    CHECK(fixture.read("first") == "1");
}
