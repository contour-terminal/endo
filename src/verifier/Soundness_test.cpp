// SPDX-License-Identifier: Apache-2.0
// Programs that nobody has thought of are proven, and then run with all of their checks: one of which it was
// proven that it cannot fail must not fail, and without the proven checks a program must do the same. This
// does not depend on how questions are written down for a solver, so it can find mistakes for which no other
// test has a row.
#include <core/Environment.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <format>
#include <optional>
#include <ostream>
#include <random>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Compiler.hpp>
#include <frontend/check/TestLowering.hpp>
#include <program/EmbeddedLibrary.hpp>
#include <program/Program.hpp>
#include <runtime/Host.hpp>
#include <runtime/Session.hpp>
#include <verifier/Proofs.hpp>
#include <verifier/TestSolver.hpp>

using namespace endo;

namespace
{

/// Writes random programs that end. Their checks often fail, and often do not.
class ProgramWriter
{
  public:
    explicit ProgramWriter(std::uint32_t seed): _random { seed } {}

    /// @return A function `f` with the parameters `a: i64`, `b: i64`, `s: u8` and `xs: list<i64>`.
    [[nodiscard]] std::string function()
    {
        _numbers = { "a", "b", "i64 s" };
        _variables.clear();
        _lists = { "xs" };
        _listVariables.clear();
        auto text = std::string { "let g (n: i64): i64\n" };
        auto const condition = pick({ "n > 0", "n >= -1 && n < 100", "n != 7" });
        auto const promise = pick({ "result >= n", "result != n", "result > 0", "result == n + 1" });
        auto const body = pick({ "if n > 0 then n else 1", "n", "if n < 100 then n + 1 else n", "max n 2" });
        text += std::format("    requires {}\n    ensures {}\n  = {}\n\n", condition, promise, body);
        // `check` stands in front of the types, so their conditions can call it with any value.
        text += std::format("let check (p: P): bool = {}\n\n",
                            pick({ "100 / p != 7", "p > 0 && 100 / p != 7", "p != 3", "p - 1 < 50" }));
        text += std::format(
            "type P = i64 where {}\n\n",
            pick({ "self > 0", "check self && self != 0", "self != 0 && check self", "self >= -1" }));
        text += std::format("type R = {{ d: i64 where {}; e: i64 }} where {}\n\n",
                            pick({ "self > 0", "self != 0", "self >= 0" }),
                            pick({ "self.d != self.e", "self.e <= self.d", "self.e > 0" }));
        text += std::format("type S =\n    | A of (i64 where {})\n    | B of i64\n\n",
                            pick({ "self > 0", "self != 1" }));
        text += std::format("let useP (p: P): i64 = {}\n\n", pick({ "100 / p", "p", "100 % p", "p - 1" }));
        text += std::format("let useR (r: R): i64 = {}\n\n",
                            pick({ "100 / r.d", "100 / r.e", "100 / (r.d - r.e)", "r.d" }));
        text += std::format("let useS (s: S): i64 =\n    match s with\n    | A n -> {}\n    | B n -> {}\n\n",
                            pick({ "100 / n", "n" }),
                            pick({ "100 / n", "n", "0" }));
        text += std::format("let useAll (ys: list<({})>): i64 =\n    {}\n\n",
                            elementType(),
                            pick({ "if ys != [] then 100 / ys[0] else 0",
                                   "if length ys > 1 then 100 / ys[1] else 0",
                                   "100 / ys[0]",
                                   "match ys with\n    | y :: _ -> 100 / y\n    | [] -> 0",
                                   "match ys with\n    | _ :: y :: _ -> 100 / y\n    | _ -> 0",
                                   "match ys with\n    | [x; y] -> 100 / y - x\n    | _ -> 0",
                                   "let mut n = 0\n    for y in ys do n <- 100 / y\n    n" }));
        text += std::format("let useRows (rows: list<list<({})>>): i64 =\n    {}\n\n",
                            elementType(),
                            pick({ "let mut n = 0\n    for row in rows do n <- useAll row\n    n",
                                   "if rows != [] then useAll rows[0] else 0",
                                   "match rows with\n    | _ :: (y :: _) :: _ -> 100 / y\n    | _ -> 0" }));
        text += std::format("let useLess (n: i64) (ys: list<(i64 where self {} n)>): i64 =\n    {}\n\n",
                            pick({ ">", ">=", "!=" }),
                            pick({ "if ys != [] && n >= 0 then 100 / ys[0] else 0",
                                   "if ys != [] then 100 / (ys[0] - n) else 0",
                                   "if n == 0 then useAll ys else 0" }));
        text += std::format(
            "let makeAll (n: i64) (ys: list<i64>): list<({})> =\n    {}\n\n",
            elementType(),
            pick({ "[n]",
                   "[1; n]",
                   "if n > 0 then [n; 2] else []",
                   "if forall (_ > 0) ys then ys else [3]",
                   "match ys with\n    | _ :: rest when forall (_ != 0) rest -> rest\n    | _ -> [n]" }));
        text += std::format("type L = {{ zs: list<({})>; n: i64 }}\n\n", elementType());
        text += std::format("let useL (l: L): i64 = {}\n\n",
                            pick({ "useAll l.zs", "if l.zs != [] then 100 / l.zs[0] else l.n" }));
        text += listFunction();
        text += "let f (a: i64) (b: i64) (s: u8) (xs: list<i64>): i64 =\n";
        text += statements(1, 2 + below(3), 2);
        text += std::format("    {}\n", number(2));
        return text;
    }

