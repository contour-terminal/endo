// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/PromptLineReader.hpp>
#include <shell/engine/StrictLineLanguage.hpp>

#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <frontend/syntax/PromptLine.hpp>
#include <frontend/syntax/TestWordScope.hpp>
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

/// Reads the parts of a line with the rules of the prompt. Values of earlier commands decide what a line is,
/// but their types are not known.
class TestReader final: public LineReader
{
  public:
    [[nodiscard]] LineLook look(std::string_view /*text*/) override { return seen; }

    [[nodiscard]] std::optional<frontend::Analysis> examine(std::string text,
                                                            frontend::SourcePosition position) override
    {
        ++examined;
        auto diagnostics = frontend::Diagnostics { "" };
        auto line = parseLine(text, frontend::syntax::testing::TestWordScope { scope }, diagnostics);
        auto const part = std::ranges::find_if(line.parts, [&](frontend::syntax::LinePart const& each) {
            return position < frontend::endOf(each.range);
        });
        // Behind an error, the last part is the one with it.
        auto const isBehindError = part == line.parts.end() && diagnostics.hasErrors() && !line.parts.empty();
        if (part == line.parts.end() && !isBehindError)
            return std::nullopt;
        auto const& catalogue = frontend::Catalogue::builtIn();
        auto typed = infer(resolve(std::move((isBehindError ? line.parts.back() : *part).file),
                                   typedtree::FileKind::Session,
                                   catalogue,
                                   {},
                                   diagnostics),
                           catalogue,
                           {},
                           diagnostics);
        return analysisOf({ .name = {},
                            .source = std::move(text),
                            .typed = std::move(typed),
                            .imported = {},
                            .modules = {},
                            .diagnostics = {},
                            .faultyModules = {} },
                          {},
                          catalogue);
    }

    [[nodiscard]] std::vector<frontend::VisibleName> names() override { return earlier; }

    [[nodiscard]] std::vector<std::string> modulesIn(std::string_view folder) override
    {
        return _workspace.analyzer().modulesIn(folder, "/p/line.endo");
    }

    LineLook seen;                                        ///< What look() returns.
    std::vector<frontend::VisibleName> earlier;           ///< What names() returns.
    std::string scope = "let earlier = 1 ; let xs = [1]"; ///< What earlier commands have defined.
    int examined = 0;                                     ///< How many times a line was read.

  private:
    ide::testing::Workspace _workspace { { { .path = "/lib/Tools.endo",
                                             .content = "let twice n = n * 2\n" } } };
};

class TestWords final: public CommandWords
{
  public:
    [[nodiscard]] std::vector<CompletionItem> complete(ide::CompletionSpot const& spot,
                                                       std::string_view /*text*/,
                                                       std::size_t /*cursor*/,
                                                       Purpose /*purpose*/) override
    {
        places.push_back(spot.place);
        return offered;
    }

    [[nodiscard]] std::optional<std::string> earlierLine(std::string_view /*text*/) override { return line; }

    [[nodiscard]] std::vector<std::string> takeErrors() override { return {}; }

    std::vector<CompletionItem> offered;      ///< What complete() returns.
    std::vector<ide::CompletionPlace> places; ///< Those that it was called for.
    std::optional<std::string> line;          ///< What earlierLine() returns.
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
        return language.inserted(source, text.find('^'), candidate).text;
    }

    /// @return The line with a `^` at the new cursor.
    [[nodiscard]] std::string edited(std::string_view text, std::string_view candidate)
    {
        auto line = language.inserted(marked(text).source, text.find('^'), candidate);
        return line.text.insert(line.cursor, "^");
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
    CHECK(prompt.offers("let abc = 1 in ab^", "abc"));
    CHECK(prompt.offers("1 |> dou^", "double"));
    CHECK_FALSE(prompt.offers("1 |> ear^", "earlier"));
    CHECK(prompt.offers("let a: Sha^", "Shape"));
    CHECK_FALSE(prompt.offers("let a = Sha^", "Shape"));
    CHECK(prompt.offers("let a = [1].^", "length"));
    CHECK(prompt.offers("import To^", "Tools"));
    CHECK_FALSE(prompt.offers("let a = ear^", "abc"));
    CHECK_FALSE(prompt.offers("# ear^", "earlier"));
}

