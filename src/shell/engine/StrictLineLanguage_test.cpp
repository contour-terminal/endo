// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/StrictLineLanguage.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <ide/TestAnalysis.hpp>

using namespace endo;
using namespace endo::engine;
using core::tui::HighlightCategory;
using core::tui::completer::CompletionItem;
using frontend::HighlightKind;
using frontend::InputStatus;
using ide::testing::marked;

namespace
{

/// Reads lines as files are read, so a command starts with `&`.
class TestReader final: public LineReader
{
  public:
    [[nodiscard]] LineLook look(std::string_view /*text*/) override { return seen; }

    [[nodiscard]] std::optional<frontend::Analysis> examine(std::string text,
                                                            frontend::SourcePosition /*position*/) override
    {
        ++examined;
        if (text.starts_with('#'))
            return std::nullopt;
        return _workspace.analyzer().analyze("/p/line.endo", std::move(text));
    }

    [[nodiscard]] std::vector<frontend::VisibleName> names() override { return earlier; }

    [[nodiscard]] std::vector<std::string> modulesIn(std::string_view folder) override
    {
        return _workspace.analyzer().modulesIn(folder, "/p/line.endo");
    }

    LineLook seen;                              ///< What look() returns.
    std::vector<frontend::VisibleName> earlier; ///< What names() returns.
    int examined = 0;                           ///< How many times a line was read.

  private:
    ide::testing::Workspace _workspace { { { .path = "/lib/Tools.endo",
                                             .content = "let twice n = n * 2\n" } } };
};

class TestWords final: public CommandWords
{
  public:
    [[nodiscard]] std::vector<CompletionItem> complete(ide::CompletionSpot const& /*spot*/,
                                                       std::string_view /*text*/,
                                                       std::size_t /*cursor*/) override
    {
        return offered;
    }

    [[nodiscard]] std::optional<std::string> earlierLine(std::string_view /*text*/) override { return line; }

    [[nodiscard]] std::vector<std::string> takeErrors() override { return {}; }

    std::vector<CompletionItem> offered; ///< What complete() returns.
    std::optional<std::string> line;     ///< What earlierLine() returns.
};

struct Prompt
{
    TestReader reader;
    TestWords words;
    StrictLineLanguage language { reader, frontend::Catalogue::builtIn(), words };

    /// @param text A line with a `^` at the cursor.
    [[nodiscard]] bool offers(std::string_view text, std::string_view name)
    {
        auto const source = marked(text).source;
        return std::ranges::contains(language.complete(source, text.find('^')), name, &CompletionItem::text);
    }

    [[nodiscard]] std::string inserted(std::string_view text, std::string_view candidate)
    {
        auto const source = marked(text).source;
        return language.inserted(source, text.find('^'), candidate);
    }

    [[nodiscard]] std::optional<std::string> suggested(std::string_view text)
    {
        auto const source = marked(text).source;
        return language.suggest(source, text.find('^'));
    }
};

[[nodiscard]] frontend::SourceRange columns(uint32_t start, uint32_t end)
{
    return { .line = 1, .column = start, .endLine = 1, .endColumn = end };
}

[[nodiscard]] frontend::Diagnostic mistake(std::string message, std::string file, std::string hint)
{
    return { .severity = frontend::Severity::Error,
             .message = std::move(message),
             .file = std::move(file),
             .range = columns(3, 5),
             .hint = std::move(hint) };
}

} // namespace

TEST_CASE("StrictLineLanguage: colours count grapheme clusters", "[strict-line]")
{
    auto prompt = Prompt {};
    // The umlaut has two code points, so columns, bytes and clusters differ.
    prompt.reader.seen.highlights = { { .range = columns(1, 4), .kind = HighlightKind::String },
                                      { .range = columns(5, 6), .kind = HighlightKind::Command } };
    using enum HighlightCategory;
    CHECK(prompt.language.coloursOf("au\u0308 b") == std::vector { String, String, Default, Function });
}

TEST_CASE("StrictLineLanguage: mistakes of a line", "[strict-line]")
{
    auto prompt = Prompt {};
    prompt.reader.seen = { .status = InputStatus::Faulty,
                           .diagnostics = { mistake("in the line", "", "do this"),
                                            mistake("in a module", "/lib/Tools.endo", "") },
                           .highlights = {} };
    auto const found = prompt.language.mistakesIn("a bc");
    REQUIRE(found.size() == 1);
    CHECK(found[0].message == "in the line");
    CHECK(found[0].suggestions == std::vector<std::string> { "do this" });
    CHECK(found[0].start.line == 0);
    CHECK(found[0].start.character == 2);
    CHECK(found[0].end.character == 4);

    prompt.reader.seen.status = InputStatus::Incomplete;
    CHECK(prompt.language.mistakesIn("a bc").empty());
    CHECK(prompt.language.isIncomplete("a bc"));
}

