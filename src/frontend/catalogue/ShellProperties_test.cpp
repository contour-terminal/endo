// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/catalogue/ShellProperties.hpp>
#include <frontend/check/Exhaustiveness.hpp>
#include <frontend/check/NameTable.hpp>
#include <frontend/check/Rules.hpp>
#include <frontend/check/TestInference.hpp>
#include <frontend/check/TestLowering.hpp>
#include <frontend/check/TestResolver.hpp>
#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;
using Catch::Generators::from_range;
using Catch::Matchers::ContainsSubstring;
using endo::typedtree::FileKind;

namespace
{

/// @return What is reported for a source that is a file of a kind, also about its patterns, and which code in
///         the hints does not parse.
[[nodiscard]] std::string reportedIn(std::string_view source,
                                     FileKind kind = FileKind::Session,
                                     PropertyAccess access = PropertyAccess::Full)
{
    auto const result = inferredWith(source, {}, kind, access);
    auto text = messages(result.diagnostics);
    for (auto const& diagnostic: result.diagnostics)
        for (auto const& code: syntax::testing::codeIn(diagnostic.hint))
            if (auto const mistake = syntax::testing::mistakeInCode(code); !mistake.empty())
                text += std::format("the hint does not parse: {}", mistake);
    if (std::ranges::contains(result.diagnostics, Severity::Error, &Diagnostic::severity))
        return text;
    auto diagnostics = Diagnostics { "init.endo" };
    checkExhaustiveness(result.file, Catalogue::builtIn(), {}, diagnostics);
    checkRules(result.file, Catalogue::builtIn(), {}, diagnostics);
    return text + messages(diagnostics.all() | std::ranges::to<std::vector>());
}

/// @return The names of the cases of a built-in union, in their order.
[[nodiscard]] std::vector<std::string> casesOf(std::string_view type)
{
    auto const* const known = Catalogue::builtIn().findType(type);
    REQUIRE(known != nullptr);
    REQUIRE(known->declaration != nullptr);
    return describe(*known->declaration).cases;
}

/// A source, and what is reported for it.
struct Mistake
{
    std::string_view source;
    std::string_view expected;
};

} // namespace

TEST_CASE("Shell properties: the table", "[frontend][prompt][properties]")
{
    CHECK(ShellProperties.size() == 28);
    auto before = std::set<std::string_view> {};
    for (auto const& property: ShellProperties)
    {
        CAPTURE(property.name);
        CHECK(findShellProperty(property.name) == &property);
        CHECK(before.insert(property.before).second);
        CHECK(property.before.starts_with("shell_"));
        CHECK_FALSE(property.description.empty());
        CHECK((property.form == PropertyForm::Function) == (property.type == "unit -> str"));

        auto const* const known = Catalogue::builtIn().findProperty(property.name);
        REQUIRE(known != nullptr);
        CHECK(toString(known->type) == property.type);
        CHECK(Catalogue::builtIn().findFunction(property.name) == nullptr);
    }
    CHECK(std::ranges::distance(Catalogue::builtIn().properties()) == 28);
    CHECK(findShellProperty("Prompt.other") == nullptr);
    CHECK(Catalogue::builtIn().findProperty("Prompt.other") == nullptr);
}

TEST_CASE("Shell properties: the shell relies on the order of the cases", "[frontend][prompt][properties]")
{
    using Cases = std::vector<std::string>;
    CHECK(casesOf("Prompt.Preset")
          == Cases { "MinimalArrow",
                     "LambdaClean",
                     "OpencodeBar",
                     "Powerline",
                     "Transient",
                     "Dashboard",
                     "BoxedModule",
                     "GradientGlow",
                     "ContextAdaptive",
                     "EndoSignature" });
    CHECK(casesOf("Prompt.Layout") == Cases { "SingleLine", "TwoLine", "Boxed", "Powerline" });
    CHECK(casesOf("Prompt.Separator") == Cases { "Hidden", "Bar", "Powerline", "Rounded", "Boxed" });
    CHECK(casesOf("Prompt.Transient") == Cases { "Off", "Minimal", "Arrow" });
}

TEST_CASE("Shell properties: the cases of built-in unions hold nothing", "[frontend][prompt][properties]")
{
    // Inference and lowering rely on it.
    for (auto const& type: Catalogue::builtIn().types())
    {
        CAPTURE(type.name);
        if (type.declaration == nullptr)
            continue;
        if (auto const* const choice = std::get_if<syntax::UnionDecl>(&type.declaration->definition))
            for (auto const& each: choice->cases)
                CHECK(each.parts.empty());
    }
}

