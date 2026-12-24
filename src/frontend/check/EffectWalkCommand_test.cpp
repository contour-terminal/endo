// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/Resolver.hpp>
#include <frontend/check/TestEffects.hpp>
#include <frontend/syntax/Parser.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;
using endo::typedtree::Effect;

TEST_CASE("EffectWalkCommand: what a command does", "[frontend][effects]")
{
    checkMain({
        { "& git log\n", "process" },
        { "(& git log)?\n|> ignore\n", "process" },
        { "& cat a.txt | grep b\n", "console, fs.read" },
        { "ignore (& cat a.txt | grep b)\n", "fs.read" },
        { "& cat a.txt > out.txt\n", "console, fs.read, fs.write" },
        { "ignore (& echo a 2>> log.txt)\n", "fs.write" },
        { "ignore (& echo a &> log.txt)\n", "fs.write" },
        { "ignore (& echo a 2>&1)\n", "none" },
        { "& sort < in.txt\n", "console, fs.read" },
        { "ignore (& sort < in.txt)\n", "fs.read" },
        { "& echo *.txt\n", "console, fs.read" },
        { "ignore (& echo a{b,*}.txt)\n", "fs.read" },
        { "ignore (& echo {a,b})\n", "none" },
        { "ignore (& echo \"*.txt\")\n", "none" },
        { "& ls ~\n", "console, fs.read, env" },
        { "ignore (& echo a > ~/out.txt)\n", "fs.write, env" },
        { "ignore (& rm a)\n", "console, fs.write" },
        // What is computed for it.
        { "ignore (& echo (env \"A\" ?| \"\"))\n", "env" },
        { "ignore (& echo $\"{env \"A\" ?| \"\"}\")\n", "env" },
        { "ignore (& { A = (toText (rand 1 2)) } git log)\n", "process, random" },
        { "ignore (& echo a > $\"{rand 1 2}\")\n", "fs.write, random" },
    });
}

TEST_CASE("EffectWalkCommand: a stage with a function does what the function does", "[frontend][effects]")
{
    checkMain({
        { "& git log | (each println << lines)\n", "console, process" },
        { "ignore (& git log | (toUpper))\n", "process" },
        { "ignore (& echo a | (fun s -> println s))\n", "console" },
        { "ignore (& echo a | (toUpper) | tr a b)\n", "none" },
        { "& echo a | (toUpper)\n", "console" },
        { "let run f = ignore (& echo a | (f))\nrun println\n", "console" },
        { "let run f = ignore (& echo a | (f))\nrun ignore\n", "none" },
    });
}