    /// @return A call of it.
    [[nodiscard]] std::string call()
    {
        constexpr auto Values = std::to_array<std::string_view>({ "0",
                                                                  "1",
                                                                  "(-1)",
                                                                  "2",
                                                                  "3",
                                                                  "7",
                                                                  "99",
                                                                  "100",
                                                                  "(-100)",
                                                                  "9223372036854775807",
                                                                  "(-9223372036854775807 - 1)" });
        constexpr auto Lists = std::to_array<std::string_view>(
            { "[]", "[0]", "[1; 2; 3]", "[-1; 0]", "[9223372036854775807; 5; 5; 5]" });
        constexpr auto Bytes = std::to_array<std::string_view>({ "0", "1", "5", "255" });
        // What fails in one of them hides what would fail in the other one.
        if (below(2) == 0)
            return std::format("println (h {} {} {})\n",
                               pick({ "0", "1", "2", "(-1)", "5" }),
                               pick({ "0", "1", "2", "(-1)", "5" }),
                               pick({ "[]", "[2]", "[1; 2; 3]", "[5; 1]", "[-1; 4]", "[3; 0]" }));
        return std::format("println (f {} {} {} {})\n",
                           Values[below(Values.size())],
                           Values[below(Values.size())],
                           Bytes[below(Bytes.size())],
                           Lists[below(Lists.size())]);
    }

  private:
    [[nodiscard]] std::size_t below(std::size_t count)
    {
        return std::uniform_int_distribution<std::size_t> { 0, count - 1 }(_random);
    }

    [[nodiscard]] std::string pick(std::vector<std::string> const& texts)
    {
        return texts[below(texts.size())];
    }

    [[nodiscard]] std::string number(int depth)
    {
        if (depth == 0 || below(4) == 0)
            return below(3) == 0 ? pick({ "0", "1", "2", "10", "-1", "9223372036854775807" })
                                 : pick(_numbers);
        auto const part = [&] {
            return std::format("({})", number(depth - 1));
        };
        switch (below(20))
        {
            case 0:
            case 1: return std::format("{} + {}", part(), part());
            case 2:
            case 3: return std::format("{} - {}", part(), part());
            case 4: return std::format("{} * {}", part(), part());
            case 5: return std::format("{} / {}", part(), part());
            case 6: return std::format("{} % {}", part(), part());
            case 7: return std::format("({})[{}]", list(depth - 1), number(depth - 1));
            case 8: return std::format("{} {} {}", pick({ "min", "max" }), part(), part());
            case 9: return std::format("g {}", part());
            case 10: return std::format("useP (P {})", part());
            case 11: return std::format("useR {{ d = {}; e = {} }}", part(), part());
            case 12: return std::format("useR {{ {{ d = 5; e = 4 }} with e = {} }}", part());
            case 13: return std::format("useS ({} {})", pick({ "A", "B" }), part());
            case 14:
            case 15: return std::format("useAll ({})", list(depth - 1));
            case 16: return std::format("useRows [{}; {}]", list(depth - 1), list(depth - 1));
            case 17: return std::format("useLess {} ({})", part(), list(depth - 1));
            case 18: return std::format("useL {{ zs = {}; n = 1 }}", list(depth - 1));
            default: return std::format("if {} then {} else {}", truth(depth - 1), part(), part());
        }
    }

