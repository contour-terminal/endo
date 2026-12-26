// SPDX-License-Identifier: Apache-2.0
#include <http/HttpClient.hpp>
#include <http/LocalTcpListener.hpp>

#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <expected>
#include <format>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <codegen/Builtins.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/TestFixes.hpp>
#include <isoline/api/Engine.hpp>
#include <program/EmbeddedLibrary.hpp>
#include <program/Program.hpp>
#include <program/System.hpp>
#include <runtime/EmbeddedCode.hpp>
#include <runtime/Host.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/Session.hpp>
#include <runtime/SharedRuntime.hpp>
#include <runtime/natives/Connections.hpp>
#include <typedtree/Tree.hpp>
#include <verifier/Solver.hpp>

using namespace endo;

namespace
{

/// Collects what programs print.
class TestHost final: public runtime::Host
{
  public:
    platform::WriteResult write(runtime::Stream stream, std::string_view text) noexcept override
    {
        (stream == runtime::Stream::Output ? output : errors) += text;
        return platform::WriteResult::Complete;
    }

    platform::WriteResult flush() noexcept override { return platform::WriteResult::Complete; }

    [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override { return runtime::CtrlC::NotPressed; }

    std::string output;
    std::string errors;
};

/// The modules that the sources below import.
[[nodiscard]] core::platform::testing::InMemoryFileSystem moduleFiles()
{
    auto files = core::platform::testing::InMemoryFileSystem {};
    files.addDirectory("/w");
    files.addFile("/w/Good.endo", "let twice (x: i64): i64 = x\n");
    files.addDirectory("/w/Tools");
    files.addFile("/w/Tools/Text.endo", "import Names\nlet hello (): str = Names.name + \"!\"\n");
    files.addFile("/w/Tools/Names.endo", "let name: str = \"Ada\"\n");
    files.addFile("/w/Bad.endo", "let one: str = 1\n");
    files.addFile("/w/Sizes.endo",
                  "type Below<'n: i64> = i64 where self >= 0 && self < 'n\n"
                  "type Vec<'a, 'n: i64> = list<'a> where length self == 'n\n"
                  "let nth (xs: Vec<'a, 'n>) (i: Below<'n>): 'a = xs[i]\n"
                  "let give (f: (i: i64 where i > 0) -> i64) (n: i64): i64 = f n\n"
                  "let safe (o: option<(i64 where self > 0)>): bool = true\n");
    return files;
}

/// The library, which counts how often it is asked.
class CountingLibrary final: public program::LibraryModules
{
  public:
    [[nodiscard]] std::expected<program::LibraryModule, std::string> find(std::string_view name) override
    {
        names.emplace_back(name);
        return program::EmbeddedLibrary::instance().find(name);
    }

    std::vector<std::string> names; ///< What it was asked for.
};

[[nodiscard]] std::expected<program::Program, program::Rejection> compiled(
    std::string source, program::Libraries libraries = program::EmbeddedLibrary::instance())
{
    auto const files = moduleFiles();
    auto modules = frontend::FileModuleSource { files, {} };
    // The programs are about how they run, so they leave out what they do.
    auto text = frontend::testing::withEffects(std::move(source), modules, "/w/t.endo");
    return program::compile("/w/t.endo", std::move(text), modules, libraries);
}

/// @return What a source prints and how it ends, or why it is rejected.
[[nodiscard]] std::string outcomeOf(std::string source)
{
    auto result = compiled(std::move(source));
    if (!result)
    {
        auto text = std::format("rejected {}\n", static_cast<int>(result.error().kind));
        for (auto const& diagnostic: result.error().diagnostics)
            text += program::toLine(diagnostic) + "\n";
        return text;
    }
    auto host = TestHost {};
    auto session = runtime::Session::create({}, host);
    REQUIRE(session.has_value());
    auto const ending = program::run(*session, *std::move(result));
    if (!ending)
        return "defect: " + ending.error();
    auto const [code, message] = program::exitOf(*ending, "t.endo");
    return std::format("{}exit {}{}{}", host.output, code, message.empty() ? "" : " ", message);
}

[[nodiscard]] program::RejectionKind kindOf(std::string source)
{
    auto const result = compiled(std::move(source));
    REQUIRE_FALSE(result.has_value());
    CHECK(std::ranges::any_of(result.error().diagnostics, [](frontend::Diagnostic const& each) {
        return each.severity == frontend::Severity::Error;
    }));
    return result.error().kind;
}

} // namespace

TEST_CASE("Program.a_source_runs")
{
    CHECK(outcomeOf("let twice (x: i32) = i64 x * 2\nprintln (twice 21)\nprintln \"end\"")
          == "42\nend\nexit 0");
}

namespace
{

/// Gives the same verdict for every question.
class ScriptedSolver final: public verifier::Solver
{
  public:
    explicit ScriptedSolver(verifier::Answer answer): _answer { answer } {}

