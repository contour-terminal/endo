// SPDX-License-Identifier: Apache-2.0
#include <shell/Shell.hpp>
#include <shell/SixelCapability.hpp>
#include <shell/TTY.hpp>
#include <shell/engine/EngineCommand.hpp>
#include <shell/engine/TerminalDisplay.hpp>
#include <shell/output/TableOutput.hpp>
#include <shell/ui/RichConsoleReport.hpp>
#include <shell/ui/SyntaxHighlighter.hpp>

#include <core/platform/Types.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>
#include <core/testing/ScopedTempDir.hpp>
#include <core/tui/Theme.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <ctime>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <commands/TestServices.hpp>
#include <platform/PosixCompat.hpp>

using namespace endo;
using core::platform::NativeHandle;

namespace
{

/// What a file contains.
std::string contentOf(std::filesystem::path const& path)
{
    auto stream = std::ifstream { path, std::ios::binary };
    return { std::istreambuf_iterator<char> { stream }, {} };
}

/// A file that is open as long as this lives.
class OpenFile
{
  public:
    OpenFile(std::filesystem::path const& path, int flags):
        _handle { commands::testing::nativeProcesses().openFile(path, flags).value() }
    {
    }

    ~OpenFile() { commands::testing::nativeProcesses().closeHandle(_handle); }

    OpenFile(OpenFile const&) = delete;
    OpenFile(OpenFile&&) = delete;
    OpenFile& operator=(OpenFile const&) = delete;
    OpenFile& operator=(OpenFile&&) = delete;

    [[nodiscard]] NativeHandle handle() const noexcept { return _handle; }

  private:
    NativeHandle _handle;
};

/// A terminal of 80 columns whose input is a file, and whose output can be one.
class Streams final: public TTY
{
  public:
    Streams(NativeHandle input, NativeHandle output): _input { input }, _output { output } {}

    [[nodiscard]] NativeHandle inputFd() const noexcept override { return _input; }

    [[nodiscard]] NativeHandle outputFd() const noexcept override { return _output; }

    [[nodiscard]] NativeHandle errorFd() const noexcept override { return _output; }

    [[nodiscard]] bool isTerminal() const noexcept override { return core::platform::isTerminal(_output); }

    [[nodiscard]] std::expected<TerminalSize, ShellError> getSize() const override
    {
        return TerminalSize { .rows = 25, .cols = 80 };
    }

    void setRawMode() override {}

    void restoreMode() override {}

    void setEchoEnabled(bool /*enabled*/) override {}

    [[nodiscard]] std::optional<char> readCharWithTimeout(std::chrono::milliseconds /*timeout*/) override
    {
        return std::nullopt;
    }

    void writeToStdout(std::string_view text) const override { REQUIRE(wasWritten(text)); }

    void writeToStderr(std::string_view text) const override { REQUIRE(wasWritten(text)); }

    [[nodiscard]] bool isStderrTerminal() const noexcept override { return isTerminal(); }

    void writeToStdin(std::string_view /*text*/) const override {}

  private:
    [[nodiscard]] bool wasWritten(std::string_view text) const
    {
        return platform::writeAll(_output, text) == platform::WriteResult::Complete;
    }

    NativeHandle _input;
    NativeHandle _output;
};

/// Where the output goes.
enum class Output : std::uint8_t
{
    Terminal,
    File,
};

/// Runs something with a terminal.
/// @param run Gets the terminal.
/// @param lines What can be read from it.
/// @return What was written to it.
template <typename Run>
std::string outputOf(Output output, std::string_view lines, Run const& run)
{
    auto const directory = core::testing::ScopedTempDir { "endo_display" };
    std::ofstream { directory / "input" } << lines;
    std::ofstream { directory / "output" } << "";
    auto const input = OpenFile { directory / "input", O_RDONLY };
    if (output == Output::File)
    {
        {
            auto const file = OpenFile { directory / "output", O_WRONLY | O_APPEND };
            auto streams = Streams { input.handle(), file.handle() };
            run(streams);
        }
        return contentOf(directory / "output");
    }
    auto terminal = TestPTY {};
    auto streams = Streams { input.handle(), terminal.outputFd() };
    run(streams);
    return terminal.output();
}

/// @return Whether the system calls the terminal of the tests one. On Windows, it is a pipe.
bool isTestTerminalOne()
{
    auto const terminal = TestPTY {};
    return core::platform::isTerminal(terminal.outputFd());
}

/// Lets this process be in UTC, as long as it exists. A terminal gets the times of the reader's zone, but
/// today's shell shows UTC. On Windows no output of these tests is a terminal, so there it is not needed.
class InUtc
{
  public:
    InUtc()
    {
#if !defined(_WIN32)
        if (auto const* const zone = std::getenv("TZ"); zone != nullptr)
            _before = zone;
        set("UTC");
#endif
    }

