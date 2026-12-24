// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <frontend/Utf8.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <frontend/prompt/PromptHighlights.hpp>
#include <frontend/syntax/HereDocument.hpp>
#include <frontend/syntax/Printer.hpp>
#include <typedtree/Tree.hpp>

using namespace endo::frontend;

namespace
{

/// A prompt whose lines all succeed.
class Prompt
{
  public:
    /// Runs lines that have no mistake.
    explicit Prompt(std::vector<std::string> const& lines = {})
    {
        for (auto const& line: lines)
            run(line);
    }

    void run(std::string const& line)
    {
        INFO(line);
        auto input = frontEnd.readLine(line, "/");
        REQUIRE(input.status() == InputStatus::Ready);
        while (auto const part = input.next(PartEnd::Succeeded, "/").value())
        {
            sessions.push_back(part->session);
            auto counted = std::views::iota(std::size_t { 0 }, part->tree.bindings().size())
                           | std::views::transform([](std::size_t index) {
                                 return endo::typedtree::BindingId { static_cast<uint32_t>(index) };
                             })
                           | std::ranges::to<std::vector>();
            std::ignore = frontEnd.finished(part->session, counted, PartEnd::Succeeded);
        }
    }

    /// @param line A line with a `^` at the place.
    [[nodiscard]] std::optional<ExaminedFile> examine(std::string_view line) const
    {
        auto const at = line.find('^');
        auto text = std::string { line.substr(0, at) }.append(line.substr(at + 1));
        auto const position = SourceLines { text }.positionAt(at);
        return frontEnd.examine(std::move(text), position, "/");
    }

    /// @return The part around the `^`, as `column tree`; or `nothing`.
    [[nodiscard]] std::string partAt(std::string_view line) const
    {
        auto const found = examine(line);
        if (!found)
            return "nothing";
        auto const& file = found->typed.resolved.file;
        return std::format("{} {}", file.statements.front()->range.column, print(file));
    }

    /// @return The sessions that the part around the `^` uses, as `1 3`.
    [[nodiscard]] std::string sessionsOf(std::string_view line) const
    {
        auto const found = examine(line);
        REQUIRE(found);
        auto text = std::string {};
        for (auto const& name: found->imported | std::views::keys)
            text += (text.empty() ? "" : " ") + name.substr(name.find(':') + 1);
        // Both say the same.
        CHECK(std::ranges::equal(found->imported | std::views::keys,
                                 found->modules.modules | std::views::transform(&ImportedModule::name)));
        return text;
    }

    /// @return The pieces of the line with a kind, as `Command:ls Option:-la`.
    [[nodiscard]] std::string coloursOf(std::string_view line) const
    {
        constexpr auto Names = std::to_array<std::string_view>({ "Keyword",
                                                                 "Number",
                                                                 "String",
                                                                 "Operator",
                                                                 "Variable",
                                                                 "Function",
                                                                 "Command",
                                                                 "Option",
                                                                 "Type",
                                                                 "Case",
                                                                 "Comment",
                                                                 "Error" });
        auto const lines = SourceLines { std::string { line } };
        auto text = std::string {};
        auto behind = std::size_t { 0 };
        auto const view = frontEnd.look(line);
        for (auto const& [range, kind]: view.highlights())
        {
            auto const start = lines.offsetOf(startOf(range));
            auto const end = lines.offsetOf(endOf(range));
            CHECK(start >= behind);
            CHECK(end > start);
            behind = end;
            text += std::format("{}{}:{}",
                                text.empty() ? "" : " ",
                                Names.at(static_cast<std::size_t>(kind)),
                                line.substr(start, end - start));
        }
        return text;
    }

    core::platform::testing::InMemoryFileSystem files;
    PromptFrontEnd frontEnd { Catalogue::builtIn(), files, {} };
    std::vector<std::string> sessions; ///< The names of the trees that ran.
};

} // namespace