TEST_CASE("Shell properties: a wrong type in the table is reported", "[frontend][prompt][properties]")
{
    constexpr auto Properties = std::to_array<ShellProperty>({
        { .name = "A.x", .type = "i64", .form = PropertyForm::Plain, .before = "", .description = "" },
        { .name = "A.y", .type = "A.T", .form = PropertyForm::Plain, .before = "", .description = "" },
        { .name = "A.x", .type = "str", .form = PropertyForm::Plain, .before = "", .description = "" },
    });
    auto const loaded = Catalogue::load({}, {}, Properties);
    REQUIRE_FALSE(loaded.has_value());
    CHECK(messages(loaded.error()) == "2:11 there is no type 'A.T'\n3:5 'A.x' is defined twice\n");
}

TEST_CASE("Shell properties: every one can be used as its form allows", "[frontend][prompt][properties]")
{
    auto const& property = GENERATE(from_range(ShellProperties));
    CAPTURE(property.name);
    auto const reading = reportedIn(std::format("let x = {}", property.name));
    auto const writing = reportedIn(std::format("let f (x: {}) = {} <- x", property.type, property.name));
    auto const isRead = property.form != PropertyForm::Function;
    auto const isSet = property.form != PropertyForm::ReadOnly;
    CHECK(reading
          == (isRead ? std::string {}
                     : std::format("1:9 '{}' can only be set -> define the function with 'let', and call it "
                                   "here\n",
                                   property.name)));
    CHECK(writing == (isSet ? std::string {} : std::format("1:19 '{}' can only be read\n", property.name)));
}

TEST_CASE("Shell properties: what init.endo can do with them", "[frontend][prompt][properties]")
{
    auto const source = GENERATE(from_range(std::to_array<std::string_view>({
        "Prompt.layout <- Prompt.Layout.TwoLine",
        "Prompt.indicator <- fun () -> \"> \"",
        "let mine () = \"> \"\nPrompt.indicator <- mine",
        "if Shell.isInteractive then Prompt.spacing <- 0",
        "Prompt.colorBackground <- \"transparent\"",
        "Shell.lsIcons <- not Shell.lsIcons",
        "let before = Prompt.layout\nPrompt.layout <- before",
        "let isWide = Prompt.layout == Prompt.Layout.TwoLine",
        "let f (layout: Prompt.Layout) = Prompt.layout <- layout",
        "open Prompt\nlayout <- Layout.TwoLine\nlet x = spacing",
        "let f layout =\n    match layout with\n    | Prompt.Layout.SingleLine | Prompt.Layout.TwoLine -> 1\n"
        "    | Prompt.Layout.Boxed -> 2\n    | Prompt.Layout.Powerline -> 3",
        // The program's own names come first.
        "module Prompt =\n    let layout = 1\nlet x = Prompt.layout + 1\nlet y = Prompt.spacing",
        "let shell_ls_icons = 1\nlet x = shell_ls_icons",
    })));
    CAPTURE(source);
    CHECK(reportedIn(source).empty());
}

TEST_CASE("Shell properties: a program cannot use what is meant for the prompt itself",
          "[frontend][prompt][properties]")
{
    auto const name = GENERATE(as<std::string> {}, "words", "lastExitCode", "get", "set", "setFunction");
    CAPTURE(name);
    CHECK_FALSE(reportedIn("let x = Prompt." + name).empty());
}