    InUtc(InUtc const&) = delete;
    InUtc(InUtc&&) = delete;
    InUtc& operator=(InUtc const&) = delete;
    InUtc& operator=(InUtc&&) = delete;

    ~InUtc()
    {
#if !defined(_WIN32)
        set(_before ? _before->c_str() : nullptr);
#endif
    }

#if !defined(_WIN32)
  private:
    /// @param zone The time zone; null for that of the system.
    static void set(char const* zone)
    {
        std::ignore = zone != nullptr ? ::setenv("TZ", zone, 1) : ::unsetenv("TZ");
        ::tzset();
    }

    std::optional<std::string> _before; ///< What TZ was.
#endif
};

/// What today's shell shows after some lines that are entered together.
std::string shownByShell(Output output, std::string const& lines)
{
    return outputOf(output, "", [&](TTY& tty) {
        auto environment = core::platform::testing::TestProcessEnvironment {};
        auto directory = core::platform::testing::TestWorkingDirectory {};
        auto shell = Shell { tty, environment, directory };
        shell.setSixelCapability(std::make_unique<StaticSixelCapability>(false));
        CHECK(shell.execute(lines) == 0);
    });
}

/// A tree that shows a value.
/// @param type The number of its type in the table here.
/// @param value The value.
std::string treeShowing(int type, std::string_view value)
{
    return std::format(
        R"((tree 4 "" session "session:show"
  (types (0 i64) (1 unit) (2 str) (3 (list 0)) (4 (var 0)) (5 (fun 4 1)) (6 f64) (7 bool)
    (8 (named "builtin" "Markdown")) (9 (fun 2 8)) (10 (named "session:show" "Row" 0)) (11 (list 10))
    (12 (tuple 0 2)) (13 (list 12)) (14 (option 0)) (15 (list 14))
    (16 (named "builtin" "FileInfo")) (17 (list 16)) (18 (result 17 2)) (19 (fun 2 18))
    (20 (named "builtin" "Size")) (21 (named "builtin" "FileMode")) (22 (named "builtin" "DateTime")))
  (uses
    (record "builtin" "DateTime" 0
      (field "year" 0) (field "month" 0) (field "day" 0) (field "hour" 0) (field "minute" 0) (field "second" 0)
      (field "epoch" 0))
    (record "builtin" "FileInfo" 0
      (field "name" 2) (field "size" 20) (field "mode" 21) (field "mtime" 22) (field "isDir" 7)
      (field "isSymlink" 7) (field "target" 2) (field "path" 2))
    (record "builtin" "FileMode" 0 (field "bits" 0))
    (record "builtin" "Markdown" 0 (field "content" 2))
    (record "builtin" "Size" 0 (field "bytes" 0))
    (builtin "Prompt.show" (type 5) (arity 1) (generics ()))
    (builtin "ls" (type 19) (arity 1) (generics))
    (builtin "markdown" (type 9) (arity 1) (generics)))
  (record "session:show" "Row" 1 (field "name" 2) (field "ratio" 6) (field "good" 7))
  (main (notChecked) (cleanup) {}))
)",
        value.starts_with("(match")
            ? std::string { value }
            : std::format(
                  R"((callDirect (builtin "Prompt.show") 1 @1:1-1:9 (typeArgs {}) {}))", type, value));
}

/// What `endo --engine=isoline` shows for such a tree.
std::string shownByEngine(Output output, std::string const& tree)
{
    auto const directory = core::testing::ScopedTempDir { "endo_tree" };
    std::ofstream { directory / "show.tree" } << tree;
    return outputOf(output, "", [&](TTY& tty) {
        CHECK(engine::runFile(tty, (directory / "show.tree").string(), {}) == 0);
    });
}