    /// @return The type of an element that has a condition.
    [[nodiscard]] std::string elementType()
    {
        return "i64 where " + pick({ "self > 0", "self != 0", "self >= 0", "self > 1", "100 / self < 60" });
    }

    [[nodiscard]] std::string list(int depth)
    {
        if (depth <= 0 || below(3) == 0)
            return pick(_lists);
        auto const part = [&] {
            return std::format("({})", number(depth - 1));
        };
        auto const rest = [&] {
            return std::format("({})", list(depth - 1));
        };
        switch (below(6))
        {
            case 0: return std::format("[{}]", number(depth - 1));
            case 1: return std::format("[{}; {}]", number(depth - 1), number(depth - 1));
            case 2: return std::format("{} :: {}", part(), rest());
            case 3: return std::format("{} @ {}", rest(), rest());
            case 4: return std::format("makeAll {} {}", part(), rest());
            default: return std::format("if {} then {} else {}", truth(depth - 1), rest(), rest());
        }
    }

    /// @return A function `h` that makes lists of others that fulfil a condition. Each of them is checked at
    /// a
    ///         place of its own, so one of which nothing is known leaves no other one open.
    [[nodiscard]] std::string listFunction()
    {
        auto const type = below(4) == 0 ? elementType() : std::string { "i64 where self > 0" };
        auto text = std::format("let h (n: i64) (m: i64) (ys: list<({})>): i64 =\n", type);
        auto lists = std::vector<std::string> { "ys" };
        for (auto const number: std::views::iota(0, 6))
        {
            auto const one = pick(lists);
            auto const other = pick(lists);
            auto const made =
                pick({ std::format("n :: {}", one),
                       std::format("5 :: {}", one),
                       std::format("{} @ {}", one, other),
                       std::format("{} @ [m]", one),
                       std::format("[2; n] @ {}", one),
                       std::format("if n > 0 then n :: {} else {}", one, other),
                       std::format("if n > m then [n; 3] else {}", one),
                       std::format("if {0} != [] then [{0}[0]] else []", one),
                       std::format("if forall (_ > m) {0} && m >= 0 then {0} else []", one),
                       std::format("if {0} != [] then m / {0}[0] :: {1} else [1]", one, other) });
            auto const name = std::format("z{}", number);
            text += std::format("    let {}: list<({})> = {}\n", name, type, made);
            lists.push_back(name);
            if (below(3) == 0)
                text += std::format(
                    "    for e in {} do assert e {}\n", name, pick({ "> 0", "!= 0", "> 1", "< 5" }));
            if (below(3) == 0)
                text += std::format("    assert forall (fun z -> z {}) {}\n",
                                    pick({ "> 0", "> m", "!= n", ">= 0" }),
                                    pick(lists));
        }
        return text + "    100\n\n";
    }

    /// @return Whether all elements of a list fulfil a condition. A function cannot name a variable.
    [[nodiscard]] std::string truthOfAll(int depth)
    {
        return std::format("({}(forall (fun z -> z {} {}) ({})))",
                           pick({ "", "not " }),
                           pick({ ">", ">=", "!=", "<" }),
                           pick({ "0", "1", "a", "b" }),
                           list(depth));
    }

    [[nodiscard]] std::string truth(int depth)
    {
        if (depth <= 0 || below(3) != 0)
            return std::format("({}) {} ({})",
                               number(std::max(depth - 1, 0)),
                               pick({ "<", "<=", ">", ">=", "==", "!=" }),
                               number(std::max(depth - 1, 0)));
        switch (below(6))
        {
            case 4:
            case 5: return truthOfAll(depth - 1);
            case 0: return std::format("({} && {})", truth(depth - 1), truth(depth - 1));
            case 1: return std::format("({} || {})", truth(depth - 1), truth(depth - 1));
            case 2: return std::format("not ({})", truth(depth - 1));
            default: return std::format("({}) != []", list(depth - 1));
        }
    }

    [[nodiscard]] static std::string indent(int level)
    {
        return std::string(static_cast<std::size_t>(level) * 4, ' ');
    }