    [[nodiscard]] std::string identity() const override { return "scripted"; }

    [[nodiscard]] std::expected<verifier::Verdict, verifier::SolverError> decide(
        verifier::Terms const& /*terms*/, verifier::Question const& /*question*/) override
    {
        return verifier::Verdict { .answer = _answer, .example = {}, .reason = "it took too long" };
    }

  private:
    verifier::Answer _answer;
};

/// @return The messages for a source that is compiled with a solver that always says the same; empty if there
/// is a
///         program.
[[nodiscard]] std::string messagesFor(std::string source,
                                      proving::ProofDemand demand,
                                      verifier::Answer answer)
{
    auto files = moduleFiles();
    files.addFile("/w/Half.endo", "let half (n: i64): i64 = n / 2\n");
    files.addFile("/w/Uses.endo", "import Half\nlet quarter (n: i64): i64 = Half.half n\n");
    files.addFile("/w/Waived.endo", "without proof\nlet fifth (n: i64): i64 = n / 5\n");
    files.addFile("/w/Proven.endo", "requires proof\nlet third (n: i64): i64 = n / 3\n");
    auto modules = frontend::FileModuleSource { files, {} };
    auto const result = program::compile("/w/t.endo",
                                         std::move(source),
                                         modules,
                                         program::EmbeddedLibrary::instance(),
                                         frontend::DefaultEffectChecks,
                                         codegen::InterruptChecks::InLongRuns,
                                         { .choice = { .demand = demand }, .solver = [&] {
                                              return std::make_unique<ScriptedSolver>(answer);
                                          } });
    if (result)
        return {};
    CHECK(result.error().kind == program::RejectionKind::NotProven);
    auto text = std::string {};
    for (auto const& each: result.error().diagnostics)
        text += program::toLine(each) + "\n";
    return text;
}

} // namespace

TEST_CASE("Program.what_needs_a_proof_does_not_run_without_one")
{
    using proving::ProofDemand;
    using verifier::Answer;
    constexpr auto Plain = "uses console\nlet f (n: i64): i64 = n / 2\nprintln (f 4)\n";
    constexpr auto Asking = "uses console\nrequires proof\nlet f (n: i64): i64 = n / 2\nprintln (f 4)\n";

    // Only who asks for a proof needs one.
    CHECK(messagesFor(Plain, ProofDemand::WhereAsked, Answer::Unknown).empty());
    CHECK(messagesFor(Plain, ProofDemand::WholeProgram, Answer::Unknown).starts_with("/w/t.endo:2:23: "));
    CHECK(messagesFor(Asking, ProofDemand::WhereAsked, Answer::Unknown).starts_with("/w/t.endo:3:23: "));
    CHECK(messagesFor(Plain, ProofDemand::WholeProgram, Answer::Proven).empty());
    CHECK(messagesFor(Asking, ProofDemand::WhereAsked, Answer::Proven).empty());

    // What `endo FILE` asks for: a proof, unless the file says that it has none.
    constexpr auto Waiving = "uses console\nwithout proof\nlet f (n: i64): i64 = n / 2\nprintln (f 4)\n";
    CHECK(messagesFor(Plain, ProofDemand::UnlessWaived, Answer::Unknown).starts_with("/w/t.endo:2:23: "));
    CHECK(messagesFor(Plain, ProofDemand::UnlessWaived, Answer::Proven).empty());
    CHECK(messagesFor(Waiving, ProofDemand::UnlessWaived, Answer::Unknown).empty());
    CHECK(messagesFor(Waiving, ProofDemand::WholeProgram, Answer::Unknown).starts_with("/w/t.endo:3:23: "));
}

namespace
{

/// A prover with a mistake: it says of every check that it cannot fail.
class WrongSolver final: public verifier::Solver
{
  public:
    [[nodiscard]] std::string identity() const override { return "wrong"; }

