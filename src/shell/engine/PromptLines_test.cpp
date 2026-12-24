// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/Engine.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/TestSurroundings.hpp>

#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <expected>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <frontend/prompt/PromptFeed.hpp>
#include <frontend/prompt/PromptTypes.hpp>
#include <typedtree/Tree.hpp>

using namespace endo::engine;
using namespace endo::engine::testing;
using endo::frontend::Diagnostic;
using endo::frontend::InputStatus;
using endo::frontend::Layer;
using endo::frontend::PartEnd;
using endo::frontend::PromptPart;
using endo::typedtree::Tree;

namespace
{

Diagnostic mistake(std::string message)
{
    return { .message = std::move(message),
             .file = {},
             .range = { .line = 1, .column = 1, .endLine = 1, .endColumn = 2 },
             .hint = {} };
}

/// A part of a line of FakeTrees, and when it runs.
struct FakePart
{
    /// A mistake that appears only when the part is due.
    FakePart() = default;

    /// @param theTree The tree.
    /// @param theEnd How the part before must have ended, if that matters.
    FakePart(Tree theTree, std::optional<PartEnd> theEnd = std::nullopt):
        tree { std::make_shared<Tree>(std::move(theTree)) }, after { theEnd }
    {
    }

    std::shared_ptr<Tree> tree; ///< Is given out once.
    std::optional<PartEnd> after;
};

struct FakeLine
{
    InputStatus status = InputStatus::Ready;
    std::vector<FakePart> parts;
};

/// Gives out the trees that a test has made for each line, by the rules for `&&`, `||` and `;`.
class FakeTrees final: public PromptTrees
{
  public:
    std::map<std::string, FakeLine, std::less<>> lines;
    std::vector<std::string> finishedParts;     ///< What finished() was told.
    std::vector<std::filesystem::path> folders; ///< Where imports would have been looked for.

    [[nodiscard]] std::unique_ptr<InputTrees> readLine(std::string source,
                                                       std::filesystem::path const& /*folder*/) override
    {
        return std::make_unique<Input>(*this, lines.at(source));
    }

    [[nodiscard]] std::unique_ptr<InputTrees> readFile(std::string source,
                                                       std::filesystem::path const& folder,
                                                       endo::frontend::SessionFile /*kind*/,
                                                       Layer /*layer*/) override
    {
        return readLine(std::move(source), folder);
    }

    [[nodiscard]] std::vector<endo::frontend::ReleasedDefinition> finished(
        std::string_view session,
        std::optional<std::vector<endo::typedtree::BindingId>> const& counted,
        PartEnd end) override
    {
        finishedParts.push_back(std::format("{} {} {}",
                                            session,
                                            counted ? std::format("{}", counted->size()) : "none",
                                            std::to_underlying(end)));
        return {};
    }

    [[nodiscard]] std::optional<endo::frontend::PromptSource> sourceOf(
        std::string_view session) const override
    {
        return endo::frontend::PromptSource { .file = {}, .text = std::format("text of {}", session) };
    }

  private:
    class Input final: public InputTrees
    {
      public:
        Input(FakeTrees& all, FakeLine const& line): _all { &all }, _line { &line }
        {
            if (line.status == InputStatus::Faulty || line.status == InputStatus::Incomplete)
                _diagnostics.push_back(mistake("a mistake"));
        }

        [[nodiscard]] InputStatus status() const override { return _line->status; }

        [[nodiscard]] std::span<Diagnostic const> diagnostics() const override { return _diagnostics; }

        [[nodiscard]] std::expected<std::optional<PromptPart>, std::vector<Diagnostic>> next(
            PartEnd previous, std::filesystem::path const& folder) override
        {
            _all->folders.push_back(folder);
            while (previous != PartEnd::Stopped && _position < _line->parts.size())
            {
                auto const& part = _line->parts[_position++];
                if (part.after && part.after != previous)
                    continue;
                if (!part.tree)
                    return std::unexpected { std::vector { mistake("a late mistake") } };
                return PromptPart { .session = std::string { part.tree->moduleName() },
                                    .layer = Layer::Prompt,
                                    .range = {},
                                    .tree = std::move(*part.tree),
                                    .modules = {},
                                    .notices = {} };
            }
            return std::nullopt;
        }