TEST_CASE("StrictLineLanguage: descriptions and order of names", "[strict-line]")
{
    auto const value = [](std::string name, std::string type) {
        return frontend::VisibleName { .name = std::move(name),
                                       .kind = frontend::NameKind::Value,
                                       .type = std::move(type) };
    };
    auto prompt = Prompt {};
    prompt.reader.earlier = { value("add", "i64 -> i64 -> i64"), value("calculateSum", "list<i64> -> i64"),
                              value("myValue", "str"),           value("println", "str -> str"),
                              value("sortedNames", "list<str>"), value("total", "i64 -> i64"),
                              value("totalCount", "i64") };

    struct Row
    {
        std::string_view line;        ///< With `^` at the cursor.
        std::string_view first;       ///< The best candidate; empty for none at all.
        std::string_view description; ///< What is shown beside it.
        std::string_view second;      ///< The next one, with a lower score; empty if it does not matter.
    };

    auto const row = GENERATE(values<Row>({
        // The type describes a function and a value.
        { .line = "ad^", .first = "add", .description = "i64 -> i64 -> i64", .second = "" },
        { .line = "println my^", .first = "myValue", .description = "str", .second = "" },
        // The letters need not follow each other.
        { .line = "calSum^", .first = "calculateSum", .description = "list<i64> -> i64", .second = "" },
        // The whole name comes before a longer one.
        { .line = "total^", .first = "total", .description = "i64 -> i64", .second = "totalCount" },
        // A name of the user comes before one of the library, and replaces one that is called the same.
        { .line = "let a = sorte^", .first = "sortedNames", .description = "list<str>", .second = "" },
        { .line = "let a = printl^", .first = "println", .description = "str -> str", .second = "" },
        // Without a type, as for a word of the language, nothing is shown.
        { .line = "whil^", .first = "while", .description = "", .second = "" },
        { .line = "zzz_unlikely^", .first = "", .description = "", .second = "" },
        // In these places, names are no candidates.
        { .line = "ls -tot^", .first = "", .description = "", .second = "" },
        { .line = "ls > tot^", .first = "", .description = "", .second = "" },
        { .line = "cat tot^", .first = "", .description = "", .second = "" },
        { .line = "cat ./tot^", .first = "", .description = "", .second = "" },
    }));
    CAPTURE(row.line);
    auto const source = marked(row.line).source;
    auto const found = prompt.language.complete(source, row.line.find('^'));
    REQUIRE(found.empty() == row.first.empty());
    if (found.empty())
        return;
    CHECK(found[0].text == row.first);
    CHECK(found[0].description == row.description);
    CHECK(std::ranges::count(found, row.first, &CompletionItem::text) == 1);
    // The letters that fit are marked if they are not the start.
    auto const isStart = row.first.starts_with(source.substr(source.rfind(' ') + 1));
    CHECK(found[0].matchPositions.empty() == isStart);
    if (row.second.empty())
        return;
    REQUIRE(found.size() > 1);
    CHECK(found[1].text == row.second);
    CHECK(found[0].score > found[1].score);
}

TEST_CASE("StrictLineLanguage: behind a dot", "[strict-line]")
{
    struct Row
    {
        std::string_view line;        ///< With `^` at the cursor.
        std::string_view offered;     ///< A candidate; empty if only the next one matters.
        std::string_view description; ///< Its type; empty for fields of Endo's records, which show none yet.
        std::string_view other;       ///< What is not offered.
    };

    auto const row = GENERATE(values<Row>({
        // Of a module, what fits the word.
        { .line = "let a = Option.^",
          .offered = "defaultValue",
          .description = "'a -> option<'a> -> 'a",
          .other = "length" },
        { .line = "let a = Option.de^",
          .offered = "defaultValue",
          .description = "'a -> option<'a> -> 'a",
          .other = "map" },
        { .line = "let a = Option.zzz^", .offered = "", .description = "", .other = "map" },
        // Of what comes from the left, only its own fields.
        { .line = "ls |> map _.^", .offered = "isDir", .description = "", .other = "pid" },
        { .line = "ls src |> map _.^", .offered = "isDir", .description = "", .other = "pid" },
        { .line = "ps |> filter _.^", .offered = "pid", .description = "", .other = "isDir" },
        { .line = "ps |> filter _.pp^", .offered = "ppid", .description = "", .other = "user" },
        { .line = "ls |> filter (_.isDir) |> map _.^",
          .offered = "mtime",
          .description = "",
          .other = "pid" },
        // A field of a field, and of what a function returns.
        { .line = "ls |> map _.mode.^", .offered = "bits", .description = "", .other = "year" },
        { .line = "ls |> map _.mtime.^", .offered = "year", .description = "", .other = "bits" },
        { .line = "let a = (DateTime.now ()).^", .offered = "year", .description = "", .other = "pid" },
        { .line = "let a = (DateTime.now ()).mi^", .offered = "minute", .description = "", .other = "year" },
        // Without a type there is nothing to offer: not the fields of all records.
        { .line = "let a = nothing.^", .offered = "", .description = "", .other = "isDir" },
        { .line = "someprogram |> map _.^", .offered = "", .description = "", .other = "isDir" },
    }));
    CAPTURE(row.line);
    auto prompt = Prompt {};
    auto const found = prompt.language.complete(marked(row.line).source, row.line.find('^'));
    CHECK_FALSE(std::ranges::contains(found, row.other, &CompletionItem::text));
    if (row.offered.empty())
        return;
    auto const offered = std::ranges::find(found, row.offered, &CompletionItem::text);
    REQUIRE(offered != found.end());
    if (!row.description.empty())
        CHECK(offered->description == row.description);
}