    [[nodiscard]] std::expected<verifier::Verdict, verifier::SolverError> decide(
        verifier::Terms const& /*terms*/, verifier::Question const& question) override
    {
        auto const isCheck = question.kind == verifier::QuestionKind::Check;
        return verifier::Verdict { .answer = isCheck ? verifier::Answer::Proven : verifier::Answer::Unknown,
                                   .example = {},
                                   .reason = {} };
    }
};

} // namespace

TEST_CASE("Program.only_omitted_checks_trust_the_prover")
{
    auto const outcomeWith = [](std::string source, proving::ProvenChecks checks) {
        auto files = moduleFiles();
        files.addFile("/w/Limits.endo",
                      "let next (n: i64): i64\n    requires n < 10\n  = n + 9223372036854775807\n");
        auto modules = frontend::FileModuleSource { files, {} };
        auto result =
            program::compile("/w/t.endo",
                             std::move(source),
                             modules,
                             program::EmbeddedLibrary::instance(),
                             frontend::DefaultEffectChecks,
                             codegen::InterruptChecks::InLongRuns,
                             { .choice = { .demand = proving::ProofDemand::UnlessWaived, .checks = checks },
                               .solver = [] { return std::make_unique<WrongSolver>(); } });
        for (auto const& each: result ? std::vector<frontend::Diagnostic> {} : result.error().diagnostics)
            UNSCOPED_INFO(program::toLine(each));
        REQUIRE(result.has_value());
        auto host = TestHost {};
        auto session = runtime::Session::create({}, host);
        REQUIRE(session.has_value());
        auto const ending = program::run(*session, *std::move(result));
        REQUIRE(ending.has_value());
        auto const [code, message] = program::exitOf(*ending, "t.endo");
        return std::format("{}exit {}{}{}", host.output, code, message.empty() ? "" : " ", message);
    };
    using enum proving::ProvenChecks;
    constexpr auto Wrong =
        "uses console\nlet next (n: i64): i64 = n + 1\nprintln (next 9223372036854775807)\n";
    CHECK(outcomeWith(Wrong, Kept).starts_with("exit 1 /w/t.endo:2:26: check failed: "));
    CHECK(outcomeWith(Wrong, Omitted) == "-9223372036854775808\nexit 0");

    // A file without a proof keeps all of its checks.
    constexpr auto Waived = "uses console\nwithout proof\nlet next (n: i64): i64 = n + 1\n"
                            "println (next 9223372036854775807)\n";
    CHECK(outcomeWith(Waived, Omitted).contains("check failed: "));

    // Others can call the function of a module, so its 'requires' stays.
    constexpr auto Importing = "uses console\nimport Limits\nprintln (Limits.next 10)\n";
    CHECK(outcomeWith(Importing, Omitted).starts_with("exit 1 /w/Limits.endo:2:"));
}

TEST_CASE("Program.a_proof_covers_the_modules_that_a_file_needs")
{
    using proving::ProofDemand;
    using verifier::Answer;
    auto const wrongIn = [](std::string source) {
        return messagesFor(std::move(source), ProofDemand::WhereAsked, Answer::Unknown);
    };
    // Also those that it needs only through another one
    CHECK(wrongIn("requires proof\nimport Uses\nlet a = Uses.quarter 8\n").contains("Half.endo:1:26: "));
    // A module that asks for it needs it in every program, and nothing else does.
    auto const ofModule = wrongIn("import Proven\nlet a = Proven.third 9 / 2\n");
    CHECK(ofModule.contains("Proven.endo:2:27: "));
    CHECK_FALSE(ofModule.contains("t.endo"));

    // A module that waives its proof runs in any program but in one that asks for the proof of all.
    auto const usingWaived = [](std::string source) {
        return messagesFor(std::move(source), ProofDemand::UnlessWaived, Answer::Unknown);
    };
    CHECK(usingWaived("import Waived\nlet a = Waived.fifth 9\n").empty());
    CHECK(usingWaived("requires proof\nimport Waived\nlet a = Waived.fifth 9\n")
              .contains("Waived.endo:2:27: "));
}

TEST_CASE("Program.a_proof_rests_on_nothing_that_is_not_proven")
{
    using proving::ProofDemand;
    using verifier::Answer;
    auto const wrongIn = [](std::string source, Answer answer) {
        return messagesFor(std::move(source), ProofDemand::WhereAsked, answer);
    };
    CHECK(
        wrongIn("requires proof\nlet f (n: i64) =\n    assume n > 0 because \"so\"\n    n\n", Answer::Unknown)
            .contains("nothing proves this 'assume'"));
    CHECK(
        wrongIn("requires proof\nlet rec f (n: i64): i64 = if n < 1 then 0 else f (n - 1)\n", Answer::Unknown)
            .contains("nothing proves that 'f' ends"));
    // Who says so may go on for ever.
    CHECK(wrongIn("requires proof\nlet rec f (n: i64): i64 uses diverge\n  = f n\n", Answer::Proven).empty());
}

TEST_CASE("Program.without_a_solver_nothing_is_proven")
{
    auto const files = moduleFiles();
    auto modules = frontend::FileModuleSource { files, {} };
    auto const result = program::compile(
        "/w/t.endo", "requires proof\nlet a = 1\n", modules, program::EmbeddedLibrary::instance());
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().kind == program::RejectionKind::NotProven);
    CHECK(program::toLine(result.error().diagnostics.front())
              .starts_with("/w/t.endo:1:1: nothing can be proven: "));
}