      private:
        FakeTrees* _all;
        FakeLine const* _line;
        std::vector<Diagnostic> _diagnostics;
        std::size_t _position = 0;
    };
};

/// Keeps what is shown.
class KeptMessages final: public PromptMessages
{
  public:
    void show(Diagnostic const& diagnostic, std::string_view source) override
    {
        all.push_back(std::format("{} in '{}'", diagnostic.message, source));
    }

    void show(std::string_view text) override { all.emplace_back(text); }

    [[nodiscard]] std::vector<std::string> take() { return std::exchange(all, {}); }

    std::vector<std::string> all;
};

using Texts = std::vector<std::string>;

struct Fixture
{
    TestSurroundings around;
    Engine engine = Engine::create(around.get()).value();
    FakeTrees trees;
    KeptMessages messages;
    PromptLines lines { engine, trees, around.system.directory, messages };

    /// Runs a line that is made of these parts.
    PromptLines::Result run(std::vector<FakePart> parts)
    {
        trees.lines.insert_or_assign("line", FakeLine { .parts = std::move(parts) });
        return lines.runLine("line");
    }
};

/// The real front end and engine together.
struct RealPrompt
{
    TestSurroundings around;
    Engine engine = Engine::create(around.get()).value();
    endo::frontend::PromptFrontEnd frontEnd { endo::frontend::Catalogue::builtIn(),
                                              core::platform::NativeFileSystem::instance(),
                                              {} };
    std::unique_ptr<PromptTrees> trees = treesOf(frontEnd);
    KeptMessages messages;
    PromptLines lines { engine, *trees, around.system.directory, messages };

    /// @return The exit code, what the line printed, and the messages.
    std::string run(std::string const& line)
    {
        // As while the line is typed; it must not change anything.
        std::ignore = frontEnd.look(line);
        std::ignore = frontEnd.examine(line, { .line = 1, .column = 1 }, "/");
        auto text = std::format("{} ", lines.runLine(line).exitCode) + around.output.take();
        for (auto const& message: messages.take())
            text += message + "; ";
        return text;
    }
};

/// Lines as a user types them.
struct TypedLines: RealPrompt
{
    std::filesystem::path written = around.directory / "ran"; ///< Only the text of a here-document names it.

    /// @return A command that no line of a test means to run.
    [[nodiscard]] std::string command() const { return std::format("echo ran > {}", written.string()); }

    /// Gives the lines one by one, as they are typed.
    void type(std::span<std::string const> text)
    {
        auto feed = endo::frontend::PromptFeed { frontEnd };
        auto const runWhatIsThere = [&] {
            while (auto const item = feed.next())
            {
                if (auto const* const notice = std::get_if<endo::frontend::FeedNotice>(&*item))
                {
                    messages.show(notice->message);
                    continue;
                }
                auto const& input = std::get<endo::frontend::FeedText>(*item).text;
                if (lines.runLine(input).status == InputStatus::Incomplete)
                    lines.refuseIncomplete(input);
            }
        };
        for (auto const& line: text)
        {
            feed.add(line);
            runWhatIsThere();
        }
        feed.end();
        runWhatIsThere();
    }
};

/// A typed line with here-documents, the lines below it, and what they print. `@` stands for a command that
/// would write a file.
struct HereCase
{
    std::vector<std::string> lines;
    std::string printed;
};

/// @return The lines, with `@` replaced by the command.
std::vector<std::string> withCommand(std::vector<std::string> lines, std::string const& command)
{
    for (auto& line: lines)
        if (line == "@")
            line = command;
    return lines;
}

/// @return The lines, with line breaks between them.
std::string joined(std::span<std::string const> lines)
{
    auto text = std::string {};
    for (auto const& line: lines)
        text += std::format("{}{}", text.empty() ? "" : "\n", line);
    return text;
}

/// @return What was printed, with `@` for the command.
std::string printedBy(TypedLines& typed)
{
    auto text = typed.around.output.take();
    for (auto at = text.find(typed.command()); at != std::string::npos; at = text.find(typed.command()))
        text.replace(at, typed.command().size(), "@");
    return text;
}

} // namespace