TEST_CASE("PromptView: the part of a line around a place", "[frontend][prompt][view]")
{
    auto const prompt = Prompt { { "let x = 1", "let xs = [1]", "let count = 5" } };

    struct Case
    {
        std::string_view line;
        std::string_view part;
    };

    for (auto const& [line, part]: std::to_array<Case>({
             { .line = "gi^", .part = "1 (command (run gi))" },
             { .line = "git chec^", .part = "1 (command (run git chec))" },
             // Only the part, with the places of the whole line.
             { .line = "echo a && l^", .part = "11 (command (run l))" },
             { .line = "echo a^ && l", .part = "1 (command (run echo a))" },
             { .line = "echo a;\n  ec^ho b; c", .part = "3 (command (run echo b))" },
             { .line = "let a = (1 + \"a\") ; x^", .part = "21 x" },
             // Also with an error in it.
             { .line = "let y: ^", .part = "1 (let y : (error) (error))" },
             { .line = "let y: i64^", .part = "1 (let y : i64 (error))" },
             { .line = "import T^", .part = "1 (import T)" },
             // A name at the place, as completion puts it there.
             { .line = "cat \"my Finame^\"", .part = "1 (command (run cat (word \"my Finame\")))" },
             { .line = "xsname^ |> map f", .part = "1 (|> (? (command (run xsname))) (call map f))" },
             { .line = "countname^ <- 3", .part = "1 (<- countname 3)" },
             { .line = "open Tname^", .part = "1 (command (run open Tname))" },
             { .line = "sort xsname^", .part = "1 (command (run sort xsname))" },
             // There is no part.
             { .line = "^", .part = "nothing" },
             { .line = "  ^ ", .part = "nothing" },
             { .line = "# a^", .part = "nothing" },
             { .line = "ls # a^", .part = "nothing" },
             { .line = "# a^\nls", .part = "nothing" },
             { .line = "let z = (* a^ *) 1", .part = "nothing" },
             { .line = "let z = (* a *) x^", .part = "1 (let z x)" },
             { .line = "let z = 1 (* a^", .part = "nothing" },
             { .line = "ls;^", .part = "nothing" },
         }))
    {
        CAPTURE(line);
        CHECK(prompt.partAt(line) == part);
    }
    // Two readings: neither counts.
    CHECK(prompt.partAt("x > yname^") == "1 (error)");
    CHECK(prompt.partAt("echo $HOname^").contains("\"HOname\""));
}

TEST_CASE("PromptView: a line that is not finished is no mistake in endo", "[frontend][prompt][view]")
{
    auto const prompt = Prompt {};
    for (auto const* const line:
         { "let y: i64^", "let y =^", "let f x =^", "let f () = 1 + ^", "match 1 with^" })
    {
        CAPTURE(line);
        auto const found = prompt.examine(line);
        REQUIRE(found);
        CHECK(std::ranges::none_of(found->diagnostics, [](Diagnostic const& diagnostic) {
            return diagnostic.message.starts_with("internal error");
        }));
    }
}

TEST_CASE("PromptView: the types of a part", "[frontend][prompt][view]")
{
    auto const prompt = Prompt { { "let x = 1" } };
    auto const typeOfBody = [&](std::string_view line) {
        auto const found = prompt.examine(line);
        REQUIRE(found);
        auto const& let = std::get<syntax::Let>(found->typed.resolved.file.statements.front()->node);
        auto const& types = found->typed.types;
        return types[found->typed.typeOf.at(let.bindings.front().body->id)];
    };
    CHECK((typeOfBody("let y = x^") == typeOfBody("let y = 1^")));
    CHECK((typeOfBody("let y = \"a\"; let z = y^") == typeOfBody("let y = \"a\"^")));
    CHECK((typeOfBody("let y = \"a\"^") != typeOfBody("let y = 1^")));
    CHECK(prompt.examine("let y: str = x^")->diagnostics.size() == 1);
}