TEST_CASE("Program.the_functions_for_commands_can_be_called")
{
    CHECK(outcomeOf("println (Command.quote \"a*b\")\nprint (Command.endLine \"c\")") == "a\\*b\nc\nexit 0");
}

TEST_CASE("Program.the_marks_of_data_cannot_be_called")
{
    CHECK(outcomeOf("println (Command.data \"a\")").starts_with("rejected 0\n/w/t.endo:1:10: "));
    CHECK(outcomeOf("println (length (Command.dataWords [\"a\"]))")
              .starts_with("rejected 0\n/w/t.endo:1:18: "));
}

TEST_CASE("Program.a_failed_check_names_its_place")
{
    CHECK(outcomeOf("#!/usr/bin/env endo\nuses console\nlet f (x: i64) = 10 / x\nprintln (f 0)")
              .starts_with("exit 1 /w/t.endo:3:"));
}

TEST_CASE("Program.mistakes_have_their_places")
{
    // Of the parser, the resolver, the inference, the patterns and the rules.
    CHECK(outcomeOf("let x =\n").starts_with("rejected 0\n/w/t.endo:"));
    CHECK(outcomeOf("println nothing").starts_with("rejected 0\n/w/t.endo:1:9: "));
    CHECK(outcomeOf("let x: str = 1").starts_with("rejected 0\n/w/t.endo:1:14: expected str, got i64"));
    CHECK(outcomeOf("let f (b: bool) =\n    match b with\n    | true -> 1")
              .starts_with("rejected 0\n/w/t.endo:2:"));
    CHECK(outcomeOf("42").starts_with("rejected 0\n/w/t.endo:1:1: this value is not used"));
}