TEST_CASE("PromptLines.a_here_document_is_never_run")
{
    auto const given = GENERATE(values<HereCase>({
        { { "cat <<EOF && echo second", "@", "EOF" }, "@\nsecond\n" },
        { { "cat <<EOF ; echo second", "@", "EOF" }, "@\nsecond\n" },
        { { "cat <<EOF || echo second", "@", "EOF" }, "@\n" },
        { { "cat <<EOF |> println; echo second", "@", "EOF" }, "@\nsecond\n" },
        { { "false && cat <<EOF || echo alt", "@", "EOF" }, "alt\n" },
        { { "true || cat <<EOF && echo alt", "@", "EOF" }, "alt\n" },
        { { "echo first && cat <<EOF && echo last", "@", "EOF" }, "first\n@\nlast\n" },
        { { "cat <<A; cat <<B", "@", "A", "two", "B" }, "@\ntwo\n" },
        { { "cat <<A; echo mid; cat <<B; echo end", "@", "A", "two", "B" }, "@\nmid\ntwo\nend\n" },
        { { "cat <<A && cat <<A", "@", "A", "two", "A" }, "@\ntwo\n" },
        { { "echo a; cat <<EOF", "@", "EOF" }, "a\n@\n" },
    }));
    auto typed = TypedLines {};
    auto lines = withCommand(given.lines, typed.command());
    CAPTURE(joined(lines));

    SECTION("typed line by line, and the line behind it")
    {
        lines.emplace_back("echo after");
        typed.type(lines);
        CHECK(printedBy(typed) == given.printed + "after\n");
    }
    SECTION("as one text")
    {
        std::ignore = typed.lines.runLine(joined(lines));
        CHECK(printedBy(typed) == given.printed);
    }
    CAPTURE(typed.messages.all);
    CHECK_FALSE(std::filesystem::exists(typed.written));
    CHECK(typed.messages.all.empty());
}

TEST_CASE("PromptLines.a_refused_line_does_not_run_its_text")
{
    auto const given = GENERATE(values<HereCase>({
        { { "cat <<A <<B; echo end", "one", "A", "@", "B" }, "" },
        { { "cat <<EOF && println nosuch", "@", "EOF" }, "" },
        // The bracket stays open behind the text, so the line with its `)` is dropped, too.
        { { "cat <<EOF | nosuch( ", "@", "EOF", ")" }, "" },
        { { "cat <<EOF && echo )", "@", "EOF" }, "" },
        { { "cat <<EOF; echo ) x", "@", "EOF" }, "" },
        { { "echo ) \\", "@" }, "" },
        { { "nosuch \\", "@" }, "" },
    }));
    auto typed = TypedLines {};
    auto lines = withCommand(given.lines, typed.command());
    CAPTURE(joined(lines));

    SECTION("typed line by line, and the line behind it")
    {
        lines.emplace_back("echo after");
        typed.type(lines);
        CHECK(printedBy(typed) == "after\n");
    }
    SECTION("as one text")
    {
        typed.type(std::array { joined(lines) });
        CHECK(printedBy(typed).empty());
    }
    CAPTURE(typed.messages.all);
    CHECK_FALSE(std::filesystem::exists(typed.written));
    CHECK_FALSE(typed.messages.all.empty());
}

TEST_CASE("PromptLines.a_here_document_in_a_quoted_substitution")
{
    // Whatever stands in the text: it closes neither the substitution nor the string around it.
    auto const given = GENERATE(values<HereCase>({
        { { "echo \"$(cat <<'EOF'", "it's done", "EOF", ")\"" }, "it's done\n" },
        { { "echo \"$(cat <<EOF", "a \" quote )", "EOF", ")\"" }, "a \" quote )\n" },
        { { "echo \"$(cat <<-EOF", "\tit's", "\tEOF", ")\"" }, "it's\n" },
        { { "echo \"$(cat <<A", "it's", "A", ")$(cat <<B", "that's", "B", ")\"" }, "it'sthat's\n" },
        { { "echo \"$(cat <<<\"it's\")\"" }, "it's\n" },
    }));
    auto typed = TypedLines {};
    auto lines = given.lines;
    CAPTURE(joined(lines));
    lines.emplace_back("echo after");
    typed.type(lines);
    CHECK(printedBy(typed) == given.printed + "after\n");
    CAPTURE(typed.messages.all);
    CHECK(typed.messages.all.empty());
}

/// What a line with a `<<` in it does.
enum class Here : uint8_t
{
    Takes,   ///< It has a here-document, and runs.
    Refuses, ///< Its lines are text, but it is refused.
    Nothing, ///< The `<<` starts no here-document.
};