TEST_CASE("PromptView: the earlier lines that a part uses", "[frontend][prompt][view]")
{
    auto prompt = Prompt { { "let f a = a", "let g a = a", "let h a = g a" } };
    CHECK(prompt.sessionsOf("f 1^") == "1");
    CHECK(prompt.sessionsOf("f (g 1)^") == "1 2");
    CHECK(prompt.sessionsOf("h 1^") == "3");
    CHECK(prompt.sessionsOf("1 + 1^").empty());
    CHECK(prompt.sessionsOf("f 1; g 2^") == "2");
    prompt.run("type P = { x: i64 }");
    CHECK(prompt.sessionsOf("1 + 1^").empty());
    CHECK(prompt.sessionsOf("{ x = 1 }^") == "4");
    CHECK(prompt.sessionsOf("let y = { x = 1 }.z^") == "4");
    auto const found = prompt.examine("f 1^");
    REQUIRE(found);
    CHECK(found->modules.modules.front().source == "let f a = a");
}

TEST_CASE("PromptView: looking changes nothing", "[frontend][prompt][view]")
{
    auto prompt = Prompt { { "let f a = a" } };
    auto const names = [&] {
        return prompt.frontEnd.scope().names() | std::views::transform(&VisibleName::name)
               | std::ranges::to<std::vector>();
    };
    auto const before = names();
    std::ignore = prompt.examine("let y = 1; let f = y^");
    std::ignore = prompt.frontEnd.look("let y = 1; let f = y");
    CHECK(names() == before);
    prompt.run("1");
    CHECK(prompt.sessions == std::vector<std::string> { "session:1", "session:2" });
}

TEST_CASE("PromptView: how a line is shown", "[frontend][prompt][view]")
{
    auto const prompt = Prompt { { "let x = 1", "let f a = a", "let ls ...a = & exa ...a" } };

    struct Case
    {
        std::string_view line;
        std::string_view colours;
    };

    for (auto const& [line, colours]: std::to_array<Case>({
             { .line = "cat -la $HOME | (f)",
               .colours =
                   "Command:cat Option:-la Variable:$HOME Operator:| Operator:( Function:f Operator:)" },
             { .line = "ls -la", .colours = "Function:ls Option:-la" },
             { .line = "echo let a-b", .colours = "Command:echo" },
             { .line = "cat \"a $HOME b\" 'c'",
               .colours = "Command:cat String:\"a  Variable:$HOME String: b\" String:'c'" },
             { .line = "let g y = f y + 1",
               .colours =
                   "Keyword:let Function:g Variable:y Operator:= Function:f Variable:y Operator:+ Number:1" },
             { .line = "let z: i64 = x # c",
               .colours = "Keyword:let Variable:z Operator:: Type:i64 Operator:= Variable:x Comment:# c" },
             { .line = "type T = | A | B of i64",
               .colours =
                   "Keyword:type Type:T Operator:= Operator:| Case:A Operator:| Case:B Keyword:of Type:i64" },
             { .line = "git a && x", .colours = "Command:git Operator:&& Variable:x" },
             // What is not finished keeps the kinds of its tokens.
             { .line = "git -a \"b", .colours = "Command:git Option:-a String:\"b" },
             { .line = "cat \"a $HOME b", .colours = "Command:cat String:\"a $HOME b" },
             { .line = "let z = ", .colours = "Keyword:let Variable:z Operator:=" },
             // One mistake does not take the colours of the rest.
             { .line = "let z: str = 1; git -a",
               .colours = "Keyword:let Variable:z Operator:: Type:str Operator:= Number:1 Operator:; "
                          "Command:git Option:-a" },
             { .line = "let z = 1 + ) + 2",
               .colours =
                   "Keyword:let Variable:z Operator:= Number:1 Operator:+ Error:) Operator:+ Number:2" },
             { .line = "cat a | (lines)",
               .colours = "Command:cat Operator:| Operator:( Function:lines Operator:)" },
             { .line = "let z = unknown 1",
               .colours = "Keyword:let Variable:z Operator:= Error:unknown Number:1" },
             { .line = "\"/a b\" --c", .colours = "Command:\"/a b\" Option:--c" },
             { .line = "", .colours = "" },
             { .line = " # a", .colours = "Comment:# a" },
             // The text of a here-document is no comment, also with more parts behind it.
             { .line = "cat <<X; echo # c\n# a\nX",
               .colours = "Command:cat Operator:<< Operator:; Command:echo Comment:# c String:# a\n" },
         }))
    {
        CAPTURE(line);
        // Here-documents come with the next version.
        if (syntax::HereDocuments == syntax::HereDocumentSupport::Refused && line.starts_with("cat <<X"))
            continue;
        CHECK(prompt.coloursOf(line) == colours);
    }
}

