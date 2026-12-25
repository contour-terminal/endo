// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <format>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/OpenFacts.hpp>
#include <frontend/check/TestEffects.hpp>
#include <frontend/prompt/TestFrontEnd.hpp>
#include <frontend/prompt/TestPrompt.hpp>

/// What the analysis of effects makes of the forms that only the prompt has, and of the names of sessions.
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::StartsWith;
using namespace endo::frontend;
using namespace endo::frontend::testing;
using endo::typedtree::Effect;
using endo::typedtree::EffectSet;

namespace
{

/// @param prompt Has the names of earlier lines.
/// @param line A line of one part.
/// @return What it does.
[[nodiscard]] EffectSet effectsOfLine(PromptRunner const& prompt, std::string_view line)
{
    INFO(line);
    auto diagnostics = Diagnostics { "" };
    auto parsed = syntax::parseLine(std::string { line }, prompt.scope, diagnostics);
    REQUIRE(parsed.parts.size() == 1);
    auto& part = parsed.parts.front();
    auto const session =
        SessionPart { .session = "session:99", .role = part.role, .deciding = part.deciding };
    auto const checked =
        checkPart(std::move(part.file), line, session, prompt.scope, Catalogue::builtIn(), {});
    CHECK_THAT(messages(checked.diagnostics), Catch::Matchers::IsEmpty());
    REQUIRE(checked.typed);
    auto const& file = *checked.typed;
    return inferEffects(
               file, checked.ownership, loopsIn(file.resolved.file), Catalogue::builtIn(), checked.imported)
        .main.effects.own;
}

/// @return The interface of a session file, with its effects.
[[nodiscard]] ModuleInterface sessionOf(std::string_view source)
{
    auto analysis = analysed(source, {}, endo::typedtree::FileKind::Session);
    analysis.source.file.effects = std::move(analysis.effects);
    return interfaceOf(analysis.source.file, "session:1", {});
}

} // namespace

TEST_CASE("PromptEffects: forms that only the prompt has", "[frontend][prompt][effects]")
{
    struct Row
    {
        std::string_view line;
        std::string_view effects;
    };

    auto const prompt = PromptRunner {};
    for (auto const& [line, effects]: std::vector<Row> {
             // A text for the input takes the place of the terminal, and can have effects itself.
             { .line = "let x = (& sort)", .effects = "console, fs.read" },
             { .line = "let x = (& sort <<< a)", .effects = "fs.read" },
             { .line = "let x = (& sort <<< $HOME)", .effects = "fs.read, env" },
             // What would be captured goes to the terminal.
             { .line = "let x = (& echo a)", .effects = "none" },
             { .line = "let x = (& echo a >&2)", .effects = "console" },
             { .line = "let x = (& echo a 2>&1)", .effects = "none" },
             // The words of a `$NAME` or `$(command)` are names, but there may be none.
             { .line = "let x = (& cat $(ls) a.txt)", .effects = "fs.read" },
             { .line = "let x = (& cat $f a.txt)", .effects = "fs.read, env" },
             { .line = "let x = (& cat $(ls))", .effects = "console, fs.read" },
             { .line = "let x = (& cat a.txt $(ls))", .effects = "fs.read" },
             { .line = "let x = (& cat - $(ls) a.txt)", .effects = "console, fs.read" },
             { .line = "let x = (& cat ...([\"a\"]) $(ls) a.txt)", .effects = "console, fs.read" },
             { .line = "let x = (& cat -- $(ls) a.txt)", .effects = "fs.read" },
             { .line = "let x = (& head -n $(echo 5) a.txt)", .effects = "console, fs.read" },
             { .line = "let x = (& head -n $(echo 5) a.txt b.txt)", .effects = "fs.read" },
             { .line = "let x = (& head -n 5 $(echo a) a.txt)", .effects = "fs.read" },
             { .line = "let x = (& grep $(echo a) a.txt)", .effects = "console, fs.read" },
             // A job belongs to the session.
             { .line = "sleep 5 &", .effects = "console, process, clock, state" },
             { .line = "make &", .effects = "process, state" },
         })
    {
        INFO(line);
        CHECK(toString(effectsOfLine(prompt, line)) == effects);
    }
}