TEST_CASE("Shell properties: mistakes", "[frontend][prompt][properties]")
{
    auto const mistake = GENERATE(from_range(std::to_array<Mistake>({
        // The texts from before
        { .source = "Prompt.layout <- \"two-line\"",
          .expected = "1:18 expected Prompt.Layout, got str -> write Prompt.Layout.TwoLine\n" },
        { .source = "Prompt.preset <- (\"endo-signature\")",
          .expected = "1:19 expected Prompt.Preset, got str -> write Prompt.Preset.EndoSignature\n" },
        { .source = "Prompt.separator <- \"none\"",
          .expected = "1:21 expected Prompt.Separator, got str -> write Prompt.Separator.Hidden\n" },
        { .source = "Prompt.layout <- \"none\"",
          .expected = "1:18 expected Prompt.Layout, got str -> write a case, as in Prompt.Layout.SingleLine; "
                      "the cases are SingleLine, TwoLine, Boxed and Powerline\n" },
        { .source = "Prompt.layout <- \"two\"",
          .expected = "1:18 expected Prompt.Layout, got str -> write a case, as in Prompt.Layout.SingleLine; "
                      "the cases are SingleLine, TwoLine, Boxed and Powerline\n" },
        { .source = "Prompt.indicator <- \">\"",
          .expected = "1:21 expected unit -> str, got str -> write fun () -> \"> \"\n" },
        { .source = "Prompt.colorPath <- \"#FF6600\"",
          .expected = "1:21 expected unit -> str, got str -> write fun () -> \"#FF6600\"\n" },
        { .source = "let x = 1\nPrompt.indicator <- $\"{x} \"",
          .expected = "2:21 expected unit -> str, got str -> write 'fun () ->' in front of it\n" },
        { .source = "Prompt.spacing <- \"1\"", .expected = "1:19 expected i64, got str\n" },
        // Other values
        { .source = "Prompt.layout <- 1", .expected = "1:18 expected Prompt.Layout, got i64\n" },
        { .source = "Prompt.layout <- Prompt.Separator.Boxed",
          .expected = "1:18 expected Prompt.Layout, got Prompt.Separator\n" },
        // Names from before
        { .source = "shell_prompt_layout <- \"two-line\"",
          .expected = "1:1 'shell_prompt_layout' has another name now -> write Prompt.layout <- "
                      "Prompt.Layout.TwoLine\n" },
        { .source = "shell_prompt_indicator <- \"$\"",
          .expected = "1:1 'shell_prompt_indicator' has another name now -> write Prompt.indicator <- fun () "
                      "-> \"\\$ \"\n" },
        { .source = "shell_prompt_color_background <- \"theme\"",
          .expected = "1:1 'shell_prompt_color_background' has another name now -> write "
                      "Prompt.colorBackground <- \"theme\"\n" },
        { .source = "shell_ls_icons <- false",
          .expected = "1:1 'shell_ls_icons' has another name now -> write Shell.lsIcons <- false\n" },
        { .source = "shell_prompt_spacing <- 0",
          .expected = "1:1 'shell_prompt_spacing' has another name now -> write Prompt.spacing <- 0\n" },
        { .source = "shell_prompt_layout <- \"two\"",
          .expected = "1:1 'shell_prompt_layout' has another name now -> write Prompt.layout <- "
                      "Prompt.Layout.SingleLine; the cases are SingleLine, TwoLine, Boxed and Powerline\n" },
        { .source = "shell_is_interactive <- true",
          .expected = "1:1 'shell_is_interactive' has another name now -> write Shell.isInteractive\n" },
        { .source = "if shell_is_interactive then ()",
          .expected = "1:4 'shell_is_interactive' has another name now -> write Shell.isInteractive\n" },
        // The AI features
        { .source = "let x = agent_claude_model",
          .expected = "1:9 unknown name 'agent_claude_model' -> the AI features are not available yet\n" },
        { .source = "agent_mcp_server \"x\"",
          .expected = "1:1 unknown name 'agent_mcp_server' -> the AI features are not available yet\n" },
        // What programs cannot name
        { .source = "Prompt.set \"Prompt.layout\" 1", .expected = "1:1 the module 'Prompt' has no 'set'\n" },
        { .source = "match Prompt.transient with\n| Prompt.Transient.Off -> ()\n"
                    "| Prompt.Transient.Arrow -> ()",
          .expected =
              "1:7 not every value has an arm, missing: Prompt.Transient.Minimal -> write an arm for it: | "
              "Prompt.Transient.Minimal -> …\n" },
    })));
    CAPTURE(mistake.source);
    CHECK(reportedIn(mistake.source) == mistake.expected);
}

TEST_CASE("Shell properties: their cases need the type in front", "[frontend][prompt][properties]")
{
    auto const source = GENERATE(from_range(std::to_array<std::string_view>({
        "let x = Powerline",
        "open Prompt\nlet x = Powerline",
        "open Prompt with (Layout)\nlet x = Powerline",
        "let x = Prompt.Powerline",
    })));
    CAPTURE(source);
    CHECK_THAT(reportedIn(source), ContainsSubstring("'Powerline'"));
}

TEST_CASE("Shell properties: each former name leads to the new one", "[frontend][prompt][properties]")
{
    auto const& property = GENERATE(from_range(ShellProperties));
    CHECK(reportedIn(std::format("let x = {}", property.before))
          == std::format("1:9 '{}' has another name now -> write {}\n", property.before, property.name));
}

