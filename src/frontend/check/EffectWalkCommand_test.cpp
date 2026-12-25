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
        { .source = "& git log\n", .effects = "process" },
        { .source = "(& git log)?\n|> ignore\n", .effects = "process" },
        { .source = "& cat a.txt | grep b\n", .effects = "console, fs.read" },
        { .source = "ignore (& cat a.txt | grep b)\n", .effects = "fs.read" },
        { .source = "& cat a.txt > out.txt\n", .effects = "console, fs.read, fs.write" },
        { .source = "ignore (& echo a 2>> log.txt)\n", .effects = "fs.write" },
        { .source = "ignore (& echo a &> log.txt)\n", .effects = "fs.write" },
        { .source = "ignore (& echo a 2>&1)\n", .effects = "none" },
        { .source = "& sort < in.txt\n", .effects = "console, fs.read" },
        { .source = "ignore (& sort < in.txt)\n", .effects = "fs.read" },
        { .source = "& echo *.txt\n", .effects = "console, fs.read" },
        { .source = "ignore (& echo a{b,*}.txt)\n", .effects = "fs.read" },
        { .source = "ignore (& echo {a,b})\n", .effects = "none" },
        { .source = "ignore (& echo \"*.txt\")\n", .effects = "none" },
        { .source = "& ls ~\n", .effects = "console, fs.read, env" },
        { .source = "ignore (& echo a > ~/out.txt)\n", .effects = "fs.write, env" },
        { .source = "ignore (& rm a)\n", .effects = "console, fs.write" },
        // What is computed for it.
        { .source = "ignore (& echo (env \"A\" ?| \"\"))\n", .effects = "env" },
        { .source = "ignore (& echo $\"{env \"A\" ?| \"\"}\")\n", .effects = "env" },
        { .source = "ignore (& { A = (toText (rand 1 2)) } git log)\n", .effects = "process, random" },
        { .source = "ignore (& echo a > $\"{rand 1 2}\")\n", .effects = "fs.write, random" },
    });
}

TEST_CASE("EffectWalkCommand: a stage with a function does what the function does", "[frontend][effects]")
{
    checkMain({
        { .source = "& git log | (each println << lines)\n", .effects = "console, process" },
        { .source = "ignore (& git log | (toUpper))\n", .effects = "process" },
        { .source = "ignore (& echo a | (fun s -> println s))\n", .effects = "console" },
        { .source = "ignore (& echo a | (toUpper) | tr a b)\n", .effects = "none" },
        { .source = "& echo a | (toUpper)\n", .effects = "console" },
        { .source = "let run f = ignore (& echo a | (f))\nrun println\n", .effects = "console" },
        { .source = "let run f = ignore (& echo a | (f))\nrun ignore\n", .effects = "none" },
    });
}