struct Place
{
    std::vector<std::string> head; ///< The lines up to the text. `{}` stands for the operator and its word.
    Here here {};
    std::string afterText {}; ///< What a `|`, `&&` or `\` of the head needs behind the text.
    std::string printed {};   ///< What the head prints; `T` stands for the text.
};

TEST_CASE("PromptLines.every_line_is_run_text_or_refused")
{
    auto const place = GENERATE(values<Place>({
        { { "cat {}" }, Here::Takes, "", "T" },
        { { "true; cat {}" }, Here::Takes, "", "T" },
        { { "cat {} &&" }, Here::Takes, "echo and", "Tand\n" },
        { { "cat {} ||" }, Here::Takes, "echo or", "T" },
        { { "false && cat {} ||" }, Here::Takes, "echo or", "or\n" },
        { { "false && cat {} &&" }, Here::Takes, "echo and", "" },
        { { "cat {} && # note" }, Here::Takes, "echo and", "Tand\n" },
        { { "cat {} |" }, Here::Takes, "cat", "T" },
        { { "cat {} \\", "| cat" }, Here::Takes, "", "T" },
        { { "println \"a\" {}" }, Here::Refuses },
        { { "ls |> cat {}" }, Here::Refuses },
        { { "if true then cat {}" }, Here::Refuses },
        { { "let x = {}" }, Here::Refuses },
        // A mistake in front of the operator.
        { { "echo ) {}" }, Here::Refuses },
        { { "let f () = cat {}" }, Here::Refuses },
        { { "let f () =", "    cat {}" }, Here::Refuses },
        { { "# see cat {}" }, Here::Nothing },
        { { "// see {}" }, Here::Nothing },
        { { "echo quiet # {}" }, Here::Nothing, "", "quiet\n" },
        { { "echo \"a {}\"" }, Here::Nothing },
        { { "let h = 1 (* {} *)" }, Here::Nothing },
        { { "(*", "cat {}", "*)" }, Here::Nothing },
        { { "echo \"open", "cat {}", "closed\"" }, Here::Nothing },
        { { "let h = not << not" }, Here::Nothing },
    }));

    struct Word
    {
        std::string written; ///< Behind the `cat`, `println` and so on.
        std::string end;
        bool isAllowed = true;
    };

    auto const word = GENERATE(values<Word>({
        { "<<EOF", "EOF" },
        { "<<'EOF'", "EOF" },
        { "<<-EOF", "EOF" },
        { "<<\"X Y\"", "X Y" },
        { "<<1", "1", false },
        { "<<E\"O\"F", "EOF", false },
    }));
    auto const isClosed = GENERATE(true, false);
    auto const takes = place.here != Here::Nothing;
    if (!takes && !isClosed)
        return;
    auto const here = takes && !word.isAllowed ? Here::Refuses : place.here;

    auto typed = TypedLines {};
    auto lines = std::vector<std::string> {};
    for (auto line: place.head)
    {
        if (auto const at = line.find("{}"); at != std::string::npos)
            line.replace(at, 2, word.written);
        lines.push_back(std::move(line));
    }
    if (takes)
    {
        lines.push_back(typed.command());
        lines.emplace_back("# t");
        if (isClosed)
        {
            lines.push_back(word.end);
            if (!place.afterText.empty())
                lines.push_back(place.afterText);
        }
    }
    lines.insert(lines.end(), { "echo one; echo two", "echo three" });

    // What the head prints, and whether the lines behind it run.
    auto expected = std::string {};
    if (here == Here::Takes && isClosed)
    {
        expected = place.printed;
        if (auto const at = expected.find('T'); at != std::string::npos)
            expected.replace(at, 1, "@\n# t\n");
    }
    else if (here == Here::Nothing)
        expected = place.printed;
    auto const rest = std::string { isClosed ? "one\ntwo\nthree\n" : "" };
    auto const isRefused = here == Here::Refuses || !isClosed;
    CAPTURE(joined(lines));

    SECTION("line by line")
    {
        typed.type(lines);
        auto const printed = printedBy(typed);
        CAPTURE(typed.messages.all);
        // `echo "a <<EOF"` and the like print lines of their own.
        CHECK((here == Here::Nothing ? printed.ends_with(rest) : printed == expected + rest));
        // One error, and behind it only what names the lines that belong to the refused one.
        CHECK(typed.messages.all.empty() != isRefused);
        for (auto const& message: typed.messages.all | std::views::drop(1))
            CHECK(message.contains("belong to"));
    }
    SECTION("as one text")
    {
        if (typed.lines.runLine(joined(lines)).status == InputStatus::Incomplete)
            typed.lines.refuseIncomplete(joined(lines));
        auto const printed = printedBy(typed);
        CAPTURE(typed.messages.all);
        if (isRefused)
            CHECK(printed.empty());
        else if (here == Here::Nothing)
            CHECK(printed.ends_with(rest));
        else
            CHECK(printed == expected + rest);
        CHECK(typed.messages.all.size() == (isRefused ? 1U : 0U));
    }
    CHECK_FALSE(std::filesystem::exists(typed.written));
}

