// SPDX-License-Identifier: Apache-2.0

/// @file WasmCommand_test.cpp
/// WebAssembly files as commands of the program endo. Keys and jobs are tested by
/// scripts/check-interactive-shell.py and test-endo-ctrl-c.

#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/PathUtils.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fcntl.h>

#include <platform/PosixCompat.hpp>
#include <platform/Process.hpp>
#include <wasi/TestPrograms.hpp>

using namespace endo;
using namespace std::string_literals;

namespace
{

/// What endo did.
struct Outcome
{
    int exitCode = 0;
    std::string output;
    std::string errors;
};

platform::ProcessManager& nativeProcesses()
{
#if defined(_WIN32)
    return platform::WindowsProcessManager::instance();
#else
    return platform::PosixProcessManager::instance();
#endif
}

/// A folder with programs, in which endo runs with a home of its own.
class Folder
{
  public:
    Folder()
    {
        wasi::testing::writeProgram(path("tool.wasm"), wasi::testing::toolText());
        std::filesystem::create_directory(path("home"));
        write("in.txt", "one\ntwo\n");
    }

    [[nodiscard]] std::filesystem::path path(std::string_view name) const { return _directory / name; }

    void write(std::string_view name, std::string_view content) const
    {
        REQUIRE(core::platform::NativeFileSystem::instance().writeFile(path(name), content));
    }

    [[nodiscard]] std::string read(std::string_view name) const
    {
        auto text = core::platform::NativeFileSystem::instance().readFile(path(name)).value_or("(no file)");
        std::erase(text, '\r');
        return text;
    }

    /// Runs endo, whose standard input is `in.txt`.
    [[nodiscard]] Outcome endo(std::vector<std::string> arguments) const
    {
        auto& processes = nativeProcesses();
        auto const input = processes.openFile(path("in.txt"), O_RDONLY);
        auto const output = processes.openFile(path("stdout"), O_WRONLY | O_CREAT | O_TRUNC);
        auto const errors = processes.openFile(path("stderr"), O_WRONLY | O_CREAT | O_TRUNC);
        REQUIRE((input && output && errors));
        auto config = platform::SpawnConfig {};
        config.program = ENDO_PROGRAM;
        config.arguments = std::move(arguments);
        config.stdinFd = *input;
        config.stdoutFd = *output;
        config.stderrFd = *errors;
        auto const home = path("home").string();
        config.environmentOverlay = { { "HOME", home },
                                      { "USERPROFILE", home },
                                      { "XDG_CONFIG_HOME", home },
                                      { "LOCALAPPDATA", home },
                                      { "ENDO_TEST_SECRET", "hidden" } };
        auto const process = processes.spawn(config);
        for (auto const handle: { *input, *output, *errors })
            processes.closeHandle(handle);
        REQUIRE(process);
        auto const ending = processes.wait(*process);
        REQUIRE(ending);
        REQUIRE_FALSE(ending->signaled);
        return { .exitCode = ending->exitCode, .output = read("stdout"), .errors = read("stderr") };
    }

    /// Runs lines as the shell does, in this folder.
    [[nodiscard]] Outcome shell(std::string_view line) const
    {
        auto const folder = core::platform::normalizePath(path(""));
        return endo({ "-c", std::format("cd \"{}\"; {}", folder, line) });
    }

  private:
    core::testing::ScopedTempDir _directory { "endo_wasi" };
};

} // namespace

TEST_CASE("wasi.command.arguments_streams_and_exit_code")
{
    struct Row
    {
        std::string_view line;
        int exitCode = 0;
        std::string_view output;
        std::string_view errors; ///< Has to be in it; if empty, nothing may be.
    };

    auto const folder = Folder {};
    folder.write("a.txt", "inside\n");
    for (auto const& [line, exitCode, output, errors]: {
             Row { .line = R"(./tool.wasm args "a b" --dir "" -h)",
                   .output = "tool.wasm\nargs\na b\n--dir\n\n-h\n" },
             Row { .line = "./tool.wasm copy", .output = "one\ntwo\n" },
             Row { .line = "echo hello | ./tool.wasm copy | ./tool.wasm copy", .output = "hello\n" },
             Row { .line = "./tool.wasm copy < a.txt > out.txt; cat out.txt", .output = "inside\n" },
             Row { .line = "./tool.wasm file a.txt 2> errors.txt", .exitCode = 1 },
             Row { .line = "./tool.wasm status 42", .exitCode = 42 },
             Row { .line = "./tool.wasm trap", .exitCode = 134, .errors = "./tool.wasm: trap: " },
             Row { .line = "timeout 200 ./tool.wasm status 7", .exitCode = 7 },
             Row { .line = R"(println (exec "./tool.wasm" ["args"; "x"]))",
                   .output = "tool.wasm\nargs\nx\nOk ()\n" },
         })
    {
        CAPTURE(line);
        auto const outcome = folder.shell(line);
        CAPTURE(outcome.errors);
        CHECK(outcome.exitCode == exitCode);
        CHECK(outcome.output == output);
        CHECK((errors.empty() ? outcome.errors.empty() : outcome.errors.contains(errors)));
    }
    CHECK(folder.read("errors.txt")
          == "tool: no folder is granted\n"
             "endo: './tool.wasm' may not use any folder; to allow it, run: endo wasm run --dir . "
             "./tool.wasm\n");
}