TEST_CASE("EffectWalkCommand: a first stage can read the terminal", "[frontend][effects]")
{
    checkMain({
        { .source = "ignore (& tr a b)\n", .effects = "console" },
        { .source = "ignore (& tee a.txt)\n", .effects = "console, fs.write" },
        { .source = "ignore (& cat)\n", .effects = "console, fs.read" },
        { .source = "ignore (& grep x)\n", .effects = "console, fs.read" },
        { .source = "ignore (& echo a | tr a b)\n", .effects = "none" },
        { .source = "ignore (& tr a b < in.txt)\n", .effects = "fs.read" },
        { .source = "ignore (& echo a | cat)\n", .effects = "fs.read" },
        { .source = "ignore (& cat a.txt)\n", .effects = "fs.read" },
        { .source = "ignore (& cat a.txt b.txt)\n", .effects = "fs.read" },
        { .source = "ignore (& cat ~/a.txt)\n", .effects = "fs.read, env" },
        { .source = "ignore (& cat *.txt)\n", .effects = "fs.read" },
        { .source = "ignore (& cat {a,b}.txt)\n", .effects = "fs.read" },
        { .source = "ignore (& grep x a.txt)\n", .effects = "fs.read" },
        { .source = "ignore (& grep x a.txt b.txt)\n", .effects = "fs.read" },
        { .source = "ignore (& sort -r)\n", .effects = "console, fs.read" },
        { .source = "ignore (& cat a.txt -n)\n", .effects = "fs.read" },
        { .source = "ignore (& grep -rn x dir)\n", .effects = "fs.read" },
        { .source = "ignore (& grep --recursive x dir)\n", .effects = "fs.read" },
        { .source = "ignore (& grep -rn x)\n", .effects = "console, fs.read" },
        // An option can take the word behind it.
        { .source = "ignore (& head -n 5)\n", .effects = "console, fs.read" },
        { .source = "ignore (& head -n 5 a.txt)\n", .effects = "fs.read" },
        { .source = "ignore (& head -n5 a.txt)\n", .effects = "fs.read" },
        { .source = "ignore (& cut -d - -f 1 a.txt)\n", .effects = "fs.read" },
        { .source = "ignore (& grep -e x)\n", .effects = "console, fs.read" },
        { .source = "ignore (& sort -rk 2)\n", .effects = "console, fs.read" },
        { .source = "ignore (& cat --indent 2)\n", .effects = "console, fs.read" },
        { .source = "ignore (& cat --indent=2 a.txt)\n", .effects = "fs.read" },
        { .source = "ignore (& cat --unknown a.txt)\n", .effects = "console, fs.read" },
        { .source = "ignore (& cat -- -n)\n", .effects = "fs.read" },
        { .source = "ignore (& cat -- -)\n", .effects = "console, fs.read" },
        // A `-` that is written is the input, wherever it stands.
        { .source = "ignore (& cat - a.txt b.txt)\n", .effects = "console, fs.read" },
        { .source = "ignore (& cat a.txt -)\n", .effects = "console, fs.read" },
        { .source = "ignore (& cat \"-\" a.txt b.txt)\n", .effects = "console, fs.read" },
        { .source = "ignore (& cat {-,a} b.txt c.txt)\n", .effects = "console, fs.read" },
        // What a pattern finds never is.
        { .source = "ignore (& cat -*)\n", .effects = "fs.read" },
        { .source = "ignore (& cat {-*,a})\n", .effects = "fs.read" },
        { .source = "let show (path: str) = ignore (& cat - (path))\nshow \"a\"\n",
          .effects = "console, fs.read" },
        { .source = "let show (path: str) = ignore (& cat $\"-{path}\" a.txt)\nshow \"a\"\n",
          .effects = "console, fs.read" },
        // What is computed never is.
        { .source = "let show (path: str) = ignore (& cat (path))\nshow \"a\"\n", .effects = "fs.read" },
        { .source = "let show (path: str) = ignore (& cat $\"{path}\")\nshow \"a\"\n", .effects = "fs.read" },
        { .source = "let show (path: str) = ignore (& grep x (path))\nshow \"a\"\n", .effects = "fs.read" },
        { .source = "let show (path: str) = ignore (& head -n (path))\nshow \"a\"\n",
          .effects = "console, fs.read" },
        { .source = "let show (x: str) = ignore (& head (x) a.txt)\nshow \"a\"\n", .effects = "fs.read" },
        // The elements of a list can be options or a `-`, and there may be none.
        { .source = "let show (paths: list<str>) = ignore (& cat ...paths)\nshow [\"a\"]\n",
          .effects = "console, fs.read" },
        { .source = "let show (paths: list<str>) = ignore (& cat a.txt ...paths)\nshow [\"a\"]\n",
          .effects = "console, fs.read" },
        { .source = "let show (paths: list<str>) = ignore (& wc ...paths a.txt)\nshow [\"a\"]\n",
          .effects = "console, fs.read" },
        { .source = "let show (paths: list<str>) = ignore (& cat -- a.txt ...paths)\nshow [\"a\"]\n",
          .effects = "console, fs.read" },
        { .source = "let show (words: list<str>) = ignore (& head -n ...words a.txt)\nshow [\"5\"]\n",
          .effects = "console, fs.read" },
        { .source = "let show (paths: list<str>) = ignore (& cat ...paths < in.txt)\nshow [\"a\"]\n",
          .effects = "fs.read" },
        { .source = "let show (paths: list<str>) = ignore (& echo a | cat ...paths)\nshow [\"a\"]\n",
          .effects = "fs.read" },
    });
}

TEST_CASE("EffectWalkCommand: a function with a command", "[frontend][effects]")
{
    checkMain({
        { .source = "let ll ...args = & ls -l ...args\n", .effects = "none" },
        { .source = "let ll ...args = & ls -l ...args\nignore (ll ())\n", .effects = "console, fs.read" },
        { .source = "let ll ...args = & ls -l ...args\nignore (ll \"-a\")\n", .effects = "console, fs.read" },
        { .source = "let branches () = (& git branch)\nignore (branches ())\n", .effects = "process" },
    });
}

TEST_CASE("EffectWalkCommand: exported values are environment variables", "[frontend][effects]")
{
    checkMain({
        { .source = "let export X = \"a\"\n", .effects = "env, state" },
        { .source = "Env.set \"X\" \"a\"\n", .effects = "env, state" },
        { .source = "& cd \"/\"\n", .effects = "console, env, state" },
        { .source = "println (env \"X\" ?| \"\")\n", .effects = "console, env" },
    });
    auto const file = analysed("let export X = \"a\"\n");
    REQUIRE(file.effects.main.causes.size() == 2);
    for (auto const& cause: file.effects.main.causes)
    {
        CHECK(cause.kind == CauseKind::Export);
        CHECK(cause.name == "X");
    }
    // An assignment sets the variable again.
    CHECK(arrowsOf(analysed("let export mut X = \"a\"\nlet f () = X <- \"b\"\n"), "f") == "env, state");
    CHECK(arrowsOf(analysed("let export mut X = \"a\"\nlet f () = X\n"), "f") == "state");
    CHECK(arrowsOf(analysed("let mut X = \"a\"\nlet f () = X <- \"b\"\n"), "f") == "state");
}