    [[nodiscard]] std::string statements(int level, std::size_t count, int depth)
    {
        auto const numbers = _numbers.size();
        auto const variables = _variables.size();
        auto const lists = _lists.size();
        auto const listVariables = _listVariables.size();
        auto text = std::string {};
        for ([[maybe_unused]] auto const number: std::views::iota(std::size_t { 0 }, count))
            text += statement(level, depth);
        // Outside of the block, nobody sees its names.
        _numbers.resize(numbers);
        _variables.resize(variables);
        _lists.resize(lists);
        _listVariables.resize(listVariables);
        if (level > 1 || text.empty())
            text += indent(level) + "()\n";
        return text;
    }

    [[nodiscard]] std::string statement(int level, int depth)
    {
        auto const start = indent(level);
        if (below(5) == 0)
            return listStatement(start);
        auto const choice = below(depth > 0 ? 10 : 6);
        if (choice < 2 || (_variables.empty() && choice == 2))
        {
            auto const name = std::format("v{}", _count++);
            auto text = std::format("{}let mut {}: i64 = {}\n", start, name, number(2));
            _numbers.push_back(name);
            _variables.push_back(name);
            return text;
        }
        switch (choice)
        {
            case 2:
            case 3:
                return _variables.empty() ? std::format("{}assert {}\n", start, truth(1))
                                          : std::format("{}{} <- {}\n", start, pick(_variables), number(2));
            case 4: return std::format("{}assert {}\n", start, below(2) == 0 ? truth(2) : provenTruth());
            case 5: return std::format("{}ignore ({})\n", start, number(2));
            case 6:
            case 7:
                return std::format(
                    "{}if {} then\n{}", start, truth(2), statements(level + 1, 1 + below(2), depth - 1));
            case 8: return whileLoop(level, depth);
            default: return forLoop(level, depth);
        }
    }

    /// @return A condition that is always proven, while what it computes can fail. Numbers that are computed
    /// in a
    ///         contract are no `i64`, so the calls only get names.
    [[nodiscard]] std::string provenTruth()
    {
        auto const call =
            pick({ "g {}", "useP (P {})", "useR {{ d = {}; e = 1 }}", "useS (A {})", "useAll [{}]" });
        auto const number = std::format("({})", pick(_numbers));
        return std::format("(a == {} || true)", std::vformat(call, std::make_format_args(number)));
    }

    /// @return The definition of a list, or an assignment to one.
    [[nodiscard]] std::string listStatement(std::string const& start)
    {
        if (!_listVariables.empty() && below(2) == 0)
            return std::format("{}{} <- {}\n", start, pick(_listVariables), list(2));
        auto const name = std::format("l{}", _count++);
        auto const type = below(3) == 0 ? std::string { "i64" } : std::format("({})", elementType());
        auto const isMutable = below(2) == 0;
        auto text =
            std::format("{}let {}{}: list<{}> = {}\n", start, isMutable ? "mut " : "", name, type, list(2));
        _lists.push_back(name);
        if (isMutable)
            _listVariables.push_back(name);
        return text;
    }

    [[nodiscard]] std::string whileLoop(int level, int depth)
    {
        auto const start = indent(level);
        auto const name = std::format("k{}", _count++);
        auto text =
            std::format("{0}let mut {1}: i64 = 0\n{0}while {1} < {2} do\n", start, name, 1 + below(4));
        // The body can read it, but not change it, so that the loop ends.
        _numbers.push_back(name);
        if (below(2) == 0)
            text += std::format("{}    invariant {}\n", start, truth(1));
        text += std::format("{0}    decreases 5 - {1}\n{0}    {1} <- {1} + 1\n", start, name);
        if (below(3) == 0)
            text += std::format("{}    if {} then {}\n", start, truth(1), pick({ "break", "continue" }));
        text += statements(level + 1, 1 + below(2), depth - 1);
        return text;
    }

    [[nodiscard]] std::string forLoop(int level, int depth)
    {
        auto const start = indent(level);
        auto const name = std::format("e{}", _count++);
        auto const source =
            pick({ list(1), list(1), "0 .. 3", "0 .. length xs - 1", "3 .. -1 .. 0", "1 .. length xs" });
        auto text = std::format("{}for {} in {} do\n", start, name, source);
        auto const known = _numbers.size();
        auto const isAboutElement = below(2) == 0;
        if (isAboutElement)
            _numbers.push_back(name);
        if (below(2) == 0)
            text += std::format("{}    invariant {}\n", start, truth(1));
        if (!isAboutElement)
            _numbers.push_back(name);
        if (below(4) == 0)
            text += std::format("{}    if {} then {}\n", start, truth(1), pick({ "break", "continue" }));
        text += statements(level + 1, 1 + below(2), depth - 1);
        _numbers.resize(known);
        return text;
    }

