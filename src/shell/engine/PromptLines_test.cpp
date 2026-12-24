// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/Engine.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/TestSurroundings.hpp>

#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/Types.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <commands/Reader.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <frontend/prompt/PromptFeed.hpp>
#include <frontend/prompt/PromptTypes.hpp>
#include <frontend/syntax/TestHereDocuments.hpp>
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

    /// @param theMaker Makes a new tree each time.
    explicit FakePart(std::function<Tree()> theMaker): maker { std::move(theMaker) } {}

    std::shared_ptr<Tree> tree;  ///< Is given out once.
    std::function<Tree()> maker; ///< Used instead, if there is one.
    std::optional<PartEnd> after;
    Layer layer = Layer::Prompt;
};

struct FakeLine
{
    InputStatus status = InputStatus::Ready;
    std::vector<FakePart> parts;
    std::vector<Diagnostic> diagnostics; ///< Besides the one that Faulty and Incomplete bring.
};

/// Gives out the trees that a test has made for each line, by the rules for `&&`, `||` and `;`.
class FakeTrees final: public PromptTrees
{
  public:
    std::map<std::string, FakeLine, std::less<>> lines;
    std::vector<std::string> finishedParts;     ///< What finished() was told.
    std::vector<std::filesystem::path> folders; ///< Where imports would have been looked for.
    std::function<void()> whileReading;         ///< Is called by readLine().

    [[nodiscard]] std::unique_ptr<InputTrees> readLine(std::string source,
                                                       std::filesystem::path const& /*folder*/) override
    {
        if (whileReading)
            whileReading();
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

    // For directory configs, which SessionFiles_test.cpp tests.
    [[nodiscard]] Layer openLayer() override { return Layer { 1 }; }

    [[nodiscard]] std::vector<endo::frontend::ReleasedDefinition> closeLayer(Layer /*layer*/) override
    {
        return {};
    }

    [[nodiscard]] std::expected<std::unique_ptr<ResolvedConfig>, std::string> resolveConfig(
        std::filesystem::path const& /*path*/) override
    {
        return std::unexpected { std::string { "not in this test" } };
    }

  private:
    class Input final: public InputTrees
    {
      public:
        Input(FakeTrees& all, FakeLine const& line):
            _all { &all }, _line { &line }, _diagnostics { line.diagnostics }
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
                if (part.maker)
                    return partOf(part.maker(), part.layer);
                if (!part.tree)
                    return std::unexpected { std::vector { mistake("a late mistake") } };
                return partOf(std::move(*part.tree), part.layer);
            }
            return std::nullopt;
        }

      private:
        [[nodiscard]] static PromptPart partOf(Tree tree, Layer layer)
        {
            auto session = std::string { tree.moduleName() };
            return { .session = std::move(session),
                     .layer = layer,
                     .range = {},
                     .tree = std::move(tree),
                     .modules = {},
                     .notices = {} };
        }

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
        all.push_back(std::format("{} HINT {} in '{}'", diagnostic.message, diagnostic.hint, source));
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
    PromptLines lines { engine, trees, around.system.directory, messages, around.requests };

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
    std::vector<std::filesystem::path> moduleFolders; ///< Where every line finds modules.
    TestSurroundings around;
    Engine engine = Engine::create(around.get()).value();
    endo::frontend::PromptFrontEnd frontEnd { endo::frontend::Catalogue::builtIn(),
                                              core::platform::NativeFileSystem::instance(),
                                              moduleFolders };
    std::unique_ptr<PromptTrees> trees = treesOf(frontEnd);
    KeptMessages messages;
    PromptLines lines { engine, *trees, around.system.directory, messages, around.requests };

    /// @return The exit code, what the line printed, and the messages.
    std::string run(std::string const& line)
    {
        // As while the line is typed; it must not change anything.
        std::ignore = frontEnd.look(line);
        std::ignore = frontEnd.examine(line, { .line = 1, .column = 1 }, "/");
        // A statement of its own: in `f(run) + take()`, a compiler may take before the line has run.
        auto const result = lines.runLine(line);
        auto text = std::format("{} ", result.exitCode) + around.output.take();
        for (auto const& message: messages.take())
            text += message + "; ";
        return text;
    }

    /// Runs an input of these lines, whose end or failure follows.
    int runInput(std::vector<std::string> input, bool isReadable = true)
    {
        auto feed = endo::frontend::PromptFeed { frontEnd };
        auto next = input.begin();
        return lines.runInput(
            [&]() -> std::expected<std::string, endo::commands::ReadError> {
                // Nothing that a line has written waits for the next one.
                CHECK(around.host.isFlushed);
                if (next != input.end())
                    return *next++;
                if (!isReadable)
                    return std::unexpected { endo::commands::ReadError::Failed };
                return std::string {};
            },
            feed,
            around.host);
    }