TEST_CASE("EffectWalkCommand: a first stage can read the terminal", "[frontend][effects]")
{
    checkMain({
        { "ignore (& tr a b)\n", "console" },
        { "ignore (& tee a.txt)\n", "console, fs.write" },
        { "ignore (& cat)\n", "console, fs.read" },
        { "ignore (& grep x)\n", "console, fs.read" },
        { "ignore (& echo a | tr a b)\n", "none" },
        { "ignore (& tr a b < in.txt)\n", "fs.read" },
        { "ignore (& echo a | cat)\n", "fs.read" },
        { "ignore (& cat a.txt)\n", "fs.read" },
        { "ignore (& cat a.txt b.txt)\n", "fs.read" },
        { "ignore (& cat ~/a.txt)\n", "fs.read, env" },
        { "ignore (& cat *.txt)\n", "fs.read" },
        { "ignore (& cat {a,b}.txt)\n", "fs.read" },
        { "ignore (& grep x a.txt)\n", "fs.read" },
        { "ignore (& grep x a.txt b.txt)\n", "fs.read" },
        { "ignore (& sort -r)\n", "console, fs.read" },
        { "ignore (& cat a.txt -n)\n", "fs.read" },
        { "ignore (& grep -rn x dir)\n", "fs.read" },
        { "ignore (& grep --recursive x dir)\n", "fs.read" },
        { "ignore (& grep -rn x)\n", "console, fs.read" },
        // An option can take the word behind it.
        { "ignore (& head -n 5)\n", "console, fs.read" },
        { "ignore (& head -n 5 a.txt)\n", "fs.read" },
        { "ignore (& head -n5 a.txt)\n", "fs.read" },
        { "ignore (& cut -d - -f 1 a.txt)\n", "fs.read" },
        { "ignore (& grep -e x)\n", "console, fs.read" },
        { "ignore (& sort -rk 2)\n", "console, fs.read" },
        { "ignore (& cat --indent 2)\n", "console, fs.read" },
        { "ignore (& cat --indent=2 a.txt)\n", "fs.read" },
        { "ignore (& cat --unknown a.txt)\n", "console, fs.read" },
        { "ignore (& cat -- -n)\n", "fs.read" },
        { "ignore (& cat -- -)\n", "console, fs.read" },
        // A `-` that is written is the input, wherever it stands.
        { "ignore (& cat - a.txt b.txt)\n", "console, fs.read" },
        { "ignore (& cat a.txt -)\n", "console, fs.read" },
        { "ignore (& cat \"-\" a.txt b.txt)\n", "console, fs.read" },
        { "ignore (& cat {-,a} b.txt c.txt)\n", "console, fs.read" },
        { "let show (path: str) = ignore (& cat - (path))\nshow \"a\"\n", "console, fs.read" },
        { "let show (path: str) = ignore (& cat $\"-{path}\" a.txt)\nshow \"a\"\n", "console, fs.read" },
        // What is computed never is.
        { "let show (path: str) = ignore (& cat (path))\nshow \"a\"\n", "fs.read" },
        { "let show (path: str) = ignore (& cat $\"{path}\")\nshow \"a\"\n", "fs.read" },
        { "let show (path: str) = ignore (& grep x (path))\nshow \"a\"\n", "fs.read" },
        { "let show (path: str) = ignore (& head -n (path))\nshow \"a\"\n", "console, fs.read" },
        { "let show (x: str) = ignore (& head (x) a.txt)\nshow \"a\"\n", "fs.read" },
        // The elements of a list can be options or a `-`, and there may be none.
        { "let show (paths: list<str>) = ignore (& cat ...paths)\nshow [\"a\"]\n", "console, fs.read" },
        { "let show (paths: list<str>) = ignore (& cat a.txt ...paths)\nshow [\"a\"]\n", "console, fs.read" },
        { "let show (paths: list<str>) = ignore (& wc ...paths a.txt)\nshow [\"a\"]\n", "console, fs.read" },
        { "let show (paths: list<str>) = ignore (& cat -- a.txt ...paths)\nshow [\"a\"]\n",
          "console, fs.read" },
        { "let show (words: list<str>) = ignore (& head -n ...words a.txt)\nshow [\"5\"]\n",
          "console, fs.read" },
        { "let show (paths: list<str>) = ignore (& cat ...paths < in.txt)\nshow [\"a\"]\n", "fs.read" },
        { "let show (paths: list<str>) = ignore (& echo a | cat ...paths)\nshow [\"a\"]\n", "fs.read" },
    });
}

TEST_CASE("EffectWalkCommand: a function with a command", "[frontend][effects]")
{
    checkMain({
        { "let ll ...args = & ls -l ...args\n", "none" },
        { "let ll ...args = & ls -l ...args\nignore (ll ())\n", "console, fs.read" },
        { "let ll ...args = & ls -l ...args\nignore (ll \"-a\")\n", "console, fs.read" },
        { "let branches () = (& git branch)\nignore (branches ())\n", "process" },
    });
}

TEST_CASE("EffectWalkCommand: exported values are environment variables", "[frontend][effects]")
{
    checkMain({
        { "let export X = \"a\"\n", "env" },
        { "println (env \"X\" ?| \"\")\n", "console, env" },
    });
    auto const file = analysed("let export X = \"a\"\n");
    REQUIRE(file.effects.main.causes.size() == 1);
    CHECK(file.effects.main.causes.front().kind == CauseKind::Export);
    CHECK(file.effects.main.causes.front().name == "X");
}

TEST_CASE("EffectWalkCommand: the properties and completers of the shell", "[frontend][effects]")
{
    checkMain(
        {
            { "Prompt.layout <- Prompt.Layout.TwoLine\n", "state" },
            { "let isTwoLine = Prompt.layout == Prompt.Layout.TwoLine\n", "state" },
            { "let sign () = if File.exists \".git\" then \"git> \" else \"> \"\nPrompt.indicator <- sign\n",
              "fs.read, state" },
            { "let branches () =\n"
              "    try (& git branch | (lines)) with\n"
              "    | Error _ -> []\n"
              "Completion.register \"a\" (fun _ _ -> branches () |> map Completion.entry)\n",
              "process, state" },
        },
        endo::typedtree::FileKind::Session);
}