TEST_CASE("Shell properties: other files do not have them", "[frontend][prompt][properties]")
{
    auto const kind = GENERATE(FileKind::Script, FileKind::Module);
    CHECK(
        reportedIn("let f () = Prompt.layout <- Prompt.Layout.TwoLine", kind)
        == "1:12 'Prompt.layout' belongs to the shell and can only be used in init.endo -> move it there\n");
    CHECK(reportedIn("let f () = Shell.isInteractive", kind)
          == "1:12 'Shell.isInteractive' belongs to the shell and can only be used in init.endo -> move it "
             "there\n");
    CHECK(reportedIn("open Prompt\nlet f () = spacing", kind)
          == "2:12 'Prompt.spacing' belongs to the shell and can only be used in init.endo -> move it "
             "there\n");
    CHECK(reportedIn("let f () = shell_prompt_layout <- \"boxed\"", kind)
          == "1:12 'shell_prompt_layout' has another name now -> write in init.endo: Prompt.layout <- "
             "Prompt.Layout.Boxed\n");
}

TEST_CASE("Shell properties: a completer can read them, but not set them", "[frontend][prompt][properties]")
{
    auto const inCompleter = [](std::string_view source) {
        return reportedIn(source, FileKind::Session, PropertyAccess::ReadOnly);
    };
    CHECK(inCompleter("let x = Prompt.layout == Prompt.Layout.TwoLine && Shell.lsIcons").empty());
    CHECK(inCompleter("Prompt.layout <- Prompt.Layout.TwoLine")
          == "1:1 a completer cannot set 'Prompt.layout' -> set it in init.endo\n");
    CHECK(inCompleter("let f () = Prompt.indicator <- fun () -> \"> \"")
          == "1:12 a completer cannot set 'Prompt.indicator' -> set it in init.endo\n");
    CHECK(inCompleter("open Prompt\nspacing <- 0")
          == "2:1 a completer cannot set 'Prompt.spacing' -> set it in init.endo\n");
    // What nobody can do has the same message everywhere.
    CHECK(inCompleter("Shell.isInteractive <- true") == "1:1 'Shell.isInteractive' can only be read\n");
    CHECK(inCompleter("let x = shell_ls_icons")
          == "1:9 'shell_ls_icons' has another name now -> write Shell.lsIcons\n");
    CHECK(inCompleter("shell_ls_icons <- false")
          == "1:1 'shell_ls_icons' has another name now -> write in init.endo: Shell.lsIcons <- false\n");
}

/// The functions of the shell, each in a call.
constexpr auto CallsOfShell = std::to_array<std::pair<std::string_view, std::string_view>>({
    { "Shell.bind", R"((Shell.bind "ctrl+t" "transpose")?)" },
    { "Shell.loadEnvironment", R"((Shell.loadEnvironment "vcvarsall.bat" ["x64"])?)" },
    { "Shell.unbind", R"((Shell.unbind "ctrl+t")?)" },
    { "Shell.setUserVariable", R"((Shell.setUserVariable "NAME" "value")?)" },
});

TEST_CASE("Shell functions: a session file can call them", "[frontend][prompt][properties]")
{
    auto const [name, call] = GENERATE(from_range(CallsOfShell));
    CAPTURE(name);
    CHECK(reportedIn(call).empty());

    auto const result = lowered(call, "init.endo", FileKind::Session);
    REQUIRE(result.tree.has_value());
    CHECK(mistakesOf(*result.tree).empty());
    CHECK_THAT(endo::typedtree::toText(*result.tree), ContainsSubstring(std::string { name }));

    // The arguments are texts, and the result has to be used.
    CHECK_THAT(reportedIn(std::format("{} 1", name)), ContainsSubstring("expected str"));
    CHECK_FALSE(reportedIn(call.substr(0, call.size() - 1)).empty());
}

TEST_CASE("Shell functions: which files have them", "[frontend][prompt][properties]")
{
    auto const [name, call] = GENERATE(from_range(CallsOfShell));
    auto const kind = GENERATE(FileKind::Script, FileKind::Module);
    CAPTURE(name);
    auto const inFunction = std::format("let f (): result<unit, Error> =\n    {}\n    Ok ()", call);
    auto const inCompleter = reportedIn(inFunction, FileKind::Session, PropertyAccess::ReadOnly);
    if (!std::ranges::contains(SessionFunctions, name))
    {
        CHECK(reportedIn(inFunction, kind).empty());
        CHECK(inCompleter.empty());
        return;
    }
    CHECK(reportedIn(inFunction, kind)
          == std::format("2:6 '{}' belongs to the shell and can only be used in init.endo -> move it there\n",
                         name));
    CHECK(inCompleter == std::format("2:6 a completer cannot use '{}' -> call it in init.endo\n", name));
    // Also without a call.
    CHECK_THAT(reportedIn(std::format("let g = {}", name), kind), ContainsSubstring("belongs to the shell"));
}