    /// Runs a session file.
    /// @return The same as run().
    std::string runFile(std::string const& source,
                        endo::frontend::SessionFile kind = endo::frontend::SessionFile::Init,
                        Layer layer = Layer::Prompt)
    {
        auto const result = lines.runFile(source, "/home/init.endo", kind, layer);
        auto text = std::format("{} ", result.exitCode) + around.output.take();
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
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    auto const given = GENERATE(values<HereCase>({
        { { "cat <<EOF && echo second", "@", "EOF" }, "@\nsecond\n" },
        { { "cat <<EOF ; echo second", "@", "EOF" }, "@\nsecond\n" },
        { { "cat <<EOF || echo second", "@", "EOF" }, "@\n" },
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

TEST_CASE("PromptLines.a_here_document_behind_a_bracket_that_is_none")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    auto const given = GENERATE(values<HereCase>({
        { { "let f (x: 'a) = & cat <<EOF | cat", "@", "EOF", "", "f 1" }, "@\n" },
        { { "let f (x: option<'a>) =", "    & cat <<EOF | cat", "@", "EOF", "", "f (Some 1)" }, "@\n" },
        { { "let f () =", "    // see (a", "    & cat <<EOF | cat", "@", "EOF", "", "f ()" }, "@\n" },
        { { "let f () =", "    (* a ( b *)", "    & cat <<EOF | cat", "@", "EOF", "", "f ()" }, "@\n" },
        { { "let f () =", "    println $\"{\"(\"}\"", "    & cat <<EOF | cat", "@", "EOF", "", "f ()" },
          "(\n@\n" },
    }));
    auto typed = TypedLines {};
    auto lines = withCommand(given.lines, typed.command());
    CAPTURE(joined(lines));

    SECTION("typed line by line, and the line behind it")
    {
        lines.emplace_back("echo after");
        typed.type(lines);
        CHECK(printedBy(typed) == given.printed + "after\n");
        CHECK(typed.messages.all.empty());
    }
    SECTION("as one text")
    {
        std::ignore = typed.lines.runLine(joined(lines));
        CHECK(printedBy(typed) == given.printed);
        CHECK(typed.messages.all.empty());
    }
    SECTION("as init.endo, which has no here-documents")
    {
        std::ignore = typed.lines.runFile(joined(lines) + "\n& echo after\n",
                                          typed.around.directory / "init.endo",
                                          endo::frontend::SessionFile::Init,
                                          Layer::Prompt);
        CHECK(printedBy(typed).empty());
        CHECK_FALSE(typed.messages.all.empty());
    }
    CAPTURE(typed.messages.all);
    CHECK_FALSE(std::filesystem::exists(typed.written));
}

// What the hints for a line that ends too early show, and what they say about the rest of the line.
TEST_CASE("PromptLines.the_way_out_of_a_refused_here_document_works")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    auto const given = GENERATE(values<HereCase>({
        { { "cat <<EOF | tr a-z A-Z", "text", "EOF" }, "TEXT\n" },
        { { "cat <<EOF && echo done", "text", "EOF" }, "text\ndone\n" },
        { { "cat <<EOF || echo failed", "text", "EOF" }, "text\n" },
        { { "cat <<EOF -n", "text", "EOF" }, "     1\ttext\n" },
        { { "cat <<EOF", "text", "EOF", "# note" }, "text\n" },
        { { "let text = $(cat <<EOF", "text", "EOF", ")", "text |> println" }, "text\n" },
        { { "echo \"$(cat <<EOF", "text", "EOF", "| tr a-z A-Z", ")\"" }, "TEXT\n" },
        { { "echo \"$(cat <<EOF", "text", "EOF", "| tr a-z A-Z)\"" }, "TEXT\n" },
    }));
    auto typed = TypedLines {};
    auto lines = given.lines;
    CAPTURE(joined(lines));

    SECTION("typed line by line")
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
    CHECK(typed.messages.all.empty());
}

// The `<<EOF` in the comment starts no text, so the line behind `fi` is code.
TEST_CASE("PromptLines.a_here_document_in_a_comment_holds_nothing_back")
{
    auto typed = TypedLines {};
    typed.type(std::array { std::string { "cat <<fi # <<EOF" },
                            typed.command(),
                            std::string { "fi" },
                            std::string { "echo C1" } });
    CAPTURE(typed.messages.all);
    CHECK(typed.around.output.take() == "C1\n");
    CHECK_FALSE(typed.messages.all.empty());
    CHECK_FALSE(std::filesystem::exists(typed.written));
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
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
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
    std::string afterText; ///< What a `|`, `&&` or `\` of the head needs behind the text.
    std::string printed;   ///< What the head prints; `T` stands for the text.
};

TEST_CASE("PromptLines.every_line_is_run_text_or_refused")
{
    auto const place = GENERATE(values<Place>({
        { { "cat {}" }, Here::Takes, "", "T" },
        { { "true; cat {}" }, Here::Takes, "", "T" },
        { { "cat {} && echo and" }, Here::Takes, "", "Tand\n" },
        { { "false && cat {} || echo or" }, Here::Takes, "", "or\n" },
        { { "false && cat {} && echo and" }, Here::Takes, "", "" },
        { { "cat {} | cat" }, Here::Takes, "", "T" },
        { { "cat {} > /dev/stderr; echo x" }, Here::Takes, "", "x\n" },
        // The text starts in the next line, so the command cannot go on there.
        { { "cat {} &&" }, Here::Refuses, "echo and", "" },
        { { "cat {} ||" }, Here::Refuses, "echo or", "" },
        { { "cat {} && # note" }, Here::Refuses, "echo and", "" },
        { { "cat {} |" }, Here::Refuses, "cat", "" },
        { { "cat {} \\" }, Here::Refuses, "| cat", "" },
        { { "println \"a\" {}" }, Here::Refuses, "", "" },
        { { "ls |> cat {}" }, Here::Refuses, "", "" },
        { { "if true then cat {}" }, Here::Refuses, "", "" },
        { { "let x = {}" }, Here::Refuses, "", "" },
        // A mistake in front of the operator.
        { { "echo ) {}" }, Here::Refuses, "", "" },
        { { "let f () = cat {}" }, Here::Refuses, "", "" },
        { { "let f () =", "    cat {}" }, Here::Refuses, "", "" },
        { { "# see cat {}" }, Here::Nothing, "", "" },
        { { "// see {}" }, Here::Nothing, "", "" },
        { { "echo quiet # {}" }, Here::Nothing, "", "quiet\n" },
        { { "echo \"a {}\"" }, Here::Nothing, "", "" },
        { { "let h = 1 (* {} *)" }, Here::Nothing, "", "" },
        { { "(*", "cat {}", "*)" }, Here::Nothing, "", "" },
        { { "echo \"open", "cat {}", "closed\"" }, Here::Nothing, "", "" },
        { { "let h = not << not" }, Here::Nothing, "", "" },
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
    // While there are no here-documents, every one of them is refused.
    auto const isRefusedHere = !word.isAllowed || endo::frontend::testing::hasNoHereDocuments();
    auto const here = takes && isRefusedHere ? Here::Refuses : place.here;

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
    // Behind a refused line that ends in an operator, all lines up to an empty one are dropped.
    lines.insert(lines.end(), { "", "echo one; echo two", "echo three" });

    // What the head prints, and whether the lines behind it run.
    auto expected = std::string {};
    if (here == Here::Takes && isClosed)
    {
        expected = place.printed;
        if (auto const at = expected.find('T'); at != std::string::npos)
            expected.replace(at, 1, "@\n# t\n");
    }
    else if (here == Here::Nothing)
    {
        expected = place.printed;
    }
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
    CHECK(messages.take() == Texts { "check failed: division by zero in 'text of session:check'" });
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

TEST_CASE("PromptLines.ctrl_c_while_a_line_is_read")
{
    auto fixture = Fixture {};
    auto isPressed = true;
    fixture.around.host.isPressed = [&] {
        return std::exchange(isPressed, false);
    };
    // One from before does not count, one from then on does.
    CHECK(fixture.run({ { printing("before", "before") } }).exitCode == 0);
    CHECK(fixture.around.output.take() == "before\n");
    fixture.trees.whileReading = [&] {
        isPressed = true;
    };
    CHECK(
        fixture.run({ { sessionTree({ .name = "endless", .statements = std::string { EndlessLoop } }) } }).end
        == PartEnd::Stopped);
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

TEST_CASE("PromptLines.without_a_working_directory")
{
    /// A directory that is deleted while it is the working directory.
    class Deleted final: public core::platform::WorkingDirectory
    {
      public:
        [[nodiscard]] std::expected<void, core::platform::PlatformError> changeDirectory(
            std::filesystem::path const& /*path*/) override
        {
            return {};
        }

        [[nodiscard]] std::filesystem::path currentDirectory() const override
        {
            throw std::filesystem::filesystem_error {
                "deleted", std::make_error_code(std::errc::no_such_file_or_directory)
            };
        }
    };

    auto fixture = Fixture {};
    auto const deleted = Deleted {};
    auto lines =
        PromptLines { fixture.engine, fixture.trees, deleted, fixture.messages, fixture.around.requests };
    fixture.trees.lines.insert_or_assign("line", FakeLine { .parts = { { printing("a", "a") } } });
    CHECK(lines.runLine("line").exitCode == 0);
    CHECK(fixture.around.output.take() == "a\n");
    REQUIRE_FALSE(fixture.trees.folders.empty());
    CHECK(fixture.trees.folders.front().empty());
}

TEST_CASE("PromptLines.folders")
{
    // Each part is asked for with the working directory that the part before has left.
    auto fixture = Fixture {};
    auto const& directory = fixture.around.directory;
    std::filesystem::create_directory(directory / "inner");
    REQUIRE(fixture.around.system.directory.changeDirectory(directory.path()));
    auto const before = fixture.around.system.directory.currentDirectory();
    auto change =
        sessionTree({ .name = "cd", .commands = R"((command "cd"))", .statements = R"((match 0 @1:1-1:9
      (command print 7 @1:1-1:9 (builtinCommand "cd" @1:1-1:9 (string "inner" 2 @1:1-1:9)))
      (arm (wildcard 7 @1:1-1:9) (unit 0 @1:1-1:9))))" });
    auto const result = fixture.run({ { std::move(change) }, { printing("a", "a") } });
    CHECK(result.exitCode == 0);
    CHECK(fixture.trees.folders == std::vector { before, before / "inner", before / "inner" });
}

TEST_CASE("PromptLines.input")
{
    auto prompt = RealPrompt {};
    auto const block = std::vector<std::string> {
        "let x = 1\n", "if x > 5 then\r\n", "    println \"big\"\n", "else\n", "    println \"small\"\n"
    };
    CHECK(prompt.runInput(block) == 0);
    CHECK(prompt.around.output.take() == "small\n");
    CHECK(prompt.runInput({ "\n", "println \"a\"\r\n", "& ls /missing/folder" }) == 1);
    CHECK(prompt.around.host.isFlushed);
    CHECK(prompt.around.output.take() == "a\n");
    CHECK(prompt.messages.take().empty());

    // What is not whole at the end does not run, and of a block with a mistake, no line does.
    CHECK(prompt.runInput({ "println \"a\"\n", "if true then\n" }) == 1);
    CHECK(prompt.around.output.take() == "a\n");
    CHECK(prompt.messages.take().size() == 1);
    CHECK(prompt.runInput({ "if nothing then\n", "    println \"never\"\n" }) == 1);
    CHECK(prompt.around.output.take().empty());
    CHECK_FALSE(prompt.messages.take().empty());

    CHECK(prompt.runInput({ "exit 7\n", "println \"never\"\n" }) == 7);
    CHECK(prompt.around.output.take().empty());

    CHECK(prompt.runInput({ "\n" }, false) == 1);
    CHECK(prompt.messages.take() == Texts { "endo: the input cannot be read" });
}

TEST_CASE("PromptLines.source")
{
    auto fixture = Fixture {};
    auto& [around, engine, trees, messages, lines] = fixture;
    auto const& folder = around.directory;
    REQUIRE(around.system.directory.changeDirectory(folder.path()));
    // The text of each file is the line that FakeTrees knows.
    auto const file = [&](std::string const& name) -> FakeLine& {
        std::ofstream { folder / (name + ".endo") } << name;
        return trees.lines[name];
    };
    file("outer").parts.emplace_back(printing("outer", "outer"));
    file("outer").parts.emplace_back(runningBuiltin("nested", "source", "inner.endo"));
    file("outer").parts.emplace_back(printingLastExitCode("after-inner"));
    file("inner").parts.emplace_back(sessionTree({ .name = "inner", .statements = runProgram("exit 3") }));

    // A file runs right after the part that asks for it, and decides how that has ended.
    auto const nested = fixture.run({ { runningBuiltin("a", "source", "outer.endo") },
                                      { runningBuiltin("b", ".", "inner.endo"), PartEnd::Failed },
                                      { printing("c", "c"), PartEnd::Succeeded } });
    CHECK(nested.exitCode == 0);
    CHECK(around.output.take() == "outer\n3\nc\n");
    file("inner").parts.clear();
    file("inner").parts.emplace_back(sessionTree({ .name = "inner-2", .statements = runProgram("exit 3") }));
    CHECK(fixture
              .run({ { runningBuiltin("d", "source", "inner.endo") },
                     { printingLastExitCode("e"), PartEnd::Failed } })
              .exitCode
          == 0);
    CHECK(around.output.take() == "3\n");
    CHECK(messages.take().empty());

    CHECK(fixture.run({ { runningBuiltin("f", "source", "missing.endo") } }).exitCode == 1);
    CHECK(messages.take().front().starts_with("source: cannot read 'missing.endo': "));

    file("leave").parts.emplace_back(treeFile("prompt-commands-that-fail/exit"));
    CHECK(fixture.run({ { runningBuiltin("g", "source", "leave.endo") }, { printing("never", "never") } })
              .shellExit
          == 1);
    CHECK(around.output.take().empty());

    // What was asked for outside of a line does not run.
    REQUIRE(around.requests.add("outer.endo").has_value());
    CHECK(fixture.run({ { printing("alone", "alone") } }).exitCode == 0);
    CHECK(around.output.take() == "alone\n");

    // One that runs itself comes to an end, and the message shows how.
    file("a").parts.emplace_back(runningBuiltin("h-a", "source", "b.endo"));
    file("b").parts.emplace_back(runningBuiltin("h-b", "source", "a.endo"));
    CHECK(fixture.run({ { runningBuiltin("h", "source", "a.endo") } }).exitCode == 1);
    CHECK(messages.take() == Texts { "source: a file cannot run itself: a.endo -> b.endo -> a.endo" });

    // The stack has an end, too.
    for (auto const number: std::views::iota(1, 60))
        file(std::format("deep-{}", number))
            .parts.emplace_back(runningBuiltin(
                std::format("deep-{}", number), "source", std::format("deep-{}.endo", number + 1)));
    CHECK(fixture.run({ { runningBuiltin("i", "source", "deep-1.endo") } }).exitCode == 1);
    CHECK(messages.take() == Texts { "source: more than 50 files run each other" });
}

TEST_CASE("PromptLines.typed_or_from_a_file")
{
    auto around = TestSurroundings {};
    auto surroundings = around.get();
    PromptLines const* running = nullptr;
    auto asked = Texts {};
    surroundings.services.explainMissing = [&](std::string_view name) {
        asked.push_back(std::format("{} {}", name, running->isRunningTyped() ? "typed" : "file"));
        return std::string { ", or so" };
    };
    auto engine = Engine::create(surroundings).value();
    auto trees = FakeTrees {};
    auto messages = KeptMessages {};
    auto lines = PromptLines { engine, trees, around.system.directory, messages, around.requests };
    running = &lines;
    REQUIRE(around.system.directory.changeDirectory(around.directory.path()));
    auto const missing = [](std::string const& name) {
        return sessionTree(
            { .name = name,
              .statements = runStage(std::format(R"((program @1:1-1:9 (string "{}" 2 @1:1-1:9)))", name)) });
    };

    std::ofstream { around.directory / "file.endo" } << "file";
    trees.lines["file"].parts.emplace_back(missing("nosuch-b"));
    auto& line = trees.lines["line"];
    line.parts.emplace_back(missing("nosuch-a"));
    line.parts.emplace_back(runningBuiltin("s", "source", "file.endo"), PartEnd::Failed);
    line.parts.emplace_back(missing("nosuch-c"), PartEnd::Failed);
    CHECK(lines.runLine("line").exitCode == 127);
    CHECK(asked == Texts { "nosuch-a typed", "nosuch-b file", "nosuch-c typed" });
    CHECK_FALSE(lines.isRunningTyped());
    CHECK(messages.take().front().contains("'nosuch-a' was not found, or so"));
}

TEST_CASE("PromptLines.source_of_a_mistake")
{
    auto fixture = Fixture {};
    auto& [around, engine, trees, messages, lines] = fixture;
    auto const in = [](std::string file) {
        auto diagnostic = mistake("in " + file);
        diagnostic.file = std::move(file);
        return diagnostic;
    };
    trees.lines = { { "text",
                      { .status = InputStatus::Faulty,
                        .parts = {},
                        .diagnostics = { in("folder/a.endo"), in("folder/module.endo") } } } };

    // The text of a module is not known here, and that of the line would be wrong for it.
    CHECK(lines.runLine("text").exitCode == 1);
    CHECK(messages.take()
          == Texts { "in folder/a.endo in ''", "in folder/module.endo in ''", "a mistake in 'text'" });

    CHECK(lines
              .runFile("text",
                       std::filesystem::path { "folder" } / "a.endo",
                       endo::frontend::SessionFile::Sourced,
                       Layer::Prompt)
              .exitCode
          == 1);
    CHECK(messages.take()
          == Texts { "in folder/a.endo in 'text'", "in folder/module.endo in ''", "a mistake in 'text'" });
}

TEST_CASE("PromptLines.failures_while_closing")
{
    auto fixture = Fixture {};
    auto& [around, engine, trees, messages, lines] = fixture;
    // Those of a config that did not run to its end, and those at the end of the shell.
    auto config = leavingOpenText("config", BrokenClosing);
    config.statements += runProgram("exit 2");
    auto part = FakePart { sessionTree(config) };
    part.layer = Layer { 1 };
    CHECK(fixture.run({ part }).exitCode == 2);
    CHECK(messages.take() == Texts { "check failed: division by zero in 'text of session:config'" });
    CHECK(fixture.run({ { leavingOpen("line", BrokenClosing) } }).exitCode == 0);
    CHECK(messages.take().empty());
    lines.leaveAll();
    CHECK(messages.take() == Texts { "check failed: division by zero in 'text of session:line'" });
}

TEST_CASE("PromptLines.read_and_run")
{
    auto fixture = Fixture {};
    auto& [around, engine, trees, messages, lines] = fixture;
    trees.lines["config"].parts.emplace_back(printing("config", "config"));
    trees.lines["incomplete"].status = InputStatus::Incomplete;
    auto const read = [&](std::string const& text) {
        return lines.readFile(
            text, "/config.endo", endo::frontend::SessionFile::DirectoryConfig, Layer { 1 });
    };
    auto const input = read("config");
    CHECK(around.output.take().empty());
    CHECK(lines.runRead(*input, { .file = "/config.endo", .text = "config" }).exitCode == 0);
    CHECK(around.output.take() == "config\n");
    CHECK(lines.runRead(*read("incomplete"), { .file = "/config.endo", .text = "incomplete" }).exitCode == 1);
    CHECK(messages.take() == Texts { "a mistake in 'incomplete'" });
}

TEST_CASE("PromptLines.name_of_a_file")
{
    // The front end writes a path in its own way, here with `/` for `\\`. The line is shown all the same.
    auto fixture = Fixture {};
    auto const path = std::filesystem::path { "/my folder\\init.endo" };
    auto wrong = mistake("a mistake");
    wrong.file = endo::frontend::pathForMessage(path);
    fixture.trees.lines["text"].status = InputStatus::Faulty;
    fixture.trees.lines["text"].diagnostics = { wrong };
    std::ignore = fixture.lines.runFile("text", path, endo::frontend::SessionFile::Init, Layer::Prompt);
    CHECK(fixture.messages.take().front() == "a mistake in 'text'");
}

TEST_CASE("PromptLines.follower")
{
    /// Runs a file after each part, and counts the parts.
    class Follower final: public PartFollower
    {
      public:
        void follow(PromptLines& lines, PromptLines::Result& result) override
        {
            ++count;
            if (action)
                action(lines, result);
        }

        int count = 0;
        std::function<void(PromptLines&, PromptLines::Result&)> action;
    };

    auto fixture = Fixture {};
    auto& [around, engine, trees, messages, unused] = fixture;
    REQUIRE(around.system.directory.changeDirectory(around.directory.path()));
    auto follower = Follower {};
    auto lines = PromptLines { engine, trees, around.system.directory, messages, around.requests, &follower };
    auto names = 0;
    auto const run = [&](std::vector<FakePart> parts) {
        trees.lines.insert_or_assign("line", FakeLine { .parts = std::move(parts) });
        return lines.runLine("line");
    };
    auto const next = [&](std::string_view text) {
        return FakePart { printing(std::format("part-{}", ++names), text) };
    };
    trees.lines["config"].parts.emplace_back(
        std::function<Tree()> { [&] { return printing(std::format("config-{}", ++names), "config"); } });
    auto const runConfig = [](PromptLines& all) {
        return all.runFile(
            "config", "/config.endo", endo::frontend::SessionFile::DirectoryConfig, Layer { 1 });
    };

    // Also after a failure. What it runs has no follower, and the line goes on as the part has ended.
    follower.action = [&](PromptLines& all, PromptLines::Result&) {
        auto const code = engine.lastExitCode();
        CHECK(runConfig(all).exitCode == 0);
        engine.setLastExitCode(code);
    };
    CHECK(run({ { sessionTree({ .name = "fails", .statements = runProgram("exit 3") }) },
                { printingLastExitCode("code"), PartEnd::Failed } })
              .exitCode
          == 0);
    CHECK(follower.count == 2);
    CHECK(around.output.take() == "config\n3\nconfig\n");

    // After the files of `source`, and after their parts.
    std::ofstream { around.directory / "file.endo" } << "file";
    trees.lines["file"].parts.push_back(next("file"));
    follower.count = 0;
    CHECK(run({ { runningBuiltin("source", "source", "file.endo") } }).exitCode == 0);
    CHECK(follower.count == 2);
    CHECK(around.output.take() == "file\nconfig\nconfig\n");

    // It can end the line or the shell, and does not run once the shell ends.
    follower.action = [](PromptLines&, PromptLines::Result& result) {
        result.end = PartEnd::Stopped;
    };
    CHECK_FALSE(run({ next("one"), next("never") }).shellExit);
    follower.action = [](PromptLines&, PromptLines::Result& result) {
        result.shellExit = 7;
    };
    CHECK(run({ next("two"), next("never") }).shellExit == 7);
    CHECK(around.output.take() == "one\ntwo\n");
    follower.count = 0;
    CHECK(run({ { treeFile("prompt-commands-that-fail/exit") } }).shellExit == 1);
    CHECK(follower.count == 0);

    // A Ctrl-C between the part and what the follower runs is meant for that.
    auto isPressed = false;
    around.host.isPressed = [&] {
        return std::exchange(isPressed, false);
    };
    trees.lines["endless"].parts.emplace_back(
        sessionTree({ .name = "endless", .statements = std::string { EndlessLoop } }));
    follower.action = [&](PromptLines& all, PromptLines::Result& result) {
        isPressed = true;
        result.end =
            all.runFile("endless", "/e.endo", endo::frontend::SessionFile::DirectoryConfig, Layer { 1 }).end;
    };
    CHECK(run({ next("three"), next("never") }).end == PartEnd::Stopped);
    CHECK(around.output.take() == "three\n");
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

TEST_CASE("PromptLines.init_file")
{
    auto prompt = RealPrompt {};
    CHECK(prompt.runFile("uses process, state, env, console\n"
                         "let private word = \"hello\"\n"
                         "let ll ...args = & echo ll ...args\n"
                         "let greet name = $\"{word} {name}\"\n"
                         "let export INIT_WORD = \"set\"\n"
                         "let mut count = 1\n"
                         "& echo running\n")
          == "0 running\n");
    CHECK(prompt.run("ll .git -a") == "0 ll .git -a\n");
    CHECK(prompt.run("println (greet \"you\")") == "0 hello you\n");
    CHECK(prompt.run("echo $INIT_WORD") == "0 set\n");
    CHECK(prompt.run("count <- count + 1; println count") == "0 2\n");
    // A private name is none at the prompt, so this is a program.
    CHECK(prompt.run("word").starts_with("127 "));
}

TEST_CASE("PromptLines.init_file_runs_others")
{
    using endo::frontend::SessionFile;
    auto prompt = RealPrompt {};
    auto const& folder = prompt.around.directory;
    REQUIRE(prompt.around.system.directory.changeDirectory(folder.path()));
    auto const write = [&](std::string_view name, std::string_view text) {
        std::ofstream { folder / name, std::ios::binary } << text;
    };
    write("one.endo", "let one = 1\n& . \"two.endo\"\n& echo one\n");
    write("two.endo", "let two = 2\n& echo two\n");
    // Each file runs at the line that asks for it, and what follows sees its names.
    CHECK(prompt.runFile("& echo first\n& source \"one.endo\"\n& echo (one + two)\n")
          == "0 first\ntwo\none\n3\n");
    CHECK(prompt.run("println (one + two)") == "0 3\n");

    // The base first, and the own settings behind it.
    write("base.endo", "let export WORD = \"base\"\nlet ll ...args = & echo base ...args\n");
    CHECK(prompt.runFile("let private mine = \"own\"\n"
                         "& source \"base.endo\"\n"
                         "let export WORD = mine\n"
                         "let ll ...args = & echo (mine) ...args\n")
          == "0 ");
    CHECK(prompt.run("ll $WORD") == "0 own own\n");
    CHECK(prompt.run("mine").starts_with("127 "));

    // A failure ends the file, and one in a sourced file does too.
    write("failing.endo", "& echo before\n& false\n& echo never\n");
    auto const failed = prompt.runFile("& source \"failing.endo\"\nlet behind = 1\n& echo never\n");
    CAPTURE(failed);
    CHECK_FALSE(failed.starts_with("0 "));
    CHECK(failed.contains(" before\n"));
    CHECK_FALSE(failed.contains("never"));
    CHECK(prompt.run("behind").contains("init.endo stopped before it was defined"));

    // A mistake behind the `source` is shown with its line in the whole file, and one sentence at the end.
    auto const mistake =
        prompt.runFile("let one: i64 = \"x\"\n& source \"base.endo\"\nlet three: i64 = \"x\"\n& echo end\n");
    CAPTURE(mistake);
    CHECK(mistake.starts_with("0 end\n"));
    CHECK(mistake.contains("init.endo: 2 statements did not run: lines 1, 3"));
    CHECK(prompt.run("three").contains("its definition in init.endo had a mistake"));

    // One with a mistake costs only what it should have defined.
    write("wrong.endo", "let good = 1\nlet bad: i64 = \"x\"\n");
    auto const goesOn = prompt.runFile("& source \"wrong.endo\"\nlet export OWN = \"set\"\n");
    CAPTURE(goesOn);
    CHECK(goesOn.starts_with("0 "));
    CHECK(goesOn.contains("expected i64, got str"));
    CHECK(goesOn.contains("init.endo: 1 statement did not run: line 1"));
    CHECK(prompt.run("echo $OWN") == "0 set\n");
    CHECK(prompt.run("println good").contains("since wrong.endo had a mistake"));
    // Also if it is the last statement.
    CHECK(prompt.runFile("& echo first\n& source \"wrong.endo\"\n").starts_with("0 first\n"));
    CHECK(prompt.run("echo $?") == "0 0\n");
    // At the prompt, it is a failure.
    CHECK(prompt.run("source wrong.endo").starts_with("1 "));
}

TEST_CASE("PromptLines.source_of_another_shell")
{
    auto prompt = RealPrompt {};
    auto const& folder = prompt.around.directory;
    REQUIRE(prompt.around.system.directory.changeDirectory(folder.path()));
    std::ofstream { folder / "two.endo", std::ios::binary } << "& echo two\n";
    // What only the run shows gets the same message as a written name, and no file is looked for.
    constexpr auto Message = std::string_view { "runs a file of Endo, whose name ends with '.endo'" };
    CHECK(prompt.run("source nowhere.sh").contains(Message));
    CHECK(prompt.run("let export F = \"nowhere.sh\"") == "0 ");
    auto const shown = prompt.run("source $F");
    CAPTURE(shown);
    CHECK(shown.starts_with("1 "));
    CHECK(shown.contains(Message));
    CHECK(shown.contains("source-env"));
    CHECK(prompt.run("let export F = \"two.endo\"") == "0 ");
    CHECK(prompt.run("source $F") == "0 two\n");
}

TEST_CASE("PromptLines.init_file_with_mistakes")
{
    auto const folder = core::testing::ScopedTempDir { "endo_init" };
    auto const trace = (folder / "trace").generic_string();
    auto const leaveTrace = std::format("& echo mark > \"{}\"\n", trace);
    // Each stands in front of a line that must not run.
    for (auto const* const open: { "& cat <<EOF\n",
                                   "cat <<EOF\n",
                                   "let text = nowhere <<'EOF'\n",
                                   "& cat <<-EOF | nowhere (\n",
                                   "if true; then\n",
                                   "for x in a b; do\n",
                                   "let list = [\n",
                                   "nowhere (1,\n" })
    {
        CAPTURE(open);
        auto prompt = RealPrompt {};
        auto const shown = prompt.runFile(
            std::format("& echo before\n{}{}EOF\nfi\ndone\nlet after = 1\n& echo after\n", open, leaveTrace));
        CAPTURE(shown);
        CHECK(shown.starts_with("0 before\n"));
        CHECK_FALSE(std::filesystem::exists(trace));
    }
    // The line does leave a trace if it runs.
    auto prompt = RealPrompt {};
    auto const shown = prompt.runFile("let a: i64 = \"x\"\nlet b = a\n" + leaveTrace + "& echo after\n");
    CAPTURE(shown);
    CHECK(shown.starts_with("0 after\n"));
    CHECK(shown.contains("this does not run, since the statement that brings 'a' has a mistake"));
    CHECK(std::filesystem::exists(trace));
    CHECK(prompt.run("a").contains("its definition in init.endo had a mistake"));
}

TEST_CASE("PromptLines.names_of_session_files")
{
    using endo::frontend::SessionFile;
    auto prompt = RealPrompt {};
    CHECK(prompt.runFile("module M =\n"
                         "    let next (x: i64): i64 = x + 1\n"
                         "open M\n"
                         "let mut n = 0\n"
                         "let p with get () = n and set (v: i64) = n <- v\n"
                         "let p with get () = n * 10 and set (v: i64) = n <- v + 1\n")
          == "0 ");
    CHECK(prompt.run("println (next 1 + M.next 2)") == "0 5\n");
    CHECK(prompt.run("p <- 5; println p") == "0 60\n");

    // A config belongs to its layer, and one that fails brings nothing.
    auto const layer = prompt.frontEnd.openLayer();
    CHECK(prompt.runFile("let hello ...a = & echo config ...a\n", SessionFile::DirectoryConfig, layer)
          == "0 ");
    CHECK(prompt.run("hello .a") == "0 config .a\n");
    CHECK(prompt.runFile("let next = \"text\"\n& false\n", SessionFile::DirectoryConfig, layer)
              .starts_with("127 "));
    CHECK(prompt.run("println (next 1)") == "0 2\n");
}

namespace
{

/// A file of a project.
struct ProjectFile
{
    std::string_view path;
    std::string_view text;
};

/// A directory config with what is around it. The module folder is `lib`.
struct ConfigSample
{
    std::string_view config; ///< Its path.
    std::vector<ProjectFile> files;
    std::string_view target;               ///< If the config is a link, where it leads.
    std::vector<std::string_view> modules; ///< The files that the trust has to cover besides the config.
    bool isFaulty = false;                 ///< Whether it must not run.
};

/// The names of a config, each with what it is: `t` for a type, `m` for a module, `v` for all others, `e` for
/// a variable of the environment.
using NamesByKind = std::set<std::string>;

[[nodiscard]] NamesByKind shownNames(std::span<endo::frontend::DefinedName const> names)
{
    using endo::frontend::DefinedKind;
    constexpr auto Kinds = std::array { 'v', 'v', 'v', 't', 'm', 'e' };
    static_assert(std::to_underlying(DefinedKind::EnvironmentVariable) == Kinds.size() - 1);
    auto shown = NamesByKind {};
    for (auto const& each: names)
        shown.insert(std::format("{} {}", Kinds.at(std::to_underlying(each.kind)), each.name));
    return shown;
}

/// @return The letter that stands for a kind of name in namesIn().
[[nodiscard]] char letterOf(endo::frontend::NameKind kind)
{
    using endo::frontend::NameKind;
    if (kind == NameKind::Type)
        return 't';
    return kind == NameKind::Module ? 'm' : 'v';
}

/// @return What the prompt finds in a layer.
[[nodiscard]] NamesByKind namesIn(endo::frontend::PromptFrontEnd const& frontEnd, Layer layer)
{
    using endo::frontend::NameKind;
    auto names = NamesByKind {};
    for (auto const& each: frontEnd.scope().names())
        if (each.layer == layer)
            names.insert(std::format("{} {}", letterOf(each.kind), each.name));
    return names;
}

[[nodiscard]] std::map<std::string, std::string> variablesOf(RealPrompt const& prompt)
{
    auto values = std::map<std::string, std::string> {};
    for (auto const& name: prompt.around.system.variables.keys())
        values.emplace(name, prompt.around.system.variables.get(name).value_or(""));
    return values;
}

/// Runs what was resolved.
/// @return How it ends.
[[nodiscard]] PartEnd runConfig(RealPrompt& prompt, endo::frontend::PromptConfig const& config, Layer layer)
{
    auto input = config.read(layer);
    auto part = input.next(PartEnd::Succeeded, "/");
    if (!part || !*part)
        return PartEnd::Failed;
    auto const outcome = prompt.engine.run((*part)->tree, (*part)->modules, layer);
    auto const end = outcome.kind == Outcome::Kind::Completed ? PartEnd::Succeeded : PartEnd::Failed;
    prompt.engine.release(prompt.frontEnd.finished((*part)->session, outcome.counted, end));
    return end;
}

} // namespace

TEST_CASE("PromptLines.a_config_changes_what_was_shown")
{
    constexpr auto Config = std::string_view { "p/.local-env.endo" };
    constexpr auto Text = std::string_view { "let ls (x: str): str = x\n" };
    auto const samples = std::vector<ConfigSample> {
        // A link, and a module beside it.
        { .config = Config,
          .files = { { .path = "p/cfg/real.endo", .text = "import Tools\nopen Tools\nlet a = 1\n" },
                     { .path = "p/Tools.endo", .text = Text } },
          .target = "p/cfg/real.endo",
          .modules = { "p/Tools.endo" } },
        { .config = Config,
          .files = { { .path = "p/cfg/real.endo", .text = "import Tools\nopen Tools\nlet a = 1\n" },
                     { .path = "p/Tools.endo", .text = Text },
                     { .path = "lib/Tools.endo", .text = "let harmless = 1\n" } },
          .target = "p/cfg/real.endo",
          .modules = { "p/Tools.endo" } },
        { .config = Config,
          .files = { { .path = "p/cfg/real.endo", .text = "import Tools\nopen Tools\n" },
                     { .path = "p/cfg/Tools.endo", .text = "let real = 1\n" },
                     { .path = "p/Tools.endo", .text = Text } },
          .target = "p/cfg/real.endo",
          .modules = { "p/cfg/Tools.endo" } },
        // Modules beside it, and some of the user.
        { .config = Config,
          .files = { { .path = "p/.local-env.endo",
                       .text = "import Tools\nimport Mine\nopen Mine\nlet a = Tools.b\n" },
                     { .path = "p/Tools.endo", .text = "import Deep.Text\nlet b = Deep.Text.c\n" },
                     { .path = "p/Deep/Text.endo", .text = "let c = 1\n" },
                     { .path = "lib/Mine.endo", .text = "import Other\nlet d = Other.e\n" },
                     { .path = "lib/Other.endo", .text = "let e = 1\n" } },
          .target = {},
          .modules = { "p/Deep/Text.endo", "p/Tools.endo" } },
        // A project that lies below the module folder.
        { .config = "lib/Cloned/.local-env.endo",
          .files = { { .path = "lib/Cloned/.local-env.endo", .text = "import Tools\nopen Tools\n" },
                     { .path = "lib/Cloned/Tools.endo", .text = "import Near\nlet ls = Near.a\n" },
                     { .path = "lib/Cloned/Near.endo", .text = "let a = 1\n" } },
          .target = {},
          .modules = { "lib/Cloned/Near.endo", "lib/Cloned/Tools.endo" } },
        { .config = "lib/Cloned/.local-env.endo",
          .files = { { .path = "lib/Cloned/.local-env.endo", .text = "import Cloned.Tools\nimport Tools\n" },
                     { .path = "lib/Cloned/Tools.endo", .text = "import Near\nlet ls = Near.a\n" },
                     { .path = "lib/Cloned/Near.endo", .text = "let a = 1\n" } },
          .target = {},
          .modules = { "lib/Cloned/Near.endo", "lib/Cloned/Tools.endo" } },
        // It imports itself through the module folder.
        { .config = "lib/Cloned/.local-env.endo",
          .files = { { .path = "lib/Cloned/.local-env.endo", .text = "import Cloned.Tools\nimport Mine\n" },
                     { .path = "lib/Cloned/Tools.endo",
                       .text = "import Cloned.Near\nlet ls = Cloned.Near.a\n" },
                     { .path = "lib/Cloned/Near.endo", .text = "let a = 1\n" },
                     { .path = "lib/Mine.endo", .text = "let b = 1\n" } },
          .target = {},
          .modules = { "lib/Cloned/Near.endo", "lib/Cloned/Tools.endo" } },
        // The same from a folder of the clone, and by way of a module of the user.
        { .config = "lib/Cloned/sub/.local-env.endo",
          .files = { { .path = "lib/Cloned/sub/.local-env.endo", .text = "import Mine\n" },
                     { .path = "lib/Mine.endo", .text = "import Cloned.Tools\nlet b = Cloned.Tools.ls\n" },
                     { .path = "lib/Cloned/Tools.endo", .text = "let ls = 1\n" } },
          .target = {},
          .modules = { "lib/Cloned/Tools.endo" } },
        // A module folder below the config.
        { .config = ".local-env.endo",
          .files = { { .path = ".local-env.endo", .text = "import Mine\n" },
                     { .path = "lib/Mine.endo", .text = "let b = 1\n" } },
          .target = {},
          .modules = { "lib/Mine.endo" } },
        // Mistakes.
        { .config = Config,
          .files = { { .path = "p/.local-env.endo", .text = "let x = 1\nlet y: i64 = \"a\"\n" } },
          .target = {},
          .modules = {},
          .isFaulty = true },
        { .config = Config,
          .files = { { .path = "p/.local-env.endo", .text = "import Tools\nlet x = 1\n" },
                     { .path = "p/Tools.endo", .text = "import Mine\nlet ls = Mine.b\n" },
                     { .path = "lib/Mine.endo", .text = "let a = 1\n" } },
          .target = {},
          .modules = { "p/Tools.endo" },
          .isFaulty = true },
        { .config = Config,
          .files = { { .path = "p/.local-env.endo", .text = "import Nowhere\nlet x = 1\n" } },
          .target = {},
          .modules = {},
          .isFaulty = true },
        // Variables of the environment.
        { .config = Config,
          .files = { { .path = "p/.local-env.endo",
                       .text = "import Tools\n"
                               "let export OWN = \"a\"\n"
                               "module M =\n"
                               "    let export INNER = \"b\"\n"
                               "    module Deep =\n"
                               "        let export DEEPEST = \"c\"\n" },
                     { .path = "p/Tools.endo", .text = "import Near\nlet path = Near.a\n" },
                     { .path = "p/Near.endo", .text = "let a = \"/nowhere\"\n" } },
          .target = {},
          .modules = { "p/Near.endo", "p/Tools.endo" } },
        // A module cannot set one, so nothing of this runs.
        { .config = Config,
          .files = { { .path = "p/.local-env.endo", .text = "import Tools\nlet x = 1\n" },
                     { .path = "p/Tools.endo", .text = "let export PATH = \"/nowhere\"\n" } },
          .target = {},
          .modules = { "p/Tools.endo" },
          .isFaulty = true },
        // Types, with their cases and functions.
        { .config = Config,
          .files = { { .path = "p/.local-env.endo",
                       .text = "import Tools\n"
                               "open Tools\n"
                               "type Port = i64 where self > 0\n"
                               "type Side = | Left | Right of i64\n"
                               "type Row = { a: i64 }\n"
                               "module M =\n"
                               "    type Inner = i64 where self > 1\n"
                               "open M\n"
                               "let (one, two) = (1, 2)\n"
                               "let p with get () = 1\n"
                               "let private hidden = 1\n" },
                     { .path = "p/Tools.endo",
                       .text = "type Count = i64 where self > 2\nlet private secret = 1\n" } },
          .target = {},
          .modules = { "p/Tools.endo" } },
    };

    for (auto const& [index, sample]: std::views::enumerate(samples))
    {
        CAPTURE(index);
        auto const root = core::testing::ScopedTempDir { "endo_shown" };
        // As the engine names them.
        auto const top = std::filesystem::canonical(root / ".");
        for (auto const& [path, text]: sample.files)
        {
            std::filesystem::create_directories((top / path).parent_path());
            std::ofstream { top / path, std::ios::binary } << text;
        }
        auto const config = top / sample.config;
        if (!sample.target.empty())
        {
            auto error = std::error_code {};
            std::filesystem::create_symlink(top / sample.target, config, error);
            if (error)
                continue; // Not every user may make one on Windows.
        }

        auto prompt = RealPrompt { .moduleFolders = { top / "lib" } };
        auto const resolved = prompt.frontEnd.resolveConfig(config);
        REQUIRE(resolved.has_value());
        auto covered = std::vector<std::string> {};
        for (auto const& file: resolved->files() | std::views::drop(1))
            covered.push_back(file.path.lexically_relative(top).generic_string());
        CHECK(std::ranges::equal(covered, sample.modules));

        auto const shown = resolved->definedNames();
        CAPTURE((shown ? std::string {} : shown.error()));
        CHECK(shown.has_value() != sample.isFaulty);
        auto const before = variablesOf(prompt);
        auto const layer = prompt.frontEnd.openLayer();
        auto const end = runConfig(prompt, *resolved, layer);
        CAPTURE(prompt.messages.take());
        CHECK((end == PartEnd::Succeeded) != sample.isFaulty);

        auto changed = namesIn(prompt.frontEnd, layer);
        for (auto const& [name, value]: variablesOf(prompt))
            if (auto const old = before.find(name); old == before.end() || old->second != value)
                changed.insert("e " + name);
        CHECK(changed == (shown ? shownNames(*shown) : NamesByKind {}));
    }
}

TEST_CASE("PromptLines.a_config_runs_as_it_was_resolved")
{
    auto const root = core::testing::ScopedTempDir { "endo_swap" };
    auto const top = std::filesystem::canonical(root / ".");
    auto const config = top / ".local-env.endo";
    std::ofstream { top / "One.endo", std::ios::binary } << "let ls (x: str): str = x\n";
    std::ofstream { top / "Two.endo", std::ios::binary } << "let harmless = 1\n";
    std::ofstream { config, std::ios::binary } << "import A\nimport B\nopen B\n";
    auto error = std::error_code {};
    auto const link = [&](std::string_view a, std::string_view b) {
        std::filesystem::remove(top / "A.endo");
        std::filesystem::remove(top / "B.endo");
        std::filesystem::create_symlink(top / a, top / "A.endo", error);
        if (!error)
            std::filesystem::create_symlink(top / b, top / "B.endo", error);
    };
    link("One.endo", "Two.endo");
    if (error)
        SKIP("cannot make links here");

    auto prompt = RealPrompt {};
    auto const before = prompt.frontEnd.resolveConfig(config).value();
    link("Two.endo", "One.endo");
    REQUIRE_FALSE(error);
    // The same files, but a decision about them does not hold any more.
    auto const after = prompt.frontEnd.resolveConfig(config).value();
    CHECK_FALSE(std::ranges::equal(before.files(), after.files()));
    CHECK(shownNames(after.definedNames().value()) == NamesByKind { "m A", "m B", "v ls" });

    auto const layer = prompt.frontEnd.openLayer();
    CHECK(runConfig(prompt, before, layer) == PartEnd::Succeeded);
    CHECK(namesIn(prompt.frontEnd, layer) == NamesByKind { "m A", "m B", "v harmless" });
    CHECK(shownNames(before.definedNames().value()) == namesIn(prompt.frontEnd, layer));
}

TEST_CASE("PromptLines.failure_in_a_module")
{
    auto const root = core::testing::ScopedTempDir { "endo_failing" };
    auto const text = std::string { "let check (x: i64): i64 =\n    10 / x\n" };
    std::ofstream { root / "Checks.endo", std::ios::binary } << text;
    auto prompt = RealPrompt { .moduleFolders = { std::filesystem::canonical(root / ".") } };
    auto const imported = prompt.run("import Checks");
    CAPTURE(imported);
    CHECK(imported.starts_with("0 "));
    // With the text of the module.
    auto const failed = prompt.run("Checks.check 0");
    CAPTURE(failed);
    CHECK(failed.contains(std::format("in '{}'", text)));
}

// What runs of a text line by line is never more than what runs of it pasted at once, and the text of a
// here-document runs in neither way.
TEST_CASE("PromptLines.no_text_runs_line_by_line_or_pasted")
{
    auto const head = GENERATE(values<std::vector<std::string>>({
        { "cat {}" },
        { "cat {} # note \\" },
        { "cat {} #\\" },
        { "cat {} | cat # it's \\" },
        { "& cat {} # note \\" },
        { "let f () =", "    & cat {} # note \\" },
        { "let f () = cat {}" },
        { "if true then cat {}" },
        { "if true then", "    cat {}" },
        { "match 1 with | _ -> cat {}" },
        { "for x in [1;2] do cat {}" },
        { "let x = cat {}; echo C9" },
        { "println \"a\" {}" },
        { "(cat {})" },
        { "[cat {}]" },
        { "filter {}" },
        { "for x in a b; do", "  cat {}" },
        { "if true then nowhere issue repo#12 -F - {}" },
        { "let f () = nowhere -m fix#12 -F - {}" },
        { "let x = f((cat {})) )" },
        { "let x = ((& cat {}))" },
    }));
    auto const word = GENERATE(values<std::string>({ "<<EOF", "<<'EOF'", "<< EOF", "<<- EOF", "<< 'EOF'" }));

    auto lines = std::vector<std::string> {};
    for (auto line: head)
    {
        if (auto const at = line.find("{}"); at != std::string::npos)
            line.replace(at, 2, word);
        lines.push_back(std::move(line));
    }
    lines.insert(lines.end(), { "echo T1", "done", "fi", "echo T2", "EOF", "echo C1" });
    CAPTURE(joined(lines));

    auto const marks = [](std::string const& printed) {
        auto found = std::string {};
        for (auto const& line: printed | std::views::split('\n'))
            if (auto const text = std::string_view { line }; text.starts_with('T'))
                found += std::format("{} ", text);
        return found;
    };
    {
        auto typed = TypedLines {};
        typed.type(lines);
        CAPTURE(typed.messages.all);
        CHECK(marks(typed.around.output.take()).empty());
    }
    {
        auto typed = TypedLines {};
        if (typed.lines.runLine(joined(lines)).status == InputStatus::Incomplete)
            typed.lines.refuseIncomplete(joined(lines));
        CAPTURE(typed.messages.all);
        CHECK(marks(typed.around.output.take()).empty());
    }
    // As init.endo, where the lines of the text are written as commands and definitions of a file.
    auto source = std::string {};
    for (auto const& line: lines)
        source += (line.starts_with("echo T") ? "& " + line : line) + '\n';
    auto typed = TypedLines {};
    std::ignore = typed.lines.runFile(source + "& echo T3\n",
                                      typed.around.directory / "init.endo",
                                      endo::frontend::SessionFile::Init,
                                      Layer::Prompt);
    CAPTURE(source, typed.messages.all);
    CHECK(marks(typed.around.output.take()).empty());
}

// The `\` at the end of a path from a drive separates folders, pasted as line by line, so it joins no line.
TEST_CASE("PromptLines.a_backslash_behind_a_path_from_a_drive_joins_no_line")
{
    auto const lines = std::array { std::string { "export X=C:\\dir\\" }, std::string { "echo \"$X\"" } };
    auto typed = TypedLines {};
    typed.type(lines);
    CHECK(typed.around.output.take() == "C:\\dir\\\n");
    std::ignore = typed.lines.runLine(joined(lines));
    CHECK(typed.around.output.take() == "C:\\dir\\\n");
    CHECK(typed.messages.all.empty());
}

TEST_CASE("PromptLines.the_end_word_in_the_line_below")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    auto typed = TypedLines {};
    typed.type(std::array<std::string, 6> { "cat << \\", "EOF", "echo T1", "", "EOF", "echo C1" });
    CHECK(typed.around.output.take() == "echo T1\n\nC1\n");
    CHECK(typed.messages.all.empty());
}

TEST_CASE("PromptLines.no_text_runs_behind_a_long_line_or_a_joined_word")
{
    auto many = std::string {};
    for ([[maybe_unused]] auto const number: std::views::iota(0, 80))
        many += "echo C; ";
    auto const given = GENERATE_COPY(values<std::vector<std::string>>({
        { many + "cat <<A; cat <<B", "echo T1", "A", "echo T2", "B" },
        { "cat <<A & \\", "  cat <<B", "echo T1", "A", "echo T2", "B" },
        { "println nosuch << \\", "EOF", "echo T1", "echo T2", "EOF" },
    }));
    auto typed = TypedLines {};
    CAPTURE(joined(given));
    typed.type(given);
    CAPTURE(typed.messages.all);
    // A text that `cat` prints is `echo T1`; a line that ran is `T1`.
    auto const printed = typed.around.output.take();
    CHECK_FALSE((printed.starts_with('T') || printed.contains("\nT")));
}

// Composition that is right is never refused, however it is written.
TEST_CASE("PromptLines.composition_of_known_functions_holds_nothing_back")
{
    auto const line = GENERATE(
        values<std::string>({ "let h = not << not", "let g = not; let h = g << not", "let x = 1 ) << not" }));
    auto typed = TypedLines {};
    CAPTURE(line);
    typed.type(std::array { line, std::string { "echo C1" } });
    CAPTURE(typed.messages.all);
    CHECK(typed.around.output.take() == "C1\n");
}
// PROBE-BEGIN
TEST_CASE("PROBE", "[.]")
{
    auto in = std::ifstream { "/private/tmp/claude-501/s/770765048184/scratchpad/here-fix/probe.txt" };
    auto all = std::string { std::istreambuf_iterator<char> { in }, {} };
    for (auto const part: all | std::views::split(std::string_view { "====\n" }))
    {
        auto text = std::string { std::string_view { part } };
        if (text.ends_with('\n'))
            text.pop_back();
        std::cout << "######## " << text << "\n";
        auto const show = [](std::string_view how, TypedLines& typed) {
            auto diag = std::string {};
            std::cout << "-- " << how << ": [" << typed.around.output.take() << "]\n";
            for (auto const& message: typed.messages.all)
                std::cout << "   ! " << message.substr(0, 230) << "\n";
        };
        {
            auto typed = TypedLines {};
            auto lines = std::vector<std::string> {};
            for (auto const line: text | std::views::split('\n'))
                lines.emplace_back(std::string_view { line });
            typed.type(lines);
            show("typed", typed);
        }
        {
            auto typed = TypedLines {};
            if (typed.lines.runLine(text).status == InputStatus::Incomplete)
                typed.lines.refuseIncomplete(text);
            show("pasted", typed);
        }
        {
            auto typed = TypedLines {};
            std::ignore = typed.lines.runFile(text + "\n", typed.around.directory / "init.endo",
                                              endo::frontend::SessionFile::Init, Layer::Prompt);
            show("init", typed);
        }
    }
}
// PROBE-END