/// A value that the prompt shows.
struct ShownValue
{
    std::string_view name;
    std::string tree;        ///< Shows it.
    std::string_view plain;  ///< What goes to a file.
    std::string_view framed; ///< What a terminal shows, without the codes for colors.
};

std::vector<ShownValue> shownValues()
{
    return {
        { .name = "text",
          .tree = treeShowing(2, R"((string "a b" 2 @1:1-1:9))"),
          .plain = "\"a b\"\n",
          .framed = "\"a b\"\n" },
        { .name = "number",
          .tree = treeShowing(0, "(int 42 0 @1:1-1:9)"),
          .plain = "42\n",
          .framed = "42\n" },
        { .name = "bool",
          .tree = treeShowing(7, "(bool true 7 @1:1-1:9)"),
          .plain = "true\n",
          .framed = "true\n" },
        { .name = "list",
          .tree = treeShowing(3, "(list 3 @1:1-1:9 (int 1 0 @1:1-1:9) (int 2 0 @1:1-1:9))"),
          .plain = "[1; 2]\n",
          .framed = "[1; 2]\n" },
        { .name = "options",
          .tree = treeShowing(15, R"((list 15 @1:1-1:9 (case "Some" 14 @1:1-1:9 (int 1 0 @1:1-1:9))))"),
          .plain = "[Some 1]\n",
          .framed = "[Some 1]\n" },
        { .name = "tuples",
          .tree = treeShowing(13, R"((list 13 @1:1-1:9
            (tuple 12 @1:1-1:9 (int 1 0 @1:1-1:9) (string "a" 2 @1:1-1:9))
            (tuple 12 @1:1-1:9 (int 22 0 @1:1-1:9) (string "b" 2 @1:1-1:9))))"),
          .plain = " 1  2\n"
                   " 1  a\n"
                   "22  b\n",
          .framed = "╭────┬───╮\n"
                    "│  1 │ 2 │\n"
                    "├────┼───┤\n"
                    "│  1 │ a │\n"
                    "│ 22 │ b │\n"
                    "╰────┴───╯\n" },
        { .name = "records",
          .tree = treeShowing(11, R"((list 11 @1:1-1:9
            (record ("name" "ratio" "good") 10 @1:1-1:9
              (string "A" 2 @1:1-1:9) (float 0.25 6 @1:1-1:9) (bool true 7 @1:1-1:9))
            (record ("name" "ratio" "good") 10 @1:1-1:9
              (string "B\u{e4}r" 2 @1:1-1:9) (float 1000.0 6 @1:1-1:9) (bool false 7 @1:1-1:9))))"),
          .plain = "name   ratio  good \n"
                   "A        0.2  true \n"
                   "B\u00e4r   1000.0  false\n",
          .framed = "╭──────┬────────┬───────╮\n"
                    "│ name │  ratio │ good  │\n"
                    "├──────┼────────┼───────┤\n"
                    "│ A    │    0.2 │ true  │\n"
                    "│ B\u00e4r  │ 1000.0 │ false │\n"
                    "╰──────┴────────┴───────╯\n" },
    };
}

/// A tree that shows rendered Markdown.
std::string treeShowingTitle()
{
    return treeShowing(8, R"((callDirect (builtin "markdown") 8 @1:1-1:9 (typeArgs)
            (string "# Title" 2 @1:1-1:9)))");
}

/// A tree that shows the files of a folder.
std::string treeListing(std::string const& folder)
{
    return treeShowing(17,
                       std::format(R"((match 1 @1:1-1:9
            (callDirect (builtin "ls") 18 @1:1-1:9 (typeArgs) (string "{}" 2 @1:1-1:9))
            (arm (case "Ok" 18 @1:1-1:9 (bind 0 "files" 17 @1:1-1:9))
              (callDirect (builtin "Prompt.show") 1 @1:1-1:9 (typeArgs 17) (local 0 17 @1:1-1:9)))
            (arm (case "Error" 18 @1:1-1:9 (bind 1 "why" 2 @1:1-1:9))
              (callDirect (builtin "Prompt.show") 1 @1:1-1:9 (typeArgs 2) (local 1 2 @1:1-1:9)))))",
                                   folder));
}

/// A folder with a hidden file, another one and a folder.
class Listing
{
  public:
    Listing()
    {
        std::filesystem::create_directory(_directory / "folder");
        std::ofstream { _directory / "file.txt" } << "text";
        std::ofstream { _directory / ".hidden" } << std::string(2000, 'x');
    }