TEST_CASE("PromptView: what is wrong with a line", "[frontend][prompt][view]")
{
    auto const prompt = Prompt { { "let f a = a" } };
    auto const wrong = prompt.frontEnd.look("let x: i64 = \"a\"");
    CHECK(wrong.status() == InputStatus::Faulty);
    CHECK(wrong.diagnostics().size() == 1);
    CHECK(prompt.frontEnd.look("let g a =\n    a").status() == InputStatus::Open);
    auto const open = prompt.frontEnd.look("let x =");
    CHECK(open.status() == InputStatus::Incomplete);
    CHECK(open.diagnostics().empty());
    auto const unknown = prompt.frontEnd.look("gti status");
    CHECK(unknown.status() == InputStatus::Ready);
    CHECK(unknown.diagnostics().empty());
    // Errors behind the first one are not reported.
    CHECK(prompt.frontEnd.look("let x: i64 = \"a\"; let y: i64 = \"b\"").diagnostics().size() == 1);
}

TEST_CASE("PromptView: the places of a text", "[frontend][prompt][view]")
{
    for (auto const* const text: { "", "a", "ä€😀 b\n\nc\r\nd\n", "\xff\xfe b" })
    {
        CAPTURE(text);
        auto const lines = SourceLines { text };
        auto const table = PlaceTable { text };
        auto offset = std::size_t { 0 };
        while (offset <= table.source().size())
        {
            auto const place = table.positionAt(offset);
            CHECK(table.offsetOf(place) == offset);
            // SourceLines counts a CR in front of a LF as a part of the line break.
            if (!std::string_view { text }.substr(offset).starts_with('\n'))
                CHECK(place == lines.positionAt(offset));
            auto const rest = std::string_view { text }.substr(offset);
            offset += rest.empty() ? 1 : firstCharacterOf(rest).length;
        }
        CHECK(table.offsetOf({ .line = 9, .column = 1 }) == table.source().size());
    }
}

TEST_CASE("PromptView: a long text", "[frontend][prompt][view]")
{
    auto const prompt = Prompt { { "let f a = a" } };
    auto const withLines = [](std::size_t count, std::string_view last) {
        auto text = std::string {};
        for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
            text += "echo a\n";
        return text.append(last);
    };
    constexpr auto Mistake = std::string_view { "let x: str = 1" };
    CHECK(prompt.frontEnd.look(withLines(10, Mistake)).status() == InputStatus::Faulty);
    // The types of what stands far behind show when it runs, but the colours are there.
    for (auto const count: { std::size_t { 100 }, std::size_t { 15'000 } })
    {
        auto const view = prompt.frontEnd.look(withLines(count, Mistake));
        CHECK(view.status() == InputStatus::Ready);
        CHECK(view.diagnostics().empty());
        CHECK(view.highlights().size() == count + 6);
        CHECK(prompt.frontEnd.look(withLines(count, "let y =")).status() == InputStatus::Incomplete);
        CHECK(prompt.frontEnd.look(withLines(count, "let y =\n    1")).status() == InputStatus::Open);
        CHECK(prompt.partAt(withLines(count, "f 1^")) == "1 (call f 1)");
    }
    // A mistake in front of it stays.
    CHECK(prompt.frontEnd.look(std::format("{}\n{}", Mistake, withLines(100, ""))).status()
          == InputStatus::Faulty);
}