TEST_CASE("StrictLineLanguage: names in an expression", "[strict-line]")
{
    auto prompt = Prompt {};
    prompt.reader.earlier = {
        { .name = "earlier", .kind = frontend::NameKind::Value, .type = "i64" },
        { .name = "double", .kind = frontend::NameKind::Value, .type = "i64 -> i64" },
        { .name = "Shape", .kind = frontend::NameKind::Type, .type = "" },
    };
    CHECK(prompt.offers("let a = ear^", "earlier"));
    CHECK(prompt.offers("let abc = 1\nab^", "abc"));
    CHECK(prompt.offers("1 |> dou^", "double"));
    CHECK_FALSE(prompt.offers("1 |> ear^", "earlier"));
    CHECK(prompt.offers("let a: Sha^", "Shape"));
    CHECK_FALSE(prompt.offers("let a = Sha^", "Shape"));
    CHECK(prompt.offers("let a = [1]\na.^", "length"));
    CHECK(prompt.offers("import To^", "Tools"));
    CHECK_FALSE(prompt.offers("let a = ear^", "abc"));
    CHECK_FALSE(prompt.offers("# ear^", "earlier"));
}

TEST_CASE("StrictLineLanguage: words of a command", "[strict-line]")
{
    auto prompt = Prompt {};
    prompt.reader.earlier = { { .name = "earlier", .kind = frontend::NameKind::Value, .type = "i64" } };
    prompt.words.offered = { { .text = "eager", .score = 50 } };
    // The first word can be a program, a command of Endo, or a name.
    CHECK(prompt.offers("& ea^", "eager"));
    CHECK(prompt.offers("& ea^", "earlier"));
    CHECK(prompt.offers("& c^", "cd"));
    CHECK(prompt.offers("& ls ea^", "eager"));
    CHECK_FALSE(prompt.offers("& ls ea^", "earlier"));
    CHECK_FALSE(prompt.offers("let a = ea^", "eager"));
}

TEST_CASE("StrictLineLanguage: a candidate gets the quotes that it needs", "[strict-line]")
{
    auto prompt = Prompt {};
    CHECK(prompt.inserted("& cat my^", "myfile") == "& cat myfile");
    CHECK(prompt.inserted("& cat my^", "my file") == "& cat \"my file\"");
    CHECK(prompt.inserted("& cat my^", "my dir/") == "& cat \"my dir/");
    CHECK(prompt.inserted("& cat 'my^", "my file") == "& cat 'my file'");
    CHECK(prompt.inserted("& cat 'my^'", "my dir/") == "& cat 'my dir/'");
    CHECK(prompt.inserted("& cat 'my^' b", "my file") == "& cat 'my file' b");
    CHECK(prompt.inserted("& cat ~/my^", "~/my file") == "& cat ~/\"my file\"");
    CHECK(prompt.inserted("& cat a^ b", "abc") == "& cat abc b");
    CHECK(prompt.inserted("let a = ear^", "earlier") == "let a = earlier");
}

TEST_CASE("StrictLineLanguage: the grey suggestion", "[strict-line]")
{
    auto prompt = Prompt {};
    prompt.reader.earlier = { { .name = "earlier", .kind = frontend::NameKind::Value, .type = "i64" } };
    CHECK(prompt.suggested("let a = ear^") == "lier");
    CHECK(prompt.suggested("let a = ^") == std::nullopt);
    CHECK(prompt.suggested("^") == std::nullopt);

    prompt.words.offered = { { .text = "my file", .score = 50 } };
    CHECK(prompt.suggested("& cat my^") == std::nullopt);

    prompt.words.line = "let a = early + 1";
    CHECK(prompt.suggested("let a = ear^") == "ly + 1");
}

TEST_CASE("StrictLineLanguage: a line is read once for one completion", "[strict-line]")
{
    auto prompt = Prompt {};
    auto const line = std::string { "& cat my" };
    std::ignore = prompt.language.complete(line, line.size());
    CHECK(prompt.language.wordBefore(line, line.size()) == "my");
    std::ignore = prompt.language.inserted(line, line.size(), "myfile");
    CHECK(prompt.reader.examined == 1);
}

TEST_CASE("StrictLineLanguage: what the mouse is on", "[strict-line]")
{
    auto prompt = Prompt {};
    auto const text = prompt.language.describe("let abc = 1\nabc", { .line = 1, .character = 1 });
    REQUIRE(text);
    CHECK(text->contains("abc: i64"));
    CHECK_FALSE(prompt.language.describe("# abc", { .line = 0, .character = 3 }));
}