    [[nodiscard]] std::string folder() const { return _directory.path().generic_string(); }

  private:
    core::testing::ScopedTempDir _directory { "endo_listing" };
};

/// @return A text without the codes for colors and links, and with line feeds only.
std::string withoutCodes(std::string const& text)
{
    static auto const codes = std::regex { "\033\\[[0-9;:]*m|\033\\]8;[^\033]*\033\\\\|\r" };
    return std::regex_replace(text, codes, "");
}

/// Keeps what is written.
class NotingHost final: public runtime::Host
{
  public:
    [[nodiscard]] platform::WriteResult write(runtime::Stream stream, std::string_view text) noexcept override
    {
        (stream == runtime::Stream::Error ? errors : output) += text;
        return platform::WriteResult::Complete;
    }

    [[nodiscard]] platform::WriteResult flush() noexcept override { return platform::WriteResult::Complete; }

    [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override { return runtime::CtrlC::NotPressed; }

    std::string output;
    std::string errors;
};

/// What the prompt shows of a diagnostic.
std::string shown(frontend::Diagnostic const& diagnostic, std::string_view source, LineColors const& colors)
{
    auto host = NotingHost {};
    auto messages = engine::TerminalMessages { host, colors };
    messages.show(diagnostic, source);
    CHECK(host.output.empty());
    return host.errors;
}

/// What is underlined in a line, by the place that a diagnostic gives.
/// @param column The first character, counted from 1.
/// @param end One past the last character.
std::string underlinedIn(std::string_view line, std::uint32_t column, std::uint32_t end)
{
    auto const all = shown({ .message = "wrong",
                             .file = {},
                             .range = { .line = 1, .column = column, .endLine = 1, .endColumn = end },
                             .hint = {} },
                           line,
                           &highlightColors);
    constexpr auto Start = std::string_view { "\033[1;4:3m\033[58:2:" };
    auto result = std::string {};
    auto rest = std::string_view { all };
    for (auto at = rest.find(Start); at != std::string_view::npos; at = rest.find(Start))
    {
        rest.remove_prefix(at + Start.size());
        rest.remove_prefix(rest.find('m') + 1);
        result += rest.substr(0, rest.find("\033[m"));
    }
    return result;
}

} // namespace

TEST_CASE("engine.TerminalDisplay.look")
{
    auto const isTerminal = isTestTerminalOne();
    for (auto const& row: shownValues())
    {
        INFO(row.name);
        CHECK(shownByEngine(Output::File, row.tree) == row.plain);
        CHECK(withoutCodes(shownByEngine(Output::Terminal, row.tree))
              == (isTerminal ? row.framed : row.plain));
    }
    // Borders are dim, names of columns are bold.
    if (isTerminal)
        CHECK(shownByEngine(Output::Terminal, shownValues().back().tree)
                  .contains("\033[2m│\033[0m \033[1mname\033[0m \033[2m│\033[0m"));

    // In a terminal it is rendered, and goes to the standard output of the process.
    CHECK(shownByEngine(Output::File, treeShowingTitle()) == "# Title\n");
}

TEST_CASE("engine.TerminalDisplay.files")
{
    auto const listing = Listing {};
    // Size, rights and time are as they are; the runtime tests them.
    auto const plain = shownByEngine(Output::File, treeListing(listing.folder()));
    INFO(plain);
    CHECK(plain.starts_with("name        size  mode "));
    CHECK(plain.contains("\n.hidden   1.9 KB  "));
    CHECK(plain.contains("\nfile.txt    4 B   "));
    CHECK(plain.contains("\nfolder/ "));
    CHECK_FALSE(plain.contains('\033'));

    if (!isTestTerminalOne())
        return;
    auto const framed = shownByEngine(Output::Terminal, treeListing(listing.folder()));
    INFO(framed);
    CHECK(framed.contains("/file.txt\033\\"));
    auto const text = withoutCodes(framed);
    CHECK(text.contains("\n│ \uF0F6 file.txt │   4 B  │ "));
    CHECK(text.contains(" folder/  │"));
}