TEST_CASE("PromptEffects: the words behind a function", "[frontend][prompt][effects]")
{
    auto prompt = PromptRunner {};
    prompt.effects = EffectChecks::Off; // So nothing is known of `ll` itself.
    prompt.define("let ll ...args = & ls -l ...args");
    CHECK_FALSE(effectsOfLine(prompt, "ll a").contains(Effect::FsRead));
    CHECK(effectsOfLine(prompt, "ll *.txt").contains(Effect::FsRead));
    CHECK_FALSE(effectsOfLine(prompt, "ll a").contains(Effect::Env));
    CHECK(effectsOfLine(prompt, "ll $HOME").contains(Effect::Env));
}

TEST_CASE("PromptEffects: what is not known of an earlier line can do anything",
          "[frontend][prompt][effects]")
{
    auto prompt = PromptRunner {};
    prompt.effects = EffectChecks::Off;
    prompt.define("let load u = fetch u");
    prompt.define("let mut n = 1");
    prompt.define("let two = 2");
    for (auto const* const line: { "load \"a\"", "n <- 2", "println n", "println two" })
    {
        INFO(line);
        auto const effects = effectsOfLine(prompt, line);
        CHECK(effects.contains(Effect::Process));
        CHECK(effects.contains(Effect::State));
    }
}

TEST_CASE("PromptEffects: each definition of a session has its own effects", "[frontend][prompt][effects]")
{
    auto const session = sessionOf("let private hidden () = println 1\n"
                                   "let f () = hidden ()\n"
                                   "let f () = env \"A\"\n"
                                   "let g (x: i64) requires x > 0 = x\n"
                                   "let g (x: i64) = x\n"
                                   "let mut n = 1\n"
                                   "let n = 1\n"
                                   "let private home with get () = env \"HOME\"\n"
                                   "let home with get () = env \"HOME\"\n"
                                   "let act with get () = (fun () -> println 1)\n");
    CHECK_FALSE(session.values.contains("hidden"));
    auto const typeOf = [&](std::string const& name) {
        auto const& effects = session.values.at(name).effects;
        REQUIRE(effects);
        auto text = std::string {};
        for (auto const& arrow: effects->type.arrows)
            text += std::format("{}{}", text.empty() ? "" : "; ", textOf(arrow));
        return text;
    };
    auto const getOf = [&](std::string const& name) {
        auto const& effects = session.values.at(name).effects;
        REQUIRE(effects);
        REQUIRE(effects->get);
        return textOf(*effects->get);
    };
    CHECK(typeOf("f") == "console");
    CHECK(typeOf("f:2") == "env");
    CHECK(session.values.at("g").conditions == Answer::Yes);
    CHECK(session.values.at("g:2").conditions == Answer::No);
    CHECK(getOf("n") == "state");
    CHECK(getOf("n:2") == "none");
    // It declares nothing, so what it does is what counts.
    CHECK(getOf("home") == "env");
    // Nor does it say what the function in its value does.
    CHECK(typeOf("act") == "process, state, gc, threads, shared 0");
}