TEST_CASE("Shell properties: settings of the AI features have no effect", "[frontend][prompt][properties]")
{
    // What stands behind the arrow does not matter, also if it would be a mistake.
    auto const value = GENERATE(from_range(std::to_array<std::string_view>({
        "\"x\"",
        "true",
        "[]",
        "myPolicy \"a\" + 1",
        "fun x -> match x with | Some y -> y",
        "$\"{(& git status)?}\"",
    })));
    CAPTURE(value);
    auto const line = std::format("agent_claude_model <- {}", value);
    auto const access = GENERATE(PropertyAccess::Full, PropertyAccess::ReadOnly);
    CHECK(reportedIn(line, FileKind::Session, access)
          == "1:1 'agent_claude_model' has no effect -> the AI features are not available yet\n");

    auto const alone = lowered(line, "init.endo", FileKind::Session);
    REQUIRE(alone.diagnostics.size() == 1);
    CHECK(alone.diagnostics.front().severity == Severity::Warning);
    REQUIRE(alone.tree.has_value());
    CHECK(mistakesOf(*alone.tree).empty());
    CHECK(alone.tree->main().statements.empty());

    auto const inBlock = lowered(
        std::format("let f () =\n    {}\nif Shell.isInteractive then {}\nShell.lsIcons <- false", line, line),
        "init.endo",
        FileKind::Session);
    CHECK(inBlock.diagnostics.size() == 2);
    REQUIRE(inBlock.tree.has_value());
    CHECK(mistakesOf(*inBlock.tree).empty());
    CHECK(inBlock.tree->main().statements.size() == 2);
}

TEST_CASE("Shell properties: other files have no settings of the AI features",
          "[frontend][prompt][properties]")
{
    CHECK(reportedIn("agent_claude_model <- \"x\"", FileKind::Script)
          == "1:1 unknown name 'agent_claude_model' -> the AI features are not available yet\n");
    CHECK(reportedIn("let mut agent_x = 1\nagent_x <- 2").empty());
}

TEST_CASE("Shell properties: calls in the tree", "[frontend][prompt][properties]")
{
    /// A source, and the call in its tree without types and places.
    struct Call
    {
        std::string_view source;
        std::vector<std::string_view> parts;
    };

    auto const samples = std::vector<Call> {
        { .source = "Prompt.layout <- Prompt.Layout.TwoLine",
          .parts = { R"x((callDirect (builtin "Prompt.set"))x",
                     R"("Prompt.layout")",
                     R"("TwoLine")",
                     R"((builtin "Prompt.set" )",
                     R"("builtin" "Prompt.Layout")" } },
        { .source = R"(Prompt.indicator <- fun () -> "> ")",
          .parts = { R"x((callDirect (builtin "Prompt.setFunction"))x",
                     R"("Prompt.indicator")",
                     "(lambda " } },
        { .source = "if Shell.isInteractive then Prompt.spacing <- 0",
          .parts = { R"x((callDirect (builtin "Prompt.get"))x",
                     R"("Shell.isInteractive")",
                     R"x((callDirect (builtin "Prompt.set"))x",
                     R"("Prompt.spacing")" } },
        { .source = "let mine () = \"> \"\nPrompt.indicator <- mine",
          .parts = { R"x((function 0 "mine" outlivesCommand)x",
                     R"x((callDirect (builtin "Prompt.setFunction"))x" } },
        { .source = "open Prompt\nlet f () =\n    match layout with\n    | Layout.Boxed -> 1\n    | _ -> 2",
          .parts = { R"x((callDirect (builtin "Prompt.get"))x", R"("Prompt.layout")", R"("Boxed")" } },
    };
    for (auto const& sample: samples)
    {
        CAPTURE(sample.source);
        auto const tree = treeOf(sample.source, "init.endo", FileKind::Session);
        CAPTURE(tree);
        CHECK(tree.starts_with("(tree "));
        for (auto const part: sample.parts)
            CHECK_THAT(tree, ContainsSubstring(std::string { part }));
    }
}