TEST_CASE("engine.TerminalDisplay.sameAsShell")
{
    auto const zone = InUtc {};
    auto const listing = Listing {};
    /// What today's shell shows these values for.
    auto const lines = std::map<std::string_view, std::string> {
        { "text", "let s = \"a b\"\ns\n" },
        { "number", "42\n" },
        { "bool", "let b = true\nb\n" },
        { "list", "[1; 2]\n" },
        { "options", "[Some 1]\n" },
        { "tuples", "[(1, \"a\"); (22, \"b\")]\n" },
        { "records",
          "type Row = { name: string; ratio: float; good: bool }\n"
          "[{ name = \"A\"; ratio = 0.25; good = true }; { name = \"B\u00e4r\"; ratio = 1000.0; "
          "good = false "
          "}]\n" },
    };
    for (auto const output: { Output::Terminal, Output::File })
    {
        for (auto const& row: shownValues())
        {
            INFO((output == Output::Terminal ? "terminal: " : "file: ") << row.name);
            CHECK(shownByEngine(output, row.tree) == shownByShell(output, lines.at(row.name)));
        }
        CHECK(shownByEngine(output, treeListing(listing.folder()))
              == shownByShell(output, std::format("ls {}\n", listing.folder())));
    }

    // Rendered Markdown always goes to the standard output of the process.
    CHECK(shownByEngine(Output::File, treeShowingTitle())
          == shownByShell(Output::File, "let m = markdown \"# Title\"\nm\n"));
}

TEST_CASE("engine.runLines.showsMistakes")
{
    auto const shown = outputOf(Output::File, "let = 1\n", [](TTY& tty) {
        auto* const handler = std::signal(SIGINT, SIG_DFL);
        CHECK(engine::runLines(tty) == 1);
        std::signal(SIGINT, handler);
    });
    INFO(shown);
    CHECK(shown.starts_with("error: "));
    CHECK(shown.contains("\n --> stdin:1:"));
    CHECK(shown.contains("\n1 | let = 1\n"));
    CHECK_FALSE(shown.contains('\033'));
}

TEST_CASE("engine.TerminalMessages.sameAsShell")
{
    using CoreVM::FilePos;
    constexpr auto Source = std::string_view { "let a = 1\nlet x = \"text\" + 1\n" };
    auto const diagnostic = frontend::Diagnostic {
        .severity = frontend::Severity::Warning,
        .message = "these do not fit",
        .file = "a.endo",
        .range = { .line = 2, .column = 9, .endLine = 2, .endColumn = 15 },
        .hint = "use a text",
    };
    auto const message =
        CoreVM::diagnostics::Message { CoreVM::diagnostics::Type::Warning,
                                       { "a.endo", FilePos { 2, 9, 0 }, FilePos { 2, 15, 0 } },
                                       "these do not fit",
                                       { "use a text" },
                                       "let x = \"text\" + 1" };
    CHECK(shown(diagnostic, Source, {}) == formatDiagnostic(message, false) + "\n");
    CHECK(shown(diagnostic, Source, &highlightColors) == formatDiagnostic(message, true) + "\n");
}

TEST_CASE("engine.TerminalMessages.look")
{
    auto diagnostic = frontend::Diagnostic {
        .severity = frontend::Severity::Warning,
        .message = "these do not fit",
        .file = "a.endo",
        .range = { .line = 2, .column = 9, .endLine = 2, .endColumn = 15 },
        .hint = "use a text",
    };
    constexpr auto Source = std::string_view { "let a = 1\nlet x = \"text\" + 1\n" };
    CHECK(shown(diagnostic, Source, {})
          == "warning: these do not fit\n"
             " --> a.endo:2:9\n"
             "  |\n"
             "2 | let x = \"text\" + 1\n"
             "  |         ~~~~~~\n"
             "  |\n"
             "  = hint: use a text\n");
    CHECK(underlinedIn("let x = \"text\" + 1", 9, 15) == "\"text\"");

    // The colors of the line are those that were asked for, and that of the label tells the weight.
    auto const firstOnly = [](std::string_view /*line*/) {
        return std::vector { core::tui::RgbColor { .r = 1, .g = 2, .b = 3 } };
    };
    auto const& theme = core::tui::currentTheme().colors;
    using frontend::Severity;
    for (auto const& [severity, label, color]: { std::tuple { Severity::Error, "error", theme.error },
                                                 std::tuple { Severity::Warning, "warning", theme.warning },
                                                 std::tuple { Severity::Note, "note", theme.info } })
    {
        CAPTURE(label);
        diagnostic.severity = severity;
        auto const all = shown(diagnostic, Source, firstOnly);
        CHECK(
            all.starts_with(std::format("\033[1m\033[38;2;{};{};{}m{}: \033[m\033[1mthese do not fit\033[m\n",
                                        color.r,
                                        color.g,
                                        color.b,
                                        label)));
        CHECK(all.contains("\033[38;2;1;2;3ml\033[met x = "));
    }
}