TEST_CASE("PromptEffects: what each part of a line does", "[frontend][prompt][effects]")
{
    struct Row
    {
        std::vector<std::string> lines;
        std::vector<std::string> effects; ///< Of each part.
    };

    for (auto const& [lines, effects]: std::vector<Row> {
             { .lines = { "println 1" }, .effects = { "console" } },
             { .lines = { "1 + 1" }, .effects = { "none" } },
             { .lines = { "let load u = fetch u", "load \"a\"" },
               .effects = { "none", "fs.write, net, random" } },
             { .lines = { "git status | (lines)" }, .effects = { "process" } },
             { .lines = { "rm a.txt" }, .effects = { "console, fs.write" } },
             { .lines = { "cd .." }, .effects = { "console, env, state" } },
             { .lines = { "echo $HOME" }, .effects = { "console, env" } },
             // How the prompt shows the value is not an effect of the line.
             { .lines = { "ls" }, .effects = { "fs.read" } },
             { .lines = { "println $?" }, .effects = { "console, state" } },
             { .lines = { "let total = ref 0", "total <- 1", "println total.value" },
               .effects = { "state", "state", "console, state" } },
             { .lines = { "let mut n = 1", "n <- 2", "println n" },
               .effects = { "none", "state", "console, state" } },
             { .lines = { "let two = 2", "println two" }, .effects = { "none", "console" } },
             { .lines = { "let ll ...args = & ls -l ...args", "ll -a", "ll" },
               .effects = { "none", "console, fs.read", "console, fs.read" } },
             { .lines = { "let hi () = println 1", "hi" }, .effects = { "none", "console" } },
             { .lines = { "let export X = \"a\"", "X" }, .effects = { "env, state", "none" } },
             { .lines = { "let export mut X = \"a\"", "X <- \"b\"", "X" },
               .effects = { "env, state", "env, state", "state" } },
             // Each part on its own.
             { .lines = { "println 1; ls && git status" }, .effects = { "console", "fs.read", "process" } },
             { .lines = { "let f () = println 1; f ()" }, .effects = { "none", "console" } },
             // A definition that is replaced keeps its effects.
             { .lines = { "let f () = 1", "let g () = f ()", "let f () = println 1", "g ()", "f ()" },
               .effects = { "none", "none", "none", "none", "console" } },
             { .lines = { "let f () = println 1", "let g () = f ()", "let f () = env \"A\"", "g ()", "f ()" },
               .effects = { "none", "none", "none", "console", "env" } },
             // Nothing asks a typed line to end.
             { .lines = { "while true do ()" }, .effects = { "diverge" } },
             { .lines = { "let rec f x = f x", "f 1" }, .effects = { "none", "diverge" } },
             { .lines = { "while true do ignore (& git status)" }, .effects = { "process, diverge" } },
             { .lines = { "let rec f (n: i64): i64 decreases n = if n <= 0 then 0 else f (n - 1)", "f 3" },
               .effects = { "none", "none" } },
         })
    {
        auto test = TestFrontEnd { .checks = EffectChecks::On };
        for (auto const& line: lines)
        {
            INFO(line);
            CHECK_THAT(test.run(line), !ContainsSubstring("line:"));
        }
        CHECK_THAT(test.notices, Catch::Matchers::IsEmpty());
        CHECK(test.effects == effects);

        auto off = TestFrontEnd { .checks = EffectChecks::Off };
        for (auto const& line: lines)
            CHECK_THAT(off.run(line), !ContainsSubstring("line:"));
        CHECK(off.effects == std::vector<std::string>(effects.size(), "not known"));
    }
}

TEST_CASE("PromptEffects: what is wrong in a typed line", "[frontend][prompt][effects]")
{
    auto const messagesOf = [](std::vector<std::string_view> const& lines) {
        auto prompt = PromptRunner {};
        prompt.effects = EffectChecks::On;
        for (auto const& line: lines | std::views::take(lines.size() - 1))
            prompt.define(line);
        return prompt.run(lines.back());
    };
    // What is written has to be right.
    CHECK(messagesOf({ "let f (u: str): unit uses net = println u" })
          == "1:5 'f' uses console, since it calls 'println' in line 1 -> write: uses console\n");
    CHECK(messagesOf({ "let f (u: str): unit uses nett = println u" })
          == "1:27 unknown effect 'nett' -> did you mean 'net'?\n");
    CHECK(messagesOf({ "let rec f (n: i64): i64 uses none = f n" })
          == "1:9 'f' may never finish, since it calls itself in line 1 and nothing shows that this ends -> "
             "write "
             "'decreases …' with what gets smaller, or: uses diverge\n");
    // So has what an earlier line has written, and its rules.
    CHECK(messagesOf({ "let run (g: unit -> unit uses net) = g ()", "run (fun () -> println 1)" })
          == "1:5 this function uses console, but 'run' takes one that uses only net\n");
    CHECK(
        messagesOf({ "let show x = $\"{x}\"", "let total = ref 0", "show total" })
        == "1:6 'show' makes a text of this, so it cannot hold a ref -> give it the content: total.value\n");
    CHECK(messagesOf({ "let l = lazy (println 1)" })
          == "1:15 a 'lazy' has to be pure, but this uses console -> make it a function: fun () -> …\n");
    // The second definition is not called 'show:2' in messages.
    CHECK(messagesOf({ "let show x = 1", "let show x = $\"{x}\"", "let total = ref 0", "show total" })
              .starts_with("1:6 'show' makes a text of this"));
    CHECK(messagesOf({ "let f (g: unit -> unit uses net) (x: i64) uses net requires x > \"a\" = g ()" })
              .starts_with("1:61 "));
}