TEST_CASE("StrictLineLanguage: words of a command", "[strict-line]")
{
    auto prompt = Prompt {};
    prompt.reader.earlier = { { .name = "earlier", .kind = frontend::NameKind::Value, .type = "i64" } };
    prompt.words.offered = { { .text = "eager", .score = 50 } };
    // The first word can be a command or a name.
    CHECK(prompt.offers("ea^", "eager"));
    CHECK(prompt.offers("ea^", "earlier"));
    CHECK(prompt.offers("ls ea^", "eager"));
    CHECK_FALSE(prompt.offers("ls ea^", "earlier"));
    CHECK_FALSE(prompt.offers("let a = ea^", "eager"));
}

TEST_CASE("StrictLineLanguage: the first word can become anything", "[strict-line]")
{
    auto prompt = Prompt {};
    prompt.reader.earlier = {
        { .name = "xsum", .kind = frontend::NameKind::Value, .type = "list<i64> -> i64" }
    };
    prompt.words.offered = { { .text = "xsltproc", .score = 50 }, { .text = "iftop", .score = 50 } };
    // What stands behind it was read for another word, and in front stands another part.
    for (auto const* const line:
         { "xs^", "xs^ |> map f", "xs^ <- 3", "xs^ + 1", "echo a && xs^", "let a = 1 ; xs^", "xs^ -l" })
    {
        CAPTURE(line);
        CHECK(prompt.offers(line, "xsum"));
        CHECK(prompt.offers(line, "xsltproc"));
    }
    CHECK(prompt.offers("if^", "if"));
    CHECK(prompt.offers("if^", "iftop"));
    CHECK(prompt.offers("so^", "sort"));
    // In an expression that has started, only names fit.
    CHECK_FALSE(prompt.offers("earlier + xs^", "xsltproc"));
    CHECK_FALSE(prompt.offers("(xs^", "xsltproc"));
    CHECK_FALSE(prompt.offers("xs.le^", "xsltproc"));
}

TEST_CASE("StrictLineLanguage: variables of the environment", "[strict-line]")
{
    auto prompt = Prompt {};
    prompt.words.offered = { { .text = "HOME", .score = 50 } };

    struct Row
    {
        std::string_view line;   ///< With `^` at the cursor.
        std::string_view edited; ///< The same behind the completion.
    };

    for (auto const& row: std::to_array<Row>({
             { .line = "echo $HO^", .edited = "echo $HOME^" },
             { .line = "echo $^", .edited = "echo $HOME^" },
             { .line = "echo a/$HO^/b", .edited = "echo a/$HOME^/b" },
             { .line = "echo $H^O", .edited = "echo $HOME^" },
             { .line = "echo ${HO^", .edited = "echo ${HOME}^" },
             { .line = "echo ${HO^}", .edited = "echo ${HOME^}" },
             { .line = "echo \"a $HO^", .edited = "echo \"a $HOME^" },
             { .line = "echo \"a $HO^ b\"", .edited = "echo \"a $HOME^ b\"" },
             { .line = "echo \"a ${HO^", .edited = "echo \"a ${HOME}^" },
             { .line = "echo \"${HO^\"", .edited = "echo \"${HOME}^\"" },
             { .line = "ls $HO^", .edited = "ls $HOME^" },
             { .line = "cat < $HO^", .edited = "cat < $HOME^" },
             { .line = "$HO^", .edited = "$HOME^" },
             { .line = "let a = $HO^", .edited = "let a = $HOME^" },
             { .line = "export HO^", .edited = "export HOME^" },
             { .line = "export HO^=x", .edited = "export HOME^=x" },
             { .line = "export A=1 HO^", .edited = "export A=1 HOME^" },
             { .line = "export A=$HO^", .edited = "export A=$HOME^" },
             { .line = "echo a && export HO^", .edited = "echo a && export HOME^" },
             { .line = "unset HO^", .edited = "unset HOME^" },
         }))
    {
        CAPTURE(row.line);
        CHECK(prompt.offers(row.line, "HOME"));
        CHECK(prompt.edited(row.line, "HOME") == row.edited);
    }
    CHECK(prompt.suggested("echo $HO^") == "ME");
    CHECK(prompt.language.wordBefore("echo $HO", 8) == "HO");
    // In these places it is a character, or a new name.
    for (auto const* const line: { "echo '$HO^'", "echo '$HO^", "echo \\$HO^", "# $HO^", "let export HO^" })
    {
        CAPTURE(line);
        prompt.words.places.clear();
        std::ignore = prompt.offers(line, "HOME");
        CHECK_FALSE(std::ranges::contains(prompt.words.places, ide::CompletionPlace::Variable));
    }
}