TEST_CASE("Program.a_warning_says_that_it_is_one")
{
    auto const program = compiled(
        "uses console\nlet f (b: bool) =\n    match b with\n    | _ -> 1\n    | true -> 2\nprintln (f true)");
    REQUIRE(program.has_value());
    REQUIRE(program->warnings.size() == 1);
    CHECK(program::toLine(program->warnings.front())
          == "/w/t.endo:5:7: warning: this pattern is never reached (remove it)");
}

TEST_CASE("Program.mistakes_in_modules_name_their_file")
{
    CHECK(outcomeOf("import Bad\nprintln Bad.one").starts_with("rejected 0\n/w/Bad.endo:1:16: expected str"));
    CHECK(kindOf("import Missing\nprintln Missing.one") == program::RejectionKind::Mistake);
}

TEST_CASE("Program.conditions_of_other_files")
{
    auto const samples = std::to_array<std::pair<std::string, std::string>>({
        { "let f (b: Sizes.Below<3>): i64 = i64 b\nprintln (f (Sizes.Below 2))", "2\nexit 0" },
        { "let f (b: Sizes.Below<3>): i64 = i64 b\nprintln (f (Sizes.Below 3))", "'requires' does not hold" },
        { "open Sizes\nlet f (b: Below<3>): i64 = i64 b\nprintln (f (Below 3))", "'requires' does not hold" },
        { "let f (b: list<Sizes.Below<3>>): i64 = 1\nprintln (f [Sizes.Below 3])",
          "'requires' does not hold" },
        { R"(println (Sizes.nth (Sizes.Vec ["a"; "b"]) (Sizes.Below 1)))", "b\nexit 0" },
        { R"(println (Sizes.nth (Sizes.Vec ["a"; "b"]) (Sizes.Below 2)))", "'requires' does not hold" },
        { "let f (xs: Sizes.Vec<i64, 'n>) (ys: Sizes.Vec<i64, 'n>): i64 = 1\n"
          "println (f (Sizes.Vec [1]) (Sizes.Vec [1; 2]))",
          "'requires' does not hold" },
        { "println (Sizes.give (fun n -> n) 1)", "1\nexit 0" },
        { "println (Sizes.give (fun n -> n) 0)", "the condition of the type does not hold" },
        { "println (Sizes.safe (Some 0))", "'requires' does not hold" },
    });
    for (auto const& [line, expected]: samples)
    {
        auto const outcome = outcomeOf("import Sizes\n" + line);
        CAPTURE(line, outcome);
        CHECK(outcome.contains(expected));
    }
}

TEST_CASE("Program.modules_run")
{
    CHECK(outcomeOf("import Good\nprintln (Good.twice 1)") == "1\nexit 0");
    CHECK(outcomeOf("import Tools.Text\nprintln (Tools.Text.hello ())") == "Ada!\nexit 0");
}

TEST_CASE("Program.a_function_with_a_measure_runs")
{
    // `sort` goes through one in the library, which is compiled ahead of time.
    CHECK(outcomeOf("println (sort [3; 1; 2])") == "[1; 2; 3]\nexit 0");
    CHECK(outcomeOf("let rec gcd (a: i64) (b: i64): i64\n    decreases b\n  =\n"
                    "    if b == 0 then a else gcd b (a % b)\nprintln (gcd 48 18)")
          == "6\nexit 0");
}