TEST_CASE("PromptEffects: modules that a line imports", "[frontend][prompt][effects]")
{
    auto test = TestFrontEnd { .checks = EffectChecks::On };
    test.files.addFile("/Tools.endo",
                       "let run (g: unit -> unit uses net): unit uses net = g ()\n"
                       "let greet (): unit uses console = println 1\n"
                       "let mut hidden = 1\n"
                       "let next (): i64 uses state = hidden\n");
    test.files.addFile("/Greedy.endo", "let f (): unit uses net = println 1\n");
    test.files.addFile("/Reader.endo", "import Tools\nlet m = Tools.next ()\nlet k (): i64 = m\n");
    CHECK_THAT(test.run("import Tools"), !ContainsSubstring("line:"));
    CHECK_THAT(test.run("Tools.run (fun () -> println 1)"),
               ContainsSubstring("this function uses console, but 'run' takes one that uses only net"));
    test.effects.clear();
    CHECK(test.run("Tools.greet ()") == "1-15");
    CHECK(test.run("open Tools") == "1-11");
    CHECK(test.run("greet ()") == "1-9");
    CHECK(test.run("let next () = 1") == "1-16");
    CHECK(test.run("next ()") == "1-8");
    CHECK(test.run("Tools.next ()") == "1-14");
    CHECK(test.effects == std::vector<std::string> { "console", "none", "console", "none", "none", "state" });
    // What a module does without saying so is an error in it, so it does not run.
    CHECK_THAT(test.run("import Greedy"), ContainsSubstring("'f' uses console"));
    test.files.addFile("/Looker.endo", "import Tools\nlet m: i64 = Tools.hidden\n");
    CHECK_THAT(test.run("import Looker"),
               ContainsSubstring("the top-level code of a module must be pure, but it uses state"));
    CHECK_THAT(test.run("import Reader"),
               ContainsSubstring("the top-level code of a module must be pure, but it uses state"));
}

TEST_CASE("PromptEffects: a 'uses' without the checks", "[frontend][prompt][effects]")
{
    auto const run = [](std::string_view line) {
        auto prompt = PromptRunner {};
        prompt.effects = EffectChecks::Off;
        return prompt.run(line);
    };
    // As in files, nobody compares it with the code. A name that does not exist can only be a slip.
    CHECK_THAT(run("let f (u: str): unit uses net = println u"), StartsWith("(tree "));
    CHECK(run("let f (u: str): unit uses nett = println u")
          == "1:27 unknown effect 'nett' -> did you mean 'net'?\n");
    CHECK(run("let f (g: unit -> unit uses fs) = g ()")
          == "1:29 unknown effect 'fs' -> write fs.read or fs.write\n");
    // In front of a line, the word is a command like any other.
    CHECK_THAT(run("uses console"), ContainsSubstring("(program"));
}

TEST_CASE("PromptEffects: a type whose module is not found can hold any code", "[frontend][prompt][effects]")
{
    auto const exports =
        exportsOf({ { .name = "Tools", .source = "type Slot = { act: unit -> unit uses console }\n" } });
    auto const furtherWith = [&](std::string_view source, ModuleExports const& known) {
        auto analysis = analysed(source, exports, endo::typedtree::FileKind::Session);
        auto& file = analysis.source.file;
        file.effects = std::move(analysis.effects);
        return openFactsOf(file, known).names.at("f").furtherEffects;
    };
    constexpr auto OfModule = std::string_view { "import Tools\nlet f (s: Tools.Slot) = s\n" };
    CHECK(furtherWith(OfModule, exports) == Answer::No);
    CHECK(furtherWith(OfModule, {}) == Answer::NotKnown);
    // Those of the language and of the file itself are in no module.
    CHECK(furtherWith("type Own = { act: unit -> unit }\nlet f (o: Own) (h: FileHandle) = o\n", {})
          == Answer::No);
}
