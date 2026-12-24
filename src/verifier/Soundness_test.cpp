// SPDX-License-Identifier: Apache-2.0
// Programs that nobody has thought of are proven, and then run with all of their checks: one of which it was
// proven that it cannot fail must not fail. This does not depend on how questions are written down for a
// solver, so it can find mistakes for which no other test has a row.
#include <core/Environment.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <format>
#include <optional>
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

#include <frontend/check/Modules.hpp>
#include <frontend/check/TestLowering.hpp>
#include <platform/CaptureOutput.hpp>
#include <program/EmbeddedLibrary.hpp>
#include <program/Program.hpp>
#include <runtime/Host.hpp>
#include <runtime/Session.hpp>
#include <verifier/Proofs.hpp>
#include <verifier/Z3Solver.hpp>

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
        return std::format("ignore (f {} {} {} {})\n",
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
        switch (below(15))
        {
            case 0:
            case 1: return std::format("{} + {}", part(), part());
            case 2:
            case 3: return std::format("{} - {}", part(), part());
            case 4: return std::format("{} * {}", part(), part());
            case 5: return std::format("{} / {}", part(), part());
            case 6: return std::format("{} % {}", part(), part());
            case 7: return std::format("xs[{}]", number(depth - 1));
            case 8: return std::format("{} {} {}", pick({ "min", "max" }), part(), part());
            case 9: return std::format("g {}", part());
            case 10: return std::format("useP (P {})", part());
            case 11: return std::format("useR {{ d = {}; e = {} }}", part(), part());
            case 12: return std::format("useR {{ {{ d = 5; e = 4 }} with e = {} }}", part());
            case 13: return std::format("useS ({} {})", pick({ "A", "B" }), part());
            default: return std::format("if {} then {} else {}", truth(depth - 1), part(), part());
        }
    }

    [[nodiscard]] std::string truth(int depth)
    {
        if (depth <= 0 || below(3) != 0)
            return std::format("({}) {} ({})",
                               number(std::max(depth - 1, 0)),
                               pick({ "<", "<=", ">", ">=", "==", "!=" }),
                               number(std::max(depth - 1, 0)));
        switch (below(4))
        {
            case 0: return std::format("({} && {})", truth(depth - 1), truth(depth - 1));
            case 1: return std::format("({} || {})", truth(depth - 1), truth(depth - 1));
            case 2: return std::format("not ({})", truth(depth - 1));
            default: return "xs != []";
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
        auto text = std::string {};
        for ([[maybe_unused]] auto const number: std::views::iota(std::size_t { 0 }, count))
            text += statement(level, depth);
        // Outside of the block, nobody sees its names.
        _numbers.resize(numbers);
        _variables.resize(variables);
        if (level > 1 || text.empty())
            text += indent(level) + "()\n";
        return text;
    }

    [[nodiscard]] std::string statement(int level, int depth)
    {
        auto const start = indent(level);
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
            case 4: return std::format("{}assert {}\n", start, truth(2));
            case 5: return std::format("{}ignore ({})\n", start, number(2));
            case 6:
            case 7:
                return std::format(
                    "{}if {} then\n{}", start, truth(2), statements(level + 1, 1 + below(2), depth - 1));
            case 8: return whileLoop(level, depth);
            default: return forLoop(level, depth);
        }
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
        auto const source = pick({ "xs", "0 .. 3", "0 .. length xs - 1", "3 .. -1 .. 0", "1 .. length xs" });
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
    std::vector<std::string> _numbers;   ///< What can be read.
    std::vector<std::string> _variables; ///< What can be assigned to.
    int _count = 0;                      ///< For names that are different.
};

/// Nobody looks at what the programs print.
class SilentHost final: public runtime::Host
{
  public:
    platform::WriteResult write(runtime::Stream /*stream*/, std::string_view /*text*/) noexcept override
    {
        return platform::WriteResult::Complete;
    }

    platform::WriteResult flush() noexcept override { return platform::WriteResult::Complete; }

    [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override { return runtime::CtrlC::NotPressed; }
};

/// @return How a program ends that has all of its checks.
[[nodiscard]] runtime::Ending endingOf(std::string const& source)
{
    auto const files = core::platform::testing::InMemoryFileSystem {};
    auto modules = frontend::FileModuleSource { files, {} };
    auto program = program::compile(
        "/t.endo", source, modules, program::EmbeddedLibrary::instance(), frontend::EffectChecks::Off);
    REQUIRE(program.has_value());
    auto host = SilentHost {};
    auto session = runtime::Session::create({}, host);
    REQUIRE(session.has_value());
    auto ending = program::run(*session, *std::move(program));
    REQUIRE(ending.has_value());
    return *std::move(ending);
}

std::optional<std::string> runProgram(std::string const& program, std::span<std::string const> arguments)
{
    auto output = platform::captureOutput(program, arguments, core::LiveEnvironment {});
    return output ? std::optional { std::move(output->standardOutput) } : std::nullopt;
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
    auto const folder = core::testing::ScopedTempDir { "endo_soundness" };
    auto const solver = verifier::Z3Solver::open(
        ENDO_TEST_Z3, runProgram, core::platform::NativeFileSystem::instance(), folder.path());
    if (!solver)
        SKIP("ENDO_TEST_Z3 names no Z3");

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
        auto const proofs = verifier::prove(*lowered.tree, {}, **solver);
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
            auto const ending = endingOf(function + call);
            auto const* const failure = std::get_if<runtime::Failure>(&ending);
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