    std::mt19937 _random;
    std::vector<std::string> _numbers;       ///< What can be read.
    std::vector<std::string> _variables;     ///< What can be assigned to.
    std::vector<std::string> _lists;         ///< The lists that can be read.
    std::vector<std::string> _listVariables; ///< Those that can be assigned to.
    int _count = 0;                          ///< For names that are different.
};

/// Keeps what the programs print.
class KeepingHost final: public runtime::Host
{
  public:
    platform::WriteResult write(runtime::Stream /*stream*/, std::string_view text) noexcept override
    {
        _output += text;
        return platform::WriteResult::Complete;
    }

    /// @return All that was printed.
    [[nodiscard]] std::string const& output() const noexcept { return _output; }

    platform::WriteResult flush() noexcept override { return platform::WriteResult::Complete; }

    [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override { return runtime::CtrlC::NotPressed; }

  private:
    std::string _output;
};

/// What a program did.
struct Outcome
{
    runtime::Ending ending; ///< How it ended.
    std::string output;     ///< What it printed.
    bool operator==(Outcome const&) const = default;

    /// Writes @p outcome into the message of a failed check.
    friend std::ostream& operator<<(std::ostream& out, Outcome const& outcome)
    {
        auto const [code, message] = program::exitOf(outcome.ending, "t.endo");
        return out << std::format("exit {} [{}] after [{}]", code, message, outcome.output);
    }
};

/// Runs a program.
/// @param tree The program.
/// @param proofs What is proven: those checks are left out.
[[nodiscard]] Outcome outcomeOf(typedtree::Tree const& tree, typedtree::ProofTable const& proofs)
{
    auto module = codegen::compile(tree, proofs);
    REQUIRE(module.has_value());
    auto modules = std::vector<codegen::CompiledModule> {};
    modules.push_back(*std::move(module));
    auto program = program::link(std::move(modules), program::EmbeddedLibrary::instance());
    REQUIRE(program.has_value());
    auto host = KeepingHost {};
    auto session = runtime::Session::create({}, host);
    REQUIRE(session.has_value());
    auto ending = program::run(*session, *std::move(program));
    REQUIRE(ending.has_value());
    return { .ending = *std::move(ending), .output = host.output() };
}

/// @return Whether the marks of a tree are the first ones of another tree, so that its proofs hold there too.
[[nodiscard]] bool startsWithMarksOf(typedtree::Tree const& whole, typedtree::Tree const& part)
{
    auto const count = std::ranges::size(part.marks());
    return count <= std::ranges::size(whole.marks())
           && std::ranges::equal(whole.marks() | std::views::take(count),
                                 part.marks(),
                                 [](typedtree::Mark const& one, typedtree::Mark const& other) {
                                     return one.kind == other.kind && one.range == other.range;
                                 });
}

/// @return A number from the environment, so that somebody can try other programs, and more of them.
[[nodiscard]] std::uint32_t numberFrom(std::string_view variable, std::uint32_t otherwise)
{
    auto const text = core::LiveEnvironment {}.get(variable).value_or("");
    auto number = std::uint32_t { 0 };
    auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
    return text.empty() || error != std::errc {} || end != text.data() + text.size() ? otherwise : number;
}

using Place = std::pair<typedtree::MarkKind, typedtree::SourceRange>;

} // namespace

TEST_CASE("verifier.what_is_proven_does_not_fail")
{
    auto& solver = verifier::testing::theSolver();

    constexpr auto CallsEach = 4;
    auto programs = 0;
    auto proven = std::size_t { 0 };
    auto failures = 0;
    auto const first = numberFrom("ENDO_SOUNDNESS_FIRST", 1);
    for (auto const seed: std::views::iota(first, first + numberFrom("ENDO_SOUNDNESS_PROGRAMS", 20)))
    {
        auto writer = ProgramWriter { seed };
        auto const function = writer.function();
        CAPTURE(seed, function);
        auto const lowered = frontend::testing::lowered(function);
        INFO(frontend::testing::textOf(lowered));
        REQUIRE(lowered.tree.has_value());
        auto const proofs = verifier::prove(*lowered.tree, {}, solver);
        REQUIRE(proofs.has_value());

        // A place can have several marks of a kind, as both loops have that share a line.
        auto open = std::set<Place> {};
        auto closed = std::set<Place> {};
        auto const table = verifier::tableOf(*lowered.tree, *proofs);
        for (auto const& [index, mark]: std::views::enumerate(lowered.tree->marks()))
        {
            auto const state = table.find(typedtree::MarkId { static_cast<std::uint32_t>(index) });
            auto const isProven = state != table.end() && state->second == typedtree::MarkState::Proven;
            (isProven ? closed : open).emplace(mark.kind, mark.range);
        }
        proven += closed.size();
        ++programs;

        for ([[maybe_unused]] auto const number: std::views::iota(0, CallsEach))
        {
            auto const call = writer.call();
            CAPTURE(call);
            auto const program = frontend::testing::lowered(function + call);
            REQUIRE(program.tree.has_value());
            auto const checked = outcomeOf(*program.tree, {});
            // A wrong proof would show here even if the check that is left out has no mark of its own: an
            // overflow without its check goes on with a wrong number.
            REQUIRE(startsWithMarksOf(*program.tree, *lowered.tree));
            CHECK(outcomeOf(*program.tree, table) == checked);
            auto const* const failure = std::get_if<runtime::Failure>(&checked.ending);
            if (failure == nullptr)
                continue;
            ++failures;
            auto const place = Place { failure->kind, failure->range };
            CAPTURE(typedtree::toString(failure->kind), failure->range.line, failure->range.column);
            CHECK((!closed.contains(place) || open.contains(place)));
        }
    }
    // Otherwise it would say nothing.
    CAPTURE(programs, proven, failures);
    CHECK(std::cmp_greater(proven, programs));
    CHECK(failures > programs / 2);
}

TEST_CASE("verifier.a_wrong_proof_shows_without_its_check")
{
    // Otherwise the test above could compare two programs that have all of their checks.
    auto const program = frontend::testing::lowered("let more (n: i64): i64 = n + 1\n"
                                                    "println (more 9223372036854775807)\n");
    REQUIRE(program.tree.has_value());
    auto wrong = typedtree::ProofTable {};
    for (auto const index: std::views::iota(std::size_t { 0 }, program.tree->marks().size()))
        wrong.emplace(typedtree::MarkId { static_cast<std::uint32_t>(index) }, typedtree::MarkState::Proven);
    auto const checked = outcomeOf(*program.tree, {});
    CHECK(std::holds_alternative<runtime::Failure>(checked.ending));
    CHECK((outcomeOf(*program.tree, wrong) != checked));
}

TEST_CASE("verifier.what_a_proven_condition_computes_can_still_fail")
{
    // Each `assert` is proven, since the program only gets to it if what it computes has not failed.
    auto const [function, call] = GENERATE(Catch::Generators::values<std::pair<std::string, std::string>>({
        // A check in the condition itself.
        { "type R = { d: i64 where self > 0; e: i64 }\n"
          "let useR (r: R): i64 = 100 / r.d\n"
          "let f (n: i64): i64 =\n"
          "    assert useR { d = 0; e = n } != n\n"
          "    n\n",
          "println (f 5)\n" },
        // One in a function that it calls.
        { "let positive (n: i64): i64\n"
          "    ensures result > 0\n"
          "  = n\n"
          "let f (n: i64): i64 =\n"
          "    assert positive n > 0\n"
          "    n\n",
          "println (f (-5))\n" },
        // One in a function that it gives to another one.
        { "let f (xs: list<i64>): i64 =\n"
          "    assert forall (fun x -> 10 / x <= 10) xs || true\n"
          "    1\n",
          "println (f [0])\n" },
    }));
    CAPTURE(function);
    auto const lowered = frontend::testing::lowered(function);
    REQUIRE(lowered.tree.has_value());
    auto const proofs = verifier::prove(*lowered.tree, {}, verifier::testing::theSolver());
    REQUIRE(proofs.has_value());
    auto const table = verifier::tableOf(*lowered.tree, *proofs);
    auto const program = frontend::testing::lowered(function + call);
    REQUIRE(program.tree.has_value());
    REQUIRE(startsWithMarksOf(*program.tree, *lowered.tree));
    auto const checked = outcomeOf(*program.tree, {});
    CHECK(std::holds_alternative<runtime::Failure>(checked.ending));
    CHECK(outcomeOf(*program.tree, table) == checked);
}