TEST_CASE("EffectWalkCommand: a property has the effects of the half that is used", "[frontend][effects]")
{
    auto const property = std::string { "let home\n"
                                        "    with get () = env \"HOME\" ?| \"\"\n"
                                        "    and set (path: str) = ignore (File.delete path)\n" };
    CHECK(mainOf(analysed(property)) == "none");
    CHECK(mainOf(analysed(property + "ignore home\n")) == "env");
    CHECK(mainOf(analysed(property + "home <- \"a\"\n")) == "fs.write");

    checkMain({
        // Functions in the value.
        { "let act with get () = (fun () -> println 1)\nlet f = act\n", "none" },
        { "let act with get () = (fun () -> println 1)\nact ()\n", "console" },
        { "let act with set (f: unit -> unit) = f ()\nact <- (fun () -> println 1)\n", "console" },
        { "let act with set (f: unit -> unit) = f ()\nact <- (fun () -> ())\n", "none" },
        { "module M =\n    let act with get () = env \"A\"\nignore M.act\n", "env" },
        // One property uses another one.
        { "let a with get () = env \"A\"\nlet b with get () = a\nignore b\n", "env" },
        { "let a with set (x: i64) = println x\nlet f () = a <- 1\nf ()\n", "console" },
    });

    auto const file = analysed(property + "ignore home\n");
    REQUIRE(file.effects.main.causes.size() == 1);
    auto const& cause = file.effects.main.causes.front();
    CHECK(cause.kind == CauseKind::Property);
    CHECK(cause.name == "home");
    CHECK(cause.range.line == 4);
    REQUIRE(cause.through.has_value());
    CHECK(toString(file.effects.bodies.at(*cause.through).complete) == "env");
}

TEST_CASE("EffectWalkCommand: the properties of another module", "[frontend][effects]")
{
    auto exports = exportsOf({ { .name = "Tools",
                                 .source = "let home with get () = \"a\" and set (path: str) = ()\n"
                                           "let act with get () = (fun () -> ())\n" } });
    auto const mainWith = [&](std::string_view code) {
        return mainOf(analysed(std::format("import Tools\n{}", code), exports));
    };
    // As long as nothing is known about it.
    CHECK(mainWith("ignore Tools.home\n") == "process, state");

    auto interface = *exports.at("Tools");
    interface.values.at("home").effects = ValueEffects {
        .type = {},
        .get = LatentEffects { .own = { Effect::Env }, .ofParameters = {} },
        .set = LatentEffects { .own = { Effect::FsWrite }, .ofParameters = {} },
    };
    interface.values.at("act").effects = ValueEffects {
        .type = { .arrows = { { .own = { Effect::Console }, .ofParameters = {} } } },
        .get = LatentEffects {},
        .set = {},
    };
    exports.at("Tools") = std::make_shared<ModuleInterface>(std::move(interface));
    CHECK(mainWith("ignore Tools.home\n") == "env");
    CHECK(mainWith("Tools.home <- \"b\"\n") == "fs.write");
    CHECK(mainWith("let f = Tools.act\n") == "none");
    CHECK(mainWith("Tools.act ()\n") == "console");

    // Each part can be missing.
    auto part = *exports.at("Tools");
    part.values.at("home").effects = ValueEffects { .type = {}, .get = LatentEffects {}, .set = {} };
    part.values.at("act").effects->get = {};
    exports.at("Tools") = std::make_shared<ModuleInterface>(std::move(part));
    CHECK(mainWith("ignore Tools.home\n") == "none");
    CHECK(mainWith("Tools.home <- \"b\"\n") == "process, state");
    CHECK(mainWith("let f = Tools.act\n") == "process, state");
}

TEST_CASE("EffectWalkCommand: the end of a block finishes a value", "[frontend][effects]")
{
    auto const file = analysed("let finish (h: FileHandle): unit = (let use same = h in ())\n");
    auto const& body = file.effects.bodies.at(nodeOf(file, "finish"));
    CHECK(textOf(body.effects) == "fs.write");
    REQUIRE(body.causes.size() == 1);
    CHECK(body.causes.front().kind == CauseKind::Finishes);
    CHECK(body.causes.front().name == "same");

    CHECK(arrowsOf(analysed("type Log = FileHandle where true\n"
                            "let finish (l: Log): unit = (let use same = l in ())\n"),
                   "finish")
          == "fs.write");
}