TEST_CASE("Program.functions_of_the_library_run")
{
    CHECK(outcomeOf("println (map (fun x -> x + 1) [1; 2])") == "[2; 3]\nexit 0");
    // As a value, and with a result that is a number.
    CHECK(outcomeOf("println (map not [true; false])") == "[false; true]\nexit 0");
    CHECK(outcomeOf("let mode = FileMode.owner (FileMode.fromBits 448)\nprintln (mode + 1)") == "8\nexit 0");
    // Links Seq.endo, which uses Prelude.endo. Nothing calls it, as the front end does not lower `seq` yet.
    CHECK(outcomeOf("let two (xs: seq<i64>): list<i64> = Seq.take 2 xs\nprintln 1") == "1\nexit 0");
}

TEST_CASE("Program.the_library_is_only_used_if_needed")
{
    auto library = CountingLibrary {};
    REQUIRE(compiled("println 1", library).has_value());
    CHECK(library.names.empty());

    auto first = compiled("println (map not [true])\nprintln (filter not [true])", library);
    REQUIRE(first.has_value());
    CHECK(library.names == std::vector<std::string> { "library/Prelude" });

    // A session keeps it for the next program.
    auto second = compiled("println (not true)", library);
    REQUIRE(second.has_value());
    CHECK(first->library == second->library);
    auto host = TestHost {};
    auto session = runtime::Session::create({}, host);
    REQUIRE(session.has_value());
    auto const firstEnding = program::run(*session, *std::move(first));
    auto const secondEnding = program::run(*session, *std::move(second));
    CHECK(firstEnding == runtime::Ending { runtime::Completed {} });
    CHECK(secondEnding == runtime::Ending { runtime::Completed {} });
    CHECK(host.output == "[false]\n[]\nfalse\n");
}

TEST_CASE("Program.the_code_generator_knows_every_function_of_the_library")
{
    auto const trees = frontend::lowerLibrary(frontend::builtInLibrary());
    REQUIRE(trees.has_value());
    auto names = std::set<std::string, std::less<>> {};
    for (auto const& tree: *trees)
        for (auto const& binding:
             tree.bindings() | std::views::filter(std::not_fn(&typedtree::Binding::isPrivate)))
        {
            auto const name = frontend::libraryNameOf(tree.fileName(), binding.name);
            CAPTURE(name);
            names.insert(name);
            auto const* const builtin = codegen::findBuiltin(name);
            REQUIRE(builtin != nullptr);
            // `append` has faster code elsewhere.
            if (builtin->home != codegen::BuiltinHome::Library)
                continue;
            CHECK(builtin->module == codegen::libraryModuleOf(tree.fileName()));
            CHECK(builtin->import == binding.name);
        }
    for (auto const& builtin: codegen::builtins())
        CHECK((builtin.home != codegen::BuiltinHome::Library || names.contains(builtin.name)));
}

TEST_CASE("Program.the_library_in_endo_is_that_of_its_source")
{
    auto const memory = GENERATE(codegen::ValueMemory::Collected, codegen::ValueMemory::Counted);
    auto const isCounted = memory == codegen::ValueMemory::Counted;
    auto& library = isCounted ? program::EmbeddedLibrary::counted() : program::EmbeddedLibrary::instance();
    auto& compiler = isCounted ? program::LibraryCompiler::counted() : program::LibraryCompiler::instance();
    auto const embedded = program::embeddedModules(memory);
    if (runtime::precompilation() == runtime::Precompilation::CrossCompiled)
        SKIP("a cross-compiled build compiles the library when it needs it");
    REQUIRE(embedded.size() == frontend::builtInLibrary().files.size());
    for (auto const& each: embedded)
    {
        CAPTURE(each.name);
        auto const fresh = compiler.find(each.name);
        REQUIRE(fresh.has_value());
        auto const found = library.find(each.name);
        REQUIRE(found.has_value());
        CHECK(*found != *fresh);
        auto const& expected = (*fresh)->compiled();
        auto const& module = (*found)->compiled();
        CHECK(module.name == expected.name);
        CHECK(module.file == expected.file);
        CHECK(module.imports == expected.imports);
        CHECK(module.bytes == expected.bytes);
        CHECK(std::ranges::equal(module.marks, expected.marks, [](auto const& left, auto const& right) {
            return left.kind == right.kind && left.range == right.range;
        }));
        CHECK(expected.commands.empty());
        CHECK(expected.tables.empty());
        CHECK_FALSE(expected.session.has_value());
    }
    CHECK_FALSE(library.find("library/None").has_value());
}