TEST_CASE("StrictLineLanguage: the folder of ls", "[strict-line]")
{
    // `ls src` is read as a call of the function with a string.
    auto prompt = Prompt {};
    prompt.words.offered = { { .text = "my dir/", .score = 50 }, { .text = "~/my dir/", .score = 50 } };
    for (auto const* const line: { "ls my^",
                                   "ls ^",
                                   "ls 'my^",
                                   "ls 'my^'",
                                   "ls my^ |> map f",
                                   "echo a && ls my^",
                                   "ls -a my^",
                                   "ls a my^" })
    {
        CAPTURE(line);
        CHECK(prompt.offers(line, "my dir/"));
    }
    CHECK(prompt.offers("ls ~/my^", "~/my dir/"));
    CHECK(prompt.inserted("ls 'my^", "my dir/") == "ls 'my dir/");
    CHECK(prompt.inserted("ls my^", "my dir/") == "ls \"my dir/");
    CHECK(prompt.inserted("ls my^ |> map f", "my dir/") == "ls \"my dir/\" |> map f");
    CHECK_FALSE(prompt.offers("println (ls \"my^\")", "my dir/"));
}

TEST_CASE("StrictLineLanguage: words with two readings", "[strict-line]")
{
    auto prompt = Prompt {};
    prompt.reader.earlier = { { .name = "earlier", .kind = frontend::NameKind::Value, .type = "i64" },
                              { .name = "Early", .kind = frontend::NameKind::Module, .type = "" } };
    prompt.words.offered = { { .text = "ear.txt", .score = 50 } };
    // `open` opens a module, or a file with the program of that name.
    CHECK(prompt.offers("open Ear^", "Early"));
    CHECK(prompt.offers("open ear^", "ear.txt"));
    CHECK_FALSE(prompt.offers("cat Ear^", "Early"));
    // It compares, or names a file.
    CHECK(prompt.offers("earlier > ear^", "earlier"));
    CHECK(prompt.offers("earlier > ear^", "ear.txt"));
    CHECK_FALSE(prompt.offers("earlier |> ear^", "ear.txt"));
    CHECK_FALSE(prompt.offers("ls > ear^", "earlier"));
    // An unknown word behind such a function is a file.
    CHECK(prompt.offers("sort ear^", "ear.txt"));
}

TEST_CASE("StrictLineLanguage: a candidate gets the quotes that it needs", "[strict-line]")
{
    auto prompt = Prompt {};
    CHECK(prompt.inserted("cat my^", "myfile") == "cat myfile");
    CHECK(prompt.inserted("cat my^", "my file") == "cat \"my file\"");
    CHECK(prompt.inserted("rm rep^", "report*.txt") == "rm \"report*.txt\"");
    CHECK(prompt.inserted("cat 'my^", "my file") == "cat 'my file'");
    CHECK(prompt.inserted("let a = ear^", "earlier") == "let a = earlier");
    // The home directory only where the user has written it.
    CHECK(prompt.inserted("cd ~^", "~/") == "cd ~/");
    CHECK(prompt.inserted("cat ~/my^", "~/my file") == "cat ~/\"my file\"");
    CHECK(prompt.inserted("cat ~/'my^", "~/my file") == "cat ~/'my file'");
    CHECK(prompt.inserted("rm -r ^", "~/") == "rm -r \"~/");
}