TEST_CASE("EffectWalkCommand: the properties and completers of the shell", "[frontend][effects]")
{
    checkMain(
        {
            { .source = "Prompt.layout <- Prompt.Layout.TwoLine\n", .effects = "state" },
            { .source = "let isTwoLine = Prompt.layout == Prompt.Layout.TwoLine\n", .effects = "state" },
            { .source = "let sign () = if File.exists \".git\" then \"git> \" else \"> \"\nPrompt.indicator "
                        "<- sign\n",
              .effects = "fs.read, state" },
            { .source = "let branches () =\n"
                        "    try (& git branch | (lines)) with\n"
                        "    | Error _ -> []\n"
                        "Completion.register \"a\" (fun _ _ -> branches () |> map Completion.entry)\n",
              .effects = "process, state" },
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
        { .source = "let act with get () = (fun () -> println 1)\nlet f = act\n", .effects = "none" },
        { .source = "let act with get () = (fun () -> println 1)\nact ()\n", .effects = "console" },
        { .source = "let act with set (f: unit -> unit) = f ()\nact <- (fun () -> println 1)\n",
          .effects = "console" },
        { .source = "let act with set (f: unit -> unit) = f ()\nact <- (fun () -> ())\n", .effects = "none" },
        { .source = "module M =\n    let act with get () = env \"A\"\nignore M.act\n", .effects = "env" },
        // One property uses another one.
        { .source = "let a with get () = env \"A\"\nlet b with get () = a\nignore b\n", .effects = "env" },
        { .source = "let a with set (x: i64) = println x\nlet f () = a <- 1\nf ()\n", .effects = "console" },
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
    CHECK(mainWith("ignore Tools.home\n") == "process, state, gc, threads, shared 0");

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
    CHECK(mainWith("Tools.home <- \"b\"\n") == "process, state, gc, threads, shared 0");
    CHECK(mainWith("let f = Tools.act\n") == "process, state, gc, threads, shared 0");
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
             { .code = "let f () =\n    match make \"a\" with\n    | Some x -> look x\n    | None -> 0\n",
               .effects = "fs.write" },
             { .code = "let f () =\n    for x in openAll \"a\" do println (look x)\n",
               .effects = "console, fs.write" },
             // The arm does not close what a loop has named: `o` still has it. There is a warning.
             { .code = "let f () =\n    for o in made \"a\" do\n        match o with\n"
                       "        | Some x -> println (look x)\n        | None -> ()\n",
               .effects = "console" },
             { .code = "let f () =\n    match (make \"a\", 1) with\n    | (Some x, _) -> look x\n    | "
                       "(None, _) -> "
                       "0\n",
               .effects = "fs.write" },
             // The alternatives name the same value.
             { .code =
                   "let f () =\n    match (make \"a\", 1) with\n    | (Some x, 1) | (Some x, _) -> look x\n"
                   "    | (None, _) -> 0\n",
               .effects = "fs.write" },
             // One that belongs to something else is not.
             { .code = "let f (h: FileHandle) =\n    match h with\n    | x -> look x\n", .effects = "none" },
             { .code = "let pass (h: FileHandle) = h\n"
                       "let f (h: FileHandle) =\n    match pass h with\n    | x -> look x\n",
               .effects = "none" },
             { .code = "let f (h: FileHandle) =\n    let get () = Some h\n    match get () with\n"
                       "    | Some x -> look x\n    | None -> 0\n",
               .effects = "none" },
             { .code = "let f (o: option<FileHandle>) =\n    match (o, 1) with\n    | (Some x, _) -> look x\n"
                       "    | (None, _) -> 0\n",
               .effects = "none" },
             { .code = "let f (hs: list<FileHandle>) =\n    for x in hs do println (look x)\n",
               .effects = "console" },
             // Nor one that the arm gives on.
             { .code = "let f () =\n    match make \"a\" with\n    | Some x -> Some x\n    | None -> None\n",
               .effects = "none" },
             // Nobody knows whose this is, so it stays open, which has a warning of its own.
             { .code = "let f (get: unit -> option<FileHandle> uses none) =\n    match get () with\n"
                       "    | Some x -> look x\n    | None -> 0\n",
               .effects = "none; none" },
             // In a generic function, a value belongs to whoever gave it.
             { .code = "let f (h: FileHandle) =\n    let count get =\n        match get () with\n"
                       "        | Some x -> 1\n        | None -> 0\n    count (fun () -> Some h)\n",
               .effects = "none" },
             { .code = "let f xs =\n    match head xs with\n    | Some x -> 1\n    | None -> 0\n",
               .effects = "none" },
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
    CHECK(effectsWith(*empty) == "process, state, gc, threads, shared 0");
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
