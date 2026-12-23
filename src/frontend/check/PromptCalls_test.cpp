// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/catalogue/LibraryFile.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/check/TestLowering.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptLine.hpp>
#include <frontend/syntax/TestWordScope.hpp>

using Catch::Matchers::ContainsSubstring;
using namespace endo::frontend;
using namespace endo::frontend::testing;
using endo::frontend::syntax::testing::TestWordScope;

namespace
{

/// @return The shape of the tree of the only part of a typed line; or the messages.
[[nodiscard]] std::string shapeOfLine(std::string_view text)
{
    auto diagnostics = Diagnostics { "" };
    auto line = syntax::parseLine(std::string { text }, TestWordScope { "" }, diagnostics);
    REQUIRE(line.parts.size() == 1);
    return shapeOfText(textOf(loweredFile(std::move(line.parts.front().file), diagnostics)));
}

/// @return A file in which the function that the second statement calls is the built-in one.
[[nodiscard]] syntax::File withBuiltinCall(std::string_view source, Diagnostics& diagnostics)
{
    auto file = syntax::parse(std::string { source }, "t.endo", diagnostics);
    auto& statement = std::get<syntax::ExprStmt>(file.statements.at(1)->node);
    auto& callee = *std::get<syntax::Call>(statement.expr->node).callee;
    callee.node = syntax::BuiltinName { .name = std::get<syntax::Name>(callee.node).name };
    return file;
}

/// @return The built-in functions, with those that only the prompt has.
[[nodiscard]] Catalogue const& catalogueOfPrompt()
{
    static auto const catalogue = [] {
        auto files = embeddedLibraryFiles() | std::ranges::to<std::vector<LibraryFile>>();
        files.push_back(
            { .name = "Prompt.endoi",
              .content = "val Prompt.lastExitCode : i64\nval Prompt.words : str -> list<str>\n" });
        return Catalogue::load(files).value();
    }();
    return catalogue;
}

/// @return The type of the last value that a typed line defines, empty if there is none; or the messages.
[[nodiscard]] std::string typeOfLine(std::string_view text)
{
    auto diagnostics = Diagnostics { "" };
    auto line = syntax::parseLine(std::string { text }, TestWordScope { "" }, diagnostics);
    REQUIRE(line.parts.size() == 1);
    auto names = resolve(std::move(line.parts.front().file),
                         endo::typedtree::FileKind::Script,
                         catalogueOfPrompt(),
                         {},
                         diagnostics);
    auto const file = infer(std::move(names), catalogueOfPrompt(), {}, diagnostics);
    if (diagnostics.hasErrors())
        return messages(diagnostics.all() | std::ranges::to<std::vector>());
    auto const& bindings = file.resolved.bindings;
    return bindings.empty() ? "" : toString(file.exports.at(bindings.back().name));
}

} // namespace

TEST_CASE("PromptCalls: the types of variables and outputs", "[frontend][prompt][words]")
{
    CHECK(typeOfLine("let a = $? + 1") == "i64");
    CHECK(typeOfLine("let a = $HOME") == "str");
    CHECK(typeOfLine("let a = \"$? $HOME $(date)\"") == "str");
    CHECK(typeOfLine("let a = $(whoami)") == "str");
    for (auto const* const text: { "echo $?",
                                   "ls $OPTS",
                                   "echo \"$OPTS$?\" $A/b > $C",
                                   "kill $(pidof x)",
                                   "$EDITOR a.txt",
                                   "echo a$(b)",
                                   "echo a\\ b\\*c >&2",
                                   "let f () = & echo $(date) $HOME" })
    {
        CAPTURE(text);
        CHECK_FALSE(typeOfLine(text).contains("expected"));
    }
    CHECK_FALSE(typeOfLine("rm -rf $DIR/x \"$(pwd)/y\" $A$B/z").contains("expected"));
    // A failing command leaves the function, as `(& date)?` does.
    CHECK_THAT(typeOfLine("let f () = println \"$(date)\""), ContainsSubstring("write Ok () behind it"));
}

TEST_CASE("PromptCalls: a rewritten call has the tree of the call in a file", "[frontend][prompt][calls]")
{
    struct Case
    {
        std::string_view typed;
        std::string_view inFile;
    };

    for (auto const& [typed, inFile]: std::to_array<Case>({
             { .typed = "ls", .inFile = "ls \".\"" },
             { .typed = "ls src", .inFile = "ls \"src\"" },
             { .typed = "ls src |> length", .inFile = "(ls \"src\")? |> length" },
             { .typed = "ps |> length", .inFile = "ps () |> length" },
         }))
    {
        CAPTURE(typed);
        CHECK(shapeOfLine(typed) == shapeOf(inFile));
        CHECK_THAT(shapeOf(inFile), ContainsSubstring("(main"));
    }
}

TEST_CASE("PromptCalls: 'ls' knows home directories", "[frontend][prompt][calls]")
{
    CHECK_THAT(shapeOfLine("ls ~/x"), ContainsSubstring("Command.home"));
    CHECK_THAT(shapeOfLine("ls ~ada/x |> length"), ContainsSubstring("\"ada\""));
    CHECK_THAT(shapeOfLine("ls ~"), ContainsSubstring("Command.home"));
}

TEST_CASE("PromptCalls: no definition hides a built-in name", "[frontend][prompt][calls]")
{
    constexpr auto Source = std::string_view { "let ls folder = folder + 1\nls \".\"" };
    CHECK_FALSE(lowered(Source).isChecked);
    auto diagnostics = Diagnostics { "t.endo" };
    auto file = withBuiltinCall(Source, diagnostics);
    auto const text = textOf(loweredFile(std::move(file), diagnostics));
    CHECK_THAT(text, ContainsSubstring("(builtin \"ls\""));
}