TEST_CASE("Program.the_machine_code_of_the_library_in_endo_is_used")
{
    using enum isoline::api::ExecutionEngine;
    // The runtime module has such code under the same conditions.
    auto const isThere = runtime::sharedRuntime(Compiled).code == runtime::CodeOrigin::Embedded;
    if (!isThere)
        SKIP("this build or this machine has no such code");
    auto const memory = GENERATE(codegen::ValueMemory::Collected, codegen::ValueMemory::Counted);
    auto& library = memory == codegen::ValueMemory::Counted ? program::EmbeddedLibrary::counted()
                                                            : program::EmbeddedLibrary::instance();
    for (auto const& each: program::embeddedModules(memory))
    {
        CAPTURE(each.name);
        auto const module = library.find(each.name);
        REQUIRE(module.has_value());
        CHECK((*module)->origin(Compiled) == runtime::CodeOrigin::Embedded);
        CHECK((*module)->origin(Interpreter) == runtime::CodeOrigin::MadeNow);
        CHECK((*module)->loaded(Interpreter).has_value());
    }
}

TEST_CASE("Program.what_is_not_supported_is_no_mistake")
{
    // Once the front end lowers these, others take their place.
    CHECK(outcomeOf("type Port<'n: i64> = i64 where self > 'n\nlet p: option<Port<5>> = tryPort 1")
              .starts_with("rejected 1\n/w/t.endo:2:"));
    // Those that only the code generator refuses.
    CHECK(kindOf("let f (x: seq<(i64 where self > 0)>) = x\nprintln 1")
          == program::RejectionKind::NotSupported);
}

TEST_CASE("Program.what_counted_values_cannot_do_yet_runs_with_collected_ones")
{
    auto& counted = program::EmbeddedLibrary::counted();
    auto& collected = program::EmbeddedLibrary::instance();
    // Each kind of memory has its own prelude, so the bytes of the library tell which one it is.
    auto const usesOf = [](program::Program const& program, program::LibraryModules& library) {
        return std::ranges::all_of(program.library, [&](program::LibraryModule const& each) {
            return library.find(each->compiled().name) == each;
        });
    };
    // Once this can be counted, something else takes its place.
    auto fields = std::string {};
    auto values = std::string {};
    for (auto const index: std::views::iota(0, 17))
    {
        fields += std::format("{}f{}: i64", index == 0 ? "" : "; ", index);
        values += std::format("{}f{} = {}", index == 0 ? "" : "; ", index, index);
    }
    auto const missing = std::format("type Wide = {{ {} }}\nlet wide = {{ {} }}\n"
                                     "println (map (fun (x: i64) -> x + wide.f16) [1])",
                                     fields,
                                     values);
    auto const refused = compiled(missing, counted);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().kind == program::RejectionKind::NotSupported);
    auto const other = compiled(missing, { counted, collected });
    REQUIRE(other.has_value());
    REQUIRE_FALSE(other->library.empty());
    CHECK(usesOf(*other, collected));

    auto const usual = compiled("println (map (fun (x: i64) -> x) [1])", { counted, collected });
    REQUIRE(usual.has_value());
    REQUIRE_FALSE(usual->library.empty());
    CHECK(usesOf(*usual, counted));

    // A mistake is one with both.
    auto const mistaken = compiled("println nothing", { counted, collected });
    REQUIRE_FALSE(mistaken.has_value());
    CHECK(mistaken.error().kind == program::RejectionKind::Mistake);
}