TEST_CASE("EffectWalkCommand: an arm or loop has the effects of what it finishes", "[frontend][effects]")
{
    constexpr auto Functions =
        std::string_view { "let make (n: str): option<FileHandle> = unreachable\n"
                           "let openAll (n: str): list<FileHandle> = unreachable\n"
                           "let made (n: str): list<option<FileHandle>> = unreachable\n"
                           "let look (h: FileHandle): i64 = unreachable\n" };

    struct Row
    {
        std::string_view code;
        std::string_view effects;
    };

    for (auto const& [code, effects]: std::vector<Row> {
             // A new value is finished.
             { "let f () =\n    match make \"a\" with\n    | Some x -> look x\n    | None -> 0\n",
               "fs.write" },
             { "let f () =\n    for x in openAll \"a\" do println (look x)\n", "console, fs.write" },
             // The arm does not close what a loop has named: `o` still has it. There is a warning.
             { "let f () =\n    for o in made \"a\" do\n        match o with\n"
               "        | Some x -> println (look x)\n        | None -> ()\n",
               "console" },
             { "let f () =\n    match (make \"a\", 1) with\n    | (Some x, _) -> look x\n    | (None, _) -> "
               "0\n",
               "fs.write" },
             // The alternatives name the same value.
             { "let f () =\n    match (make \"a\", 1) with\n    | (Some x, 1) | (Some x, _) -> look x\n"
               "    | (None, _) -> 0\n",
               "fs.write" },
             // One that belongs to something else is not.
             { "let f (h: FileHandle) =\n    match h with\n    | x -> look x\n", "none" },
             { "let pass (h: FileHandle) = h\n"
               "let f (h: FileHandle) =\n    match pass h with\n    | x -> look x\n",
               "none" },
             { "let f (h: FileHandle) =\n    let get () = Some h\n    match get () with\n"
               "    | Some x -> look x\n    | None -> 0\n",
               "none" },
             { "let f (o: option<FileHandle>) =\n    match (o, 1) with\n    | (Some x, _) -> look x\n"
               "    | (None, _) -> 0\n",
               "none" },
             { "let f (hs: list<FileHandle>) =\n    for x in hs do println (look x)\n", "console" },
             // Nor one that the arm gives on.
             { "let f () =\n    match make \"a\" with\n    | Some x -> Some x\n    | None -> None\n",
               "none" },
             // Nobody knows whose this is, so it stays open, which has a warning of its own.
             { "let f (get: unit -> option<FileHandle> uses none) =\n    match get () with\n"
               "    | Some x -> look x\n    | None -> 0\n",
               "none; none" },
             // In a generic function, a value belongs to whoever gave it.
             { "let f (h: FileHandle) =\n    let count get =\n        match get () with\n"
               "        | Some x -> 1\n        | None -> 0\n    count (fun () -> Some h)\n",
               "none" },
             { "let f xs =\n    match head xs with\n    | Some x -> 1\n    | None -> 0\n", "none" },
         })
    {
        INFO(code);
        CHECK(arrowsOf(analysed(std::format("{}{}", Functions, code)), "f") == effects);
    }

    auto const file = analysed(std::format(
        "{}let f () =\n    match make \"a\" with\n    | Some x -> look x\n    | None -> 0\n", Functions));
    auto const& causes = file.effects.bodies.at(nodeOf(file, "f")).causes;
    REQUIRE(causes.size() == 1);
    CHECK(causes.front().kind == CauseKind::Finishes);
    CHECK(causes.front().name == "x");
    CHECK(causes.front().range.line == 7);
}

TEST_CASE("EffectWalkCommand: what finishes a value may not be known", "[frontend][effects]")
{
    auto const source = inferred("let finish (h: FileHandle): unit = (let use same = h in ())\n");
    auto const effectsWith = [&](Catalogue const& catalogue) {
        auto const effects = inferEffects(source.file, {}, {}, catalogue, {});
        return toString(effects.bodies.at(source.file.resolved.bindings.back().node).complete);
    };
    CHECK(effectsWith(Catalogue::builtIn()) == "fs.write");
    auto const empty = Catalogue::load({});
    REQUIRE(empty.has_value());
    CHECK(effectsWith(*empty) == "process, state");
}

TEST_CASE("EffectWalkCommand: the words that a line gives to a function", "[frontend][effects]")
{
    auto const effectsWith = [](std::string_view word) {
        auto diagnostics = Diagnostics { "t.endo" };
        auto file = syntax::parse(std::format("let count (words: list<str>) = length words\n"
                                              "let n = count []\n& echo {}\n",
                                              word),
                                  "t.endo",
                                  diagnostics);
        // Only the reader of typed lines makes such a list: from the words behind the function.
        auto& command =
            std::get<syntax::CommandExpr>(std::get<syntax::ExprStmt>(file.statements.at(2)->node).expr->node);
        auto& words = std::get<syntax::ProgramStage>(command.stages.front()).arguments;
        auto& call = *std::get<syntax::Let>(file.statements.at(1)->node).bindings.front().body;
        std::get<syntax::Call>(call.node).arguments.front()->node =
            syntax::WordList { .words = std::move(words) };
        file.statements.pop_back();
        auto names = resolve(
            std::move(file), endo::typedtree::FileKind::Script, Catalogue::builtIn(), {}, diagnostics);
        auto const typed = infer(std::move(names), Catalogue::builtIn(), {}, diagnostics);
        INFO(messages(diagnostics.all() | std::ranges::to<std::vector>()));
        REQUIRE_FALSE(diagnostics.hasErrors());
        return toString(inferEffects(typed, {}, {}, Catalogue::builtIn(), {}).main.effects.own);
    };
    CHECK(effectsWith("a") == "none");
    CHECK(effectsWith("*.txt") == "fs.read");
    CHECK(effectsWith("~/a") == "env");
    CHECK(effectsWith("(toText (rand 1 2))") == "random");
}