TEST_CASE("wasi.command.in_the_path")
{
    auto const folder = Folder {};
    auto const program = core::platform::normalizePath(folder.path("tool.wasm"));
    auto const outcome = folder.shell(std::format(R"(Env.set "PATH" "{}"; which tool.wasm; tool.wasm args)",
                                                  core::platform::normalizePath(folder.path(""))));
    CAPTURE(outcome.errors);
    CHECK(outcome.exitCode == 0);
    CHECK(outcome.output.contains(program));
    CHECK(outcome.output.ends_with("tool.wasm\nargs\n"));
}

TEST_CASE("wasi.command.environment")
{
    auto const folder = Folder {};
    CHECK(folder.shell("./tool.wasm env").output.empty());
    // Written for this command, so it is meant for it.
    CHECK(folder.shell(R"(& { A = "1"; B = "x y" } ./tool.wasm env)").output == "A=1\nB=x y\n");
    auto const tool = folder.path("tool.wasm").string();
    CHECK(folder.endo({ "wasm", "run", "--env", "ENDO_TEST_SECRET", "--env=C=3", tool, "env" }).output
          == "ENDO_TEST_SECRET=hidden\nC=3\n");
}

TEST_CASE("wasi.command.folders")
{
    auto const folder = Folder {};
    std::filesystem::create_directory(folder.path("data"));
    std::filesystem::create_directory(folder.path("data/inner"));
    folder.write("data/a.txt", "inside\n");
    auto const tool = folder.path("tool.wasm").string();
    auto const granted = folder.path("data").string();

    auto const none = folder.endo({ "wasm", "run", tool, "file", "a.txt" });
    CHECK(none.exitCode == 1);
    CHECK(none.errors.contains("endo wasm run --dir . "));

    for (auto const* const option: { "--dir", "--read-only-dir" })
        CHECK(folder.endo({ "wasm", "run", option, granted, tool, "file", "a.txt" }).output == "inside\n");

    auto const missing = folder.endo({ "wasm", "run", "--dir", granted, tool, "file", "none.txt" });
    CHECK(missing.exitCode == 1);
    CHECK(missing.errors == "tool: cannot open the file\n");

    // Nothing above the folder.
    auto const outside =
        folder.endo({ "wasm", "run", "--dir", folder.path("data/inner").string(), tool, "file", "../a.txt" });
    CHECK(outside.exitCode == 1);
    CHECK(outside.output.empty());

    // The home directory has the key of Isoline in it.
    auto const home =
        folder.endo({ "wasm", "run", "--dir", folder.path("home").string(), tool, "file", "x" });
    CHECK(home.exitCode == 125);
    CHECK(home.errors.contains("it contains the key directory"));
}

TEST_CASE("wasi.command.other_files")
{
    struct Row
    {
        std::string_view name;
        std::string_view text;
        int exitCode;
        std::string_view errors;
    };

    auto const folder = Folder {};
    for (auto const& [name, text, exitCode, errors]: {
             Row { .name = "p1.wasm",
                   .text = wasi::testing::Preview1,
                   .exitCode = 126,
                   .errors = "it is made for WASI 0.1 (wasip1), and endo has WASI 0.3 only" },
             Row { .name = "p2.wasm",
                   .text = wasi::testing::Preview2,
                   .exitCode = 126,
                   .errors = "it is made for WASI 0.2 (wasip2), and endo has WASI 0.3 only" },
             Row { .name = "imports.wasm",
                   .text = R"((module (import "env" "f" (func))))",
                   .exitCode = 126,
                   .errors = "import `env.f` is not provided" },
             Row { .name = "library.wasm", .text = "(component)", .exitCode = 126, .errors = "wasi:cli/run" },
             Row { .name = "invalid.wasm",
                   .text = "(module (func (export \"_start\") (i32.const 1)))",
                   .exitCode = 126,
                   .errors = "invalid.wasm: error: " },
             Row { .name = "module.wasm",
                   .text = "(module (func (export \"_start\")))",
                   .exitCode = 0,
                   .errors = "" },
             // The name does not matter.
             Row { .name = "module",
                   .text = "(module (func (export \"_start\")))",
                   .exitCode = 0,
                   .errors = "" },
         })
    {
        CAPTURE(name);
        wasi::testing::writeProgram(folder.path(name), text);
        auto const outcome = folder.shell(std::format("./{}", name));
        CAPTURE(outcome.errors);
        CHECK(outcome.exitCode == exitCode);
        CHECK(outcome.errors.contains(errors));
    }

    folder.write("text.wasm", "(module)");
    auto const text = folder.endo({ "wasm", "run", folder.path("text.wasm").string() });
    CHECK(text.exitCode == 126);
    CHECK(text.errors.contains("it is not a WebAssembly file"));
    CHECK(folder.endo({ "wasm", "run", folder.path("none.wasm").string() }).exitCode == 127);
    auto const wrong = folder.endo({ "wasm", "run", "--all", "x" });
    CHECK(wrong.exitCode == 125);
    CHECK(wrong.errors
          == "endo: wasm: unknown option '--all'\nTry 'endo wasm --help' for more information.\n");
    CHECK(folder.endo({ "wasm", "--help" }).output.starts_with("Usage: endo wasm run "));
}

#if !defined(_WIN32)
TEST_CASE("wasi.command.has_to_be_executable")
{
    auto const folder = Folder {};
    REQUIRE(core::platform::NativeFileSystem::instance().setPermissions(folder.path("tool.wasm"),
                                                                        std::filesystem::perms { 0644 }));
    auto const outcome = folder.shell("./tool.wasm args");
    CHECK(outcome.exitCode == 126);
    CHECK(outcome.errors.contains("it is not a program"));
}
#endif
