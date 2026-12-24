// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/TestEffects.hpp>
#include <frontend/prompt/TestPrompt.hpp>

/// What the analysis of effects makes of the forms that only the prompt has, and of the names of sessions.
/// The prompt itself does not ask for it yet.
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
    CHECK(messages(checked.diagnostics) == "");
    REQUIRE(checked.typed);
    auto const& file = *checked.typed;
    return inferEffects(file, loopsIn(file.resolved.file), Catalogue::builtIn(), checked.imported)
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
             { "let x = (& sort)", "console, fs.read" },
             { "let x = (& sort <<< a)", "fs.read" },
             { "let x = (& sort <<< $HOME)", "fs.read, env" },
             // What would be captured goes to the terminal.
             { "let x = (& echo a)", "none" },
             { "let x = (& echo a >&2)", "console" },
             { "let x = (& echo a 2>&1)", "none" },
             // The words of a `$NAME` or `$(command)` are names, but there may be none.
             { "let x = (& cat $(ls) a.txt)", "fs.read" },
             { "let x = (& cat $f a.txt)", "fs.read, env" },
             { "let x = (& cat $(ls))", "console, fs.read" },
             { "let x = (& cat a.txt $(ls))", "fs.read" },
             { "let x = (& cat - $(ls) a.txt)", "console, fs.read" },
             { "let x = (& cat ...([\"a\"]) $(ls) a.txt)", "console, fs.read" },
             { "let x = (& cat -- $(ls) a.txt)", "fs.read" },
             { "let x = (& head -n $(echo 5) a.txt)", "console, fs.read" },
             { "let x = (& head -n $(echo 5) a.txt b.txt)", "fs.read" },
             { "let x = (& head -n 5 $(echo a) a.txt)", "fs.read" },
             { "let x = (& grep $(echo a) a.txt)", "console, fs.read" },
             // A job belongs to the session.
             { "sleep 5 &", "console, process, clock, state" },
             { "make &", "process, state" },
         })
    {
        INFO(line);
        CHECK(toString(effectsOfLine(prompt, line)) == effects);
    }
}

TEST_CASE("PromptEffects: the words behind a function", "[frontend][prompt][effects]")
{
    auto prompt = PromptRunner {};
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
    CHECK(typeOf("act") == "process, state");
}

TEST_CASE("PromptEffects: a typed line has no clauses yet", "[frontend][prompt][effects]")
{
    CHECK(PromptRunner {}.run(
              "let f (g: unit -> unit uses net) (x: i64) uses net requires x > 0 decreases x = g ()")
          == "1:24 'uses' is not supported yet\n"
             "1:43 'uses' is not supported yet\n"
             "1:52 'requires' is not supported yet\n"
             "1:67 'decreases' is not supported yet\n");
}