TEST_CASE("Program.a_server_answers_on_several_threads_and_closes_each_connection")
{
    constexpr auto Clients = 8;
    constexpr auto Requests = 125;
    auto variables = core::platform::testing::TestProcessEnvironment {};
    auto directory = core::platform::testing::TestWorkingDirectory { "/w" };
    auto connections = std::make_shared<runtime::natives::NetConnections>();
    auto system = program::System {
        { .variables = variables,
          .directory = directory,
          .terminal = {},
          .standard = {},
          .endoProgram = "endo" },
        connections,
    };
    // A port that was free a moment ago.
    auto const port = http::LocalTcpListener {}.start().value();
    // `ends` counts what ends without an answer, as every third one does.
    auto program =
        compiled(std::format("let taken = Lock.make 0\n"
                             "let fill (): Buffer<u8> =\n"
                             "    let mut letters = Buffer.make 0 (u8 0)\n"
                             "    for i in 0 .. 69999 do Buffer.append (mut letters) (u8 (97 + i % 26))\n"
                             "    letters\n"
                             "let letters = fill ()\n"
                             "let next (server: Server): option<Connection> =\n"
                             "    let n = Lock.change taken (fun (n: mut i64) ->\n"
                             "        n <- n + 1\n"
                             "        n)\n"
                             "    if n > {} then None else Server.next server\n"
                             "let answer (client: own Connection): unit =\n"
                             "    match Connection.path client with\n"
                             "    | Ok \"/none\" -> ()\n"
                             "    | Ok \"/letters\" -> ignore (Connection.answerBytes client letters)\n"
                             "    | Ok path -> ignore (Connection.answer client path)\n"
                             "    | Error reason -> println reason\n"
                             "let serve (): result<unit, str> =\n"
                             "    let server = (Server.listen {})?\n"
                             "    println \"open\"\n"
                             "    Thread.serve 8 (fun () -> next server) answer\n"
                             "    Ok ()\n"
                             "println (serve ())\n",
                             Clients * Requests,
                             port));
    if (!program)
        for (auto const& diagnostic: program.error().diagnostics)
            UNSCOPED_INFO(program::toLine(diagnostic));
    REQUIRE(program.has_value());

    auto host = TestHost {};
    auto session = system.createSession(host);
    REQUIRE(session.has_value());
    auto wrong = std::atomic<int> { 0 };
    // More than go into the memory of the program at once.
    auto const letters =
        std::views::iota(0, 70'000)
        | std::views::transform([](int index) { return static_cast<char>('a' + (index % 26)); })
        | std::ranges::to<std::string>();
    auto clients = std::vector<std::future<void>> {};
    for (auto const client: std::views::iota(0, Clients))
        clients.push_back(std::async(std::launch::async, [&, client] {
            auto const get = [&](std::string const& path) {
                auto const response =
                    http::HttpClient {}.get(std::format("http://127.0.0.1:{}{}", port, path));
                return response ? std::optional { response->body } : std::nullopt;
            };
            for (auto const request: std::views::iota(0, Requests))
            {
                auto const paths = std::array { std::format("/{}/{}", client, request),
                                                std::string { "/letters" },
                                                std::string { "/none" } };
                auto const answers = std::array { std::optional { paths[0] },
                                                  std::optional { letters },
                                                  std::optional<std::string> {} };
                auto const kind = static_cast<std::size_t>(request % 3);
                auto const& path = paths.at(kind);
                auto body = get(path);
                // The first ones can come before the port is open. No request is counted for them.
                for (auto tries = 0; request == 0 && !body && tries < 500; ++tries)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds { 20 });
                    body = get(path);
                }
                if (body != answers.at(kind))
                    ++wrong;
            }
        }));
    auto const ending = program::run(*session, *std::move(program), [&](runtime::Host& threadHost) {
        return system.createThreadSession(threadHost);
    });
    for (auto& client: clients)
        client.get();
    REQUIRE(ending.has_value());
    CHECK(host.output == "open\nOk ()\n");
    CHECK(wrong == 0);
    CHECK(connections->count() == 0);
}