TEST_CASE("StrictLineLanguage: a candidate replaces the whole word", "[strict-line]")
{
    auto prompt = Prompt {};
    CHECK(prompt.inserted("cat src/ma^in.cpp b", "src/main.hpp") == "cat src/main.hpp b");
    CHECK(prompt.inserted("cat \"my^ fi\" b", "my file") == "cat \"my file\" b");
    CHECK(prompt.inserted("let a = ea^rl + 1", "earlier") == "let a = earlier + 1");
    // In a folder the quotes stay open, unless something follows.
    CHECK(prompt.inserted("cat my^", "my dir/") == "cat \"my dir/");
    CHECK(prompt.inserted("cat 'my^'", "my dir/") == "cat 'my dir/");
    CHECK(prompt.inserted("cat 'my^' b", "my dir/") == "cat 'my dir/' b");
}

TEST_CASE("StrictLineLanguage: the cursor stands behind the word", "[strict-line]")
{
    auto prompt = Prompt {};
    CHECK(prompt.edited("cat src/ma^in.cpp b", "src/main.hpp") == "cat src/main.hpp^ b");
    CHECK(prompt.edited("cat 'my^' b", "my file") == "cat 'my file'^ b");
    CHECK(prompt.edited("let a = ea^ + 1", "earlier") == "let a = earlier^ + 1");
    // In a folder, the user goes on.
    CHECK(prompt.edited("cat my^", "my dir/") == "cat \"my dir/^");
    CHECK(prompt.edited("cat 'my^' b", "my dir/") == "cat 'my dir/^' b");
    CHECK(prompt.edited("cat sr^ b", "src/") == "cat src/^ b");
    CHECK(prompt.edited("# a^b", "any") == "# a^b");
}

TEST_CASE("StrictLineLanguage: a name stays one word, whatever is in it", "[strict-line]")
{
    // What the parser makes of the argument in `cat …`.
    auto const wordIn = [](std::string const& line) -> std::optional<std::string> {
        auto diagnostics = frontend::Diagnostics { "" };
        auto const read = parseLine(line, frontend::syntax::testing::TestWordScope { "" }, diagnostics);
        if (diagnostics.hasErrors() || read.parts.size() != 1)
            return std::nullopt;
        auto const& statement =
            std::get<frontend::syntax::ExprStmt>(read.parts[0].file.statements.at(0)->node);
        auto const& command = std::get<frontend::syntax::CommandExpr>(statement.expr->node);
        auto const& program = std::get<frontend::syntax::ProgramStage>(command.stages.at(0));
        if (command.stages.size() != 1 || program.arguments.size() != 1 || !program.redirects.empty())
            return std::nullopt;
        auto text = std::string {};
        for (auto const& part: program.arguments[0].parts)
        {
            using enum frontend::syntax::WordPartKind;
            if (part.kind != Text && part.kind != Quoted)
                return std::nullopt;
            text +=
                part.kind == Text ? part.text : std::get<frontend::syntax::StringLit>(part.value->node).value;
        }
        return text;
    };

    auto prompt = Prompt {};
    for (auto const* const name: { "xa b",
                                   "x'a",
                                   "x\"a",
                                   "x$HOME",
                                   "x$(rm y)",
                                   "x{a,b}",
                                   "x{a}",
                                   "x*",
                                   "x?",
                                   "x[ab]",
                                   "x]",
                                   "x;rm y",
                                   "x&",
                                   "x|y",
                                   "x>y",
                                   "x<y",
                                   "x(y)",
                                   "x`y`",
                                   "x\\y",
                                   "x\\",
                                   "x#y",
                                   "x\ny",
                                   "x\ty",
                                   "x'; rm y; echo '",
                                   "x\"; rm y; echo \"",
                                   "x'\"$a{b}",
                                   "x...",
                                   "x=~/y",
                                   "x!",
                                   "x//y",
                                   "x\u00E4 b",
                                   "~",
                                   "~x",
                                   "-x",
                                   "#x",
                                   "//x",
                                   "(*x",
                                   "...x",
                                   "*",
                                   "'",
                                   "\"",
                                   "$",
                                   " ",
                                   "\n" })
        for (auto const* const quote: { "", "'", "\"", "$\"" })
        {
            auto const line = std::string { "cat " } + quote;
            CAPTURE(name, line);
            auto const completed = prompt.language.inserted(line, line.size(), name).text;
            CAPTURE(completed);
            CHECK(wordIn(completed) == name);

            // The user has written a home directory then, and no name.
            if (*quote == '\0' && *name == '~')
                continue;
            // The grey text is taken as it is, and then the user closes the quote.
            prompt.words.offered = { { .text = name, .score = 50 } };
            auto const start = line + std::string { name }.substr(0, 1);
            if (auto const rest = prompt.language.suggest(start, start.size()))
                CHECK(wordIn(start + *rest
                             + (*quote == '\0' ? "" : quote + std::string_view { quote }.size() - 1))
                      == name);
        }
}