TEST_CASE("PromptLines.other_shells_read_these_otherwise")
{
    auto const [line, message] = GENERATE(table<std::string, std::string>({
        { "cat 0<<EOF", "no other channels" },
        { "cat 2<<EOF", "no other channels" },
        { "cat <<E\"O\"F", "a word that ends the here-document" },
        { "echo C:\\My\\ Docs", "does not join the words" },
    }));
    auto typed = TypedLines {};
    CAPTURE(line);
    auto const takesLines = line.contains("<<");
    auto lines = std::vector { line };
    if (takesLines)
        lines.insert(lines.end(), { typed.command(), "EOF" });
    lines.emplace_back("echo after");
    typed.type(lines);
    CHECK(printedBy(typed) == "after\n");
    CHECK_FALSE(std::filesystem::exists(typed.written));
    REQUIRE_FALSE(typed.messages.all.empty());
    CHECK(typed.messages.all.front().contains(message));
}

TEST_CASE("PromptLines.an_unfinished_here_document_waits")
{
    auto typed = TypedLines {};
    auto feed = endo::frontend::PromptFeed { typed.frontEnd };
    auto const given = GENERATE(values<std::vector<std::string>>({
        { "cat <<EOF" },
        { "cat <<EOF && echo second" },
        { "if true then & cat <<EOF" },
        { "if true then", "    & cat <<EOF" },
        { "let f () =", "    & cat <<EOF" },
        { "echo a; cat <<EOF |> println" },
    }));
    CAPTURE(joined(given));
    for (auto const& line: given)
    {
        feed.add(line);
        CHECK_FALSE(feed.next().has_value());
    }
    for (auto const& line: { std::string { "else" },
                             std::string { "fi" },
                             std::string { "" },
                             std::string { "echo unindented" },
                             std::string { "  indented )" },
                             std::string { "" } })
    {
        CAPTURE(line);
        feed.add(line);
        CHECK_FALSE(feed.next().has_value());
    }
}

TEST_CASE("PromptLines.parts")
{
    auto fixture = Fixture {};
    auto& [around, engine, trees, messages, lines] = fixture;
    auto const failing = [](std::string const& name) {
        return sessionTree({ .name = name, .statements = runProgram("exit 3") });
    };

    // As `a && b || c; d`, where `b` fails.
    auto const result = fixture.run({ { printing("a", "a") },
                                      { failing("b"), PartEnd::Succeeded },
                                      { printing("c", "c"), PartEnd::Failed },
                                      { printingLastExitCode("d") } });
    CHECK(result.status == InputStatus::Ready);
    CHECK(result.exitCode == 0);
    CHECK_FALSE(result.shellExit);
    CHECK(around.output.take() == "a\nc\n0\n");
    CHECK(trees.finishedParts
          == Texts { "session:a 0 0", "session:b 0 1", "session:c 0 0", "session:d 0 0" });

    // A mistake that appears late is a failure like others.
    CHECK(fixture.run({ {}, { printingLastExitCode("e") } }).exitCode == 0);
    CHECK(around.output.take() == "1\n");
    CHECK(messages.take().back() == "a late mistake in 'line'");

    CHECK(fixture.run({ { failing("f") } }).exitCode == 3);

    // A failed check is shown at its place, which can be in an earlier line.
    std::ignore = messages.take();
    CHECK(fixture.run({ { treeFile("prompt-commands-that-fail/check") } }).end == PartEnd::Failed);
    CHECK(messages.take() == Texts { "check failed: divisionByZero in 'text of session:check'" });
}