TEST_CASE("engine.TerminalMessages.behindTheLine")
{
    auto const diagnostic = frontend::Diagnostic {
        .message = "a value is missing",
        .file = "a.endo",
        .range = { .line = 1, .column = 8, .endLine = 1, .endColumn = 8 },
        .hint = {},
    };
    CHECK(shown(diagnostic, "let x =", {})
          == "error: a value is missing\n"
             " --> a.endo:1:8\n"
             "  |\n"
             "1 | let x =\n"
             "  |        ~\n"
             "  |\n");
    // With colors, a blank is underlined.
    CHECK(shown(diagnostic, "let x =", &highlightColors).contains("m \033[m\n"));
    // Without the source there is only the place.
    CHECK(shown(diagnostic, "", {}) == "error: a value is missing\n --> a.endo:1:8\n");
}

TEST_CASE("engine.TerminalMessages.underlinesWholeClusters")
{
    // Columns count characters, and what a terminal draws in one piece can have several.
    CHECK(underlinedIn("\"e\u0301\" + 1", 8, 9) == "1");
    CHECK(underlinedIn("\"e\u0301\" + 1", 1, 5) == "\"e\u0301\"");
    CHECK(underlinedIn("\"\U0001F468\u200D\U0001F469\u200D\U0001F467\" + 1", 11, 12) == "1");
    CHECK(underlinedIn("\"\u6F22\" + 1", 7, 8) == "1");
    CHECK(underlinedIn("\"\u6F22\" + 1", 2, 3) == "\u6F22");
    CHECK(underlinedIn("\"e\u0301\" +", 7, 7) == " ");
}

TEST_CASE("engine.TerminalMessages.steersNoTerminal")
{
    constexpr auto Text = std::string_view { "cannot read x\033]0;evil\007\r\nit was leaving with:\n\tno" };
    constexpr auto Cleaned =
        std::string_view { "cannot read x\uFFFD]0;evil\uFFFD\uFFFD\nit was leaving with:\n\tno" };

    auto host = NotingHost {};
    engine::TerminalMessages { host, {} }.show(Text);
    CHECK(host.errors == std::format("{}\n", Cleaned));

    CHECK(shown({ .message = std::string { Text }, .file = {}, .range = {}, .hint = {} }, "", {})
          == std::format("error: {}\n", Cleaned));
}

TEST_CASE("engine.TerminalMessages.fileWithoutPlace")
{
    CHECK(shown({ .message = "cannot be read", .file = "a.endo", .range = {}, .hint = {} }, "", {})
          == "error: cannot be read\n --> a.endo\n");
}

TEST_CASE("engine.TerminalDisplay.tableSteersNoTerminal")
{
    auto const table =
        Table { .columns = { { .name = "na\033me" }, { .name = "text" } },
                .rows = { { .cells = { "x\033]0;evil\007", "a\nb" },
                            .file = TableFile {
                                .path = "/x\033]0;evil\007", .target = "y\033[2J", .isSymlink = true } } } };
    auto const write = [&](TTY& tty) {
        CHECK(writeTable(tty, tty.outputFd(), table, {}) == platform::WriteResult::Complete);
    };
    auto const onTerminal = outputOf(Output::Terminal, "", write);
    INFO(onTerminal);
    if (isTestTerminalOne())
    {
        CHECK(onTerminal.contains("na\uFFFDme"));
        CHECK(onTerminal.contains("x\uFFFD]0;evil\uFFFD -> y\uFFFD[2J"));
        CHECK(onTerminal.contains("a\uFFFDb"));
        CHECK_FALSE(onTerminal.contains("\033]0;"));
        CHECK_FALSE(onTerminal.contains("\033[2J"));
    }

    // Whoever reads a file or pipe gets what is there.
    auto const inFile = outputOf(Output::File, "", write);
    CHECK(inFile.contains("x\033]0;evil\007 -> y\033[2J"));
    CHECK(inFile.contains("a\nb"));
}