TEST_CASE("StrictLineLanguage: the grey suggestion", "[strict-line]")
{
    auto prompt = Prompt {};
    prompt.reader.earlier = { { .name = "earlier", .kind = frontend::NameKind::Value, .type = "i64" } };
    CHECK(prompt.suggested("let a = ear^") == "lier");
    CHECK(prompt.suggested("let a = ^") == std::nullopt);
    CHECK(prompt.suggested("^") == std::nullopt);

    prompt.words.offered = { { .text = "my file", .score = 50 } };
    CHECK(prompt.suggested("cat my^") == std::nullopt);
    CHECK(prompt.suggested("cat 'my^") == " file");

    // Without a word, nothing is looked for, and a line is read once.
    auto const asked = prompt.words.places.size();
    CHECK(prompt.suggested("cat ^") == std::nullopt);
    CHECK(prompt.words.places.size() == asked);
    auto const examined = prompt.reader.examined;
    std::ignore = prompt.suggested("cat m^");
    CHECK(prompt.reader.examined == examined + 1);

    prompt.words.line = "let a = early + 1";
    CHECK(prompt.suggested("let a = ear^") == "ly + 1");
}

TEST_CASE("StrictLineLanguage: a line is read once for one completion", "[strict-line]")
{
    auto prompt = Prompt {};
    auto const line = std::string { "cat my" };
    std::ignore = prompt.language.complete(line, line.size());
    CHECK(prompt.language.wordBefore(line, line.size()) == "my");
    std::ignore = prompt.language.inserted(line, line.size(), "myfile");
    CHECK(prompt.reader.examined == 1);
}

TEST_CASE("StrictLineLanguage: what the mouse is on", "[strict-line]")
{
    auto prompt = Prompt {};
    auto const text = prompt.language.describe("let d = let abc = 1 in abc", { .line = 0, .character = 24 });
    REQUIRE(text);
    CHECK(text->contains("abc: i64"));
    CHECK_FALSE(prompt.language.describe("# abc", { .line = 0, .character = 3 }));
}

TEST_CASE("StrictLineLanguage: names, fields and modules with the real front end", "[strict-line]")
{
    auto const& catalogue = frontend::Catalogue::builtIn();
    auto files = core::platform::testing::InMemoryFileSystem {};
    auto const directory = core::platform::testing::TestWorkingDirectory { "/" };
    auto frontEnd = frontend::PromptFrontEnd { catalogue, files, {} };
    auto reader = PromptLineReader { frontEnd, catalogue, files, {}, directory };
    auto words = TestWords {};
    auto language = StrictLineLanguage { reader, catalogue, words };

    for (auto const* const earlier: { "type Person = { alpha: i64 }", "let person = { alpha = 1 }" })
    {
        CAPTURE(earlier);
        auto input = frontEnd.readLine(earlier, "/");
        auto const part = input.next(frontend::PartEnd::Succeeded, "/");
        REQUIRE((part && *part));
        auto counted = std::vector<typedtree::BindingId> {};
        for (auto const index:
             std::views::iota(uint32_t { 0 }, static_cast<uint32_t>((*part)->tree.bindings().size())))
            counted.push_back(typedtree::BindingId { index });
        std::ignore = frontEnd.finished((*part)->session, std::move(counted), frontend::PartEnd::Succeeded);
    }

    for (auto const& [line, name]: { std::pair { "pers", "person" },
                                     std::pair { "println pers", "person" },
                                     std::pair { "let z = person.al", "alpha" },
                                     std::pair { "person.al", "alpha" },
                                     std::pair { "let z = File.exi", "exists" } })
    {
        CAPTURE(line);
        auto const text = std::string_view { line };
        CHECK(std::ranges::contains(language.complete(text, text.size()), name, &CompletionItem::text));
    }
}