TEST_CASE("PromptLines.the_end")
{
    auto fixture = Fixture {};
    auto& [around, engine, trees, messages, lines] = fixture;
    // Nothing follows Ctrl-C, but the next line runs.
    auto questions = 0;
    around.host.isPressed = [&] {
        return ++questions == 4;
    };
    auto const cancelled =
        fixture.run({ { sessionTree({ .name = "endless", .statements = std::string { EndlessLoop } }) },
                      { printing("never", "never") } });
    CHECK(cancelled.exitCode == 130);
    CHECK(cancelled.end == PartEnd::Stopped);
    around.host.isPressed = nullptr;
    CHECK(fixture.run({ { printing("next", "next") } }).exitCode == 0);
    CHECK(around.output.take() == "next\n");

    CHECK(fixture.run({ { treeFile("prompt-commands-that-fail/exit") }, { printing("after", "after") } })
              .shellExit
          == 1);
    CHECK(around.output.take().empty());
}

TEST_CASE("PromptLines.what_does_not_run")
{
    auto fixture = Fixture {};
    auto& [around, engine, trees, messages, lines] = fixture;
    trees.lines = { { "", { .status = InputStatus::Empty, .parts = {} } },
                    { "faulty", { .status = InputStatus::Faulty, .parts = {} } },
                    { "incomplete", { .status = InputStatus::Incomplete, .parts = {} } } };
    engine.setLastExitCode(5);
    CHECK(lines.runLine("").status == InputStatus::Empty);
    CHECK(lines.runLine("incomplete").status == InputStatus::Incomplete);
    CHECK(messages.take().empty());
    CHECK(fixture.run({ { printingLastExitCode("unchanged") } }).exitCode == 0);
    CHECK(around.output.take() == "5\n");

    CHECK(lines.runLine("faulty").exitCode == 1);
    CHECK(messages.take() == Texts { "a mistake in 'faulty'" });
    lines.refuseIncomplete("incomplete");
    CHECK(messages.take() == Texts { "a mistake in 'incomplete'" });
    CHECK(fixture.run({ { printingLastExitCode("one") } }).exitCode == 0);
    CHECK(around.output.take() == "1\n");
}

TEST_CASE("PromptLines.functions_with_words")
{
    auto prompt = RealPrompt {};
    CHECK(prompt.run("let ll ...args = & echo ...args") == "0 ");
    // They get what a command gets.
    for (auto const* const words: { ".",
                                    "./x",
                                    ".*",
                                    ".git",
                                    "?.txt",
                                    ".. b",
                                    "...",
                                    "-a 'x  y'",
                                    "{a,b}x",
                                    "$?",
                                    "a$(echo b)",
                                    "# none",
                                    "" })
    {
        CAPTURE(words);
        CHECK(prompt.run(std::format("ll {}", words)) == prompt.run(std::format("& echo {}", words)));
    }
    CHECK(prompt.run("ll .git") == "0 .git\n");
    CHECK(prompt.run("ll ./x && ll .y; ll z") == "0 ./x\n.y\nz\n");

    // A definition counts from the next part on, and the function of an older one stays usable.
    CHECK(prompt.run("let old ...args = (ll) args") == "0 ");
    CHECK(prompt.run("let ll ...args = & echo new ...args; ll .a") == "0 new .a\n");
    CHECK(prompt.run("old .a") == "0 .a\n");
    CHECK(prompt.run("let at (first: str) ...rest = & echo (first + \":\") ...rest; at .git .x (1 + 2)")
          == "0 .git: .x 3\n");
    // Behind a `|`, the program runs, and a warning says so once.
    CHECK(prompt.run("let cat ...args = & echo wrong ...args") == "0 ");
    CHECK(prompt.run("echo a | cat")
          == "0 a\na function with '...rest' is not used behind a '|'; this runs the program 'cat' in 'echo "
             "a | cat'; ");
    CHECK(prompt.run("& echo a | cat") == "0 a\n");
    CHECK(prompt.run("cat a") == "0 wrong a\n");
    auto const both = std::string { "let tr ...args = & echo ...args; echo a | tr a b" };
    CHECK(prompt.run(both)
          == std::format(
              "0 b\na function with '...rest' is not used behind a '|'; this runs the program 'tr' in '{}'; ",
              both));
    // One that fails ends what depends on it.
    CHECK(prompt.run("let no ...args = & false ...args").starts_with("0 "));
    CHECK(prompt.run("no .a && ll b || ll .c").contains("new .c\n"));
}
