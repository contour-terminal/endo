// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/Library.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/TestLowering.hpp>
#include <frontend/check/TreeUses.hpp>

/// The typed trees of the built-in functions that are written in Endo.
using namespace endo;
using namespace endo::frontend;
using namespace endo::frontend::testing;
using Catch::Matchers::Equals;

namespace
{

/// A place where a function of a tree uses a top-level function, by calling it or as a value.
struct FunctionUse
{
    typedtree::BindingId function {}; ///< The function that is used.
    bool isTailCall = false;          ///< Whether the engine makes a jump of it, which needs no stack.
    typedtree::SourceRange range;     ///< Where it stands.
};

/// @return All uses of top-level functions in the body of a function.
[[nodiscard]] std::vector<FunctionUse> usesIn(typedtree::Tree const& tree,
                                              typedtree::Function const& function)
{
    struct Pending
    {
        typedtree::ExprId expr {};
        bool isInLambda = false; ///< Then a tail call only leaves the lambda, and not the function.
    };

    auto uses = std::vector<FunctionUse> {};
    auto const add = [&](typedtree::Target const& target, bool isTailCall, typedtree::SourceRange range) {
        if (auto const* const own = std::get_if<typedtree::TopLevelRef>(&target))
            uses.push_back({ .function = own->binding, .isTailCall = isTailCall, .range = range });
    };
    auto pending = std::vector { Pending { .expr = function.body } };
    while (!pending.empty())
    {
        auto const [id, isInLambda] = pending.back();
        pending.pop_back();
        auto const& expr = tree.expr(id);
        if (auto const* const call = std::get_if<typedtree::CallDirectExpr>(&expr.kind))
            add(call->target, call->position == typedtree::CallPosition::Tail && !isInLambda, expr.range);
        else if (auto const* const partial = std::get_if<typedtree::PartialExpr>(&expr.kind))
            add(partial->target, false, expr.range);
        else if (auto const* const value = std::get_if<typedtree::TopLevelExpr>(&expr.kind))
            add(value->target, false, expr.range);
        // A local function that calls itself is not looked at, so there must be none.
        CHECK_FALSE(std::holds_alternative<typedtree::LetRecExpr>(expr.kind));

        auto const isInside = isInLambda || std::holds_alternative<typedtree::LambdaExpr>(expr.kind);
        for (auto const child: expr.children)
            pending.push_back({ .expr = child, .isInLambda = isInside });
        for (auto const& arm: typedtree::armsOf(expr))
        {
            pending.push_back({ .expr = arm.body, .isInLambda = isInside });
            if (arm.guard)
                pending.push_back({ .expr = *arm.guard, .isInLambda = isInside });
        }
    }
    return uses;
}

/// @return The recursive calls of a tree that need stack for each round, one in each line, such as
///         `length calls length in line 47`.
[[nodiscard]] std::string deepCallsIn(typedtree::Tree const& tree)
{
    auto const bindings = tree.bindings();
    auto uses = std::vector<std::vector<FunctionUse>> {};
    for (auto const& binding: bindings)
        uses.push_back(usesIn(tree, std::get<typedtree::Function>(binding.definition)));

    auto const reaches = [&](typedtree::BindingId from, typedtree::BindingId target) {
        auto seen = std::set<typedtree::BindingId> { from };
        auto pending = std::vector { from };
        while (!pending.empty())
        {
            auto const function = pending.back();
            pending.pop_back();
            if (function == target)
                return true;
            for (auto const& use: uses[std::to_underlying(function)])
                if (seen.insert(use.function).second)
                    pending.push_back(use.function);
        }
        return false;
    };

    auto text = std::string {};
    for (auto const index: std::views::iota(std::size_t { 0 }, bindings.size()))
        for (auto const& use: uses[index])
            if (!use.isTailCall && reaches(use.function, static_cast<typedtree::BindingId>(index)))
                text += std::format("{} calls {} in line {}\n",
                                    bindings[index].name,
                                    tree.binding(use.function).name,
                                    use.range.line);
    return text;
}

/// @return deepCallsIn() for the tree of a source.
[[nodiscard]] std::string deepCallsOf(std::string_view source)
{
    auto const result = lowered(source);
    REQUIRE(result.tree);
    return deepCallsIn(*result.tree);
}

} // namespace

TEST_CASE("Lowering: recursion that needs stack is found")
{
    struct Row
    {
        std::string_view source;
        std::string_view expected;
    };

    static constexpr auto Rows = std::to_array<Row>({
        { .source = "let rec f (n: i64): i64 = if n < 1 then 0 else f (n - 1)", .expected = "" },
        { .source = "let rec f (n: i64): i64 = if n < 1 then 0 else 1 + f (n - 1)",
          .expected = "f calls f in line 1\n" },
        // Of two functions that call each other, one call in the middle is enough.
        { .source = "let rec f (n: i64): i64 = if n < 1 then 0 else g (n - 1)\n"
                    "and g (n: i64): i64 = 1 + f n",
          .expected = "g calls f in line 2\n" },
        // Whatever is called with the function runs it in the middle.
        { .source = "let rec f (n: i64): i64 = if n < 1 then 0 else length (map f [n - 1])",
          .expected = "f calls f in line 1\n" },
        { .source = "let rec f (n: i64): i64 = if n < 1 then 0 else length (map (fun x -> f x) [n - 1])",
          .expected = "f calls f in line 1\n" },
        { .source = "let rec f (a: i64) (n: i64): i64 = if n < 1 then a else length (map (f a) [n - 1])",
          .expected = "f calls f in line 1\n" },
        // In an arm of a match, in the value of a `let` and in a guard.
        { .source = "let rec f (xs: list<i64>): i64 =\n"
                    "    match xs with\n"
                    "    | [] -> 0\n"
                    "    | _ :: rest -> 1 + f rest",
          .expected = "f calls f in line 4\n" },
        { .source = "let rec f (xs: list<i64>): i64 =\n"
                    "    match xs with\n"
                    "    | [] -> 0\n"
                    "    | _ :: rest ->\n"
                    "        let n = f rest\n"
                    "        n + 1",
          .expected = "f calls f in line 5\n" },
        { .source = "let rec f (xs: list<i64>): i64 =\n"
                    "    match xs with\n"
                    "    | _ :: rest when f rest > 0 -> 1\n"
                    "    | _ -> 0",
          .expected = "f calls f in line 3\n" },
        { .source = "let rec f (xs: list<i64>): i64 =\n"
                    "    match xs with\n"
                    "    | [] -> 0\n"
                    "    | _ :: rest -> f rest",
          .expected = "" },
        // Without recursion, a call in the middle does no harm.
        { .source = "let f (n: i64): i64 = n\nlet g (n: i64): i64 = 1 + f n", .expected = "" },
    });
    for (auto const& [source, expected]: Rows)
    {
        CAPTURE(source);
        CHECK_THAT(deepCallsOf(source), Equals(std::string { expected }));
    }
}

/// Does not find a chain of function values, which grows with the list although each recursive call is a tail
/// call: `sumWith (fun sum -> first + next sum) rest`, where `next` is a parameter of `sumWith`.
TEST_CASE("Lowering: the library needs no more stack for a longer list")
{
    auto const trees = lowerLibrary(builtInLibrary());
    REQUIRE(trees);
    for (auto const& tree: *trees)
    {
        CAPTURE(tree.fileName());
        // No function needs an exception so far. One whose depth has a small limit, such as the logarithm of
        // the length, would be listed here with the reason.
        CHECK_THAT(deepCallsIn(tree), Equals(""));
    }
}

TEST_CASE("Lowering: the trees of the library")
{
    auto const& library = builtInLibrary();
    auto const trees = lowerLibrary(library);
    if (!trees)
        FAIL(messages(trees.error()));
    REQUIRE(trees->size() == 5);
    CHECK(trees->front().fileName() == "Prelude.endo");
    CHECK(trees->back().fileName() == "File.endo");

    for (auto const& tree: *trees)
    {
        CAPTURE(tree.fileName());
        auto const mistakes = mistakesOf(tree);
        CAPTURE(mistakes);
        CHECK(mistakes.empty());
        CHECK(tree.kind() == typedtree::FileKind::Module);
        CHECK(tree.usedModules().empty());
        CHECK(tree.main().statements.empty());
        // A program sees each function with the type and the limits that it has in its own tree.
        for (auto const& binding: tree.bindings())
        {
            CAPTURE(binding.name);
            auto const* const function = std::get_if<typedtree::Function>(&binding.definition);
            REQUIRE(function != nullptr);
            CHECK(function->notChecked.empty());
            auto const* const known =
                library.catalogue.findFunction(libraryNameOf(tree.fileName(), binding.name));
            CHECK((known == nullptr) == binding.isPrivate);
            if (known == nullptr)
                continue;
            CHECK(known->arity == function->params.size());
            CHECK(known->marks.empty());
            auto generics = std::vector<typedtree::Generic> {};
            for (auto const& limits: known->type.variables)
                generics.push_back(genericFrom(limits));
            CHECK(generics == binding.generics);
        }
        // It uses native functions, and Seq.endo also those of Prelude.endo; none of its own by that name.
        for (auto const& used: tree.usedFunctions())
        {
            auto const& name = std::get<BuiltinRef>(used.target).name;
            CAPTURE(name);
            auto const* const known = library.catalogue.findFunction(name);
            REQUIRE(known != nullptr);
            auto const isOfPrelude =
                std::ranges::contains(trees->front().bindings(), name, &typedtree::Binding::name);
            CHECK((known->isNative || (isOfPrelude && tree.fileName() == "Seq.endo")));
        }
    }

    auto const prelude = typedtree::toText(trees->front());
    CHECK(prelude.contains("\"Option.map\""));
    CHECK(prelude.contains("\"FileMode.owner\""));
}

/// Writes the trees of the library, such as Prelude.tree, into the folder that the environment variable
/// ENDO_WRITE_TREES_TO names.
TEST_CASE("Lowering: write the trees of the library", "[.][write-library]")
{
    auto const* const folder = std::getenv("ENDO_WRITE_TREES_TO");
    if (folder == nullptr)
        SKIP("ENDO_WRITE_TREES_TO is not set");
    auto const trees = lowerLibrary(builtInLibrary());
    REQUIRE(trees);
    for (auto const& tree: *trees)
    {
        auto const name = std::filesystem::path { tree.fileName() }.replace_extension(".tree");
        auto file = std::ofstream { std::filesystem::path { folder } / name, std::ios::binary };
        file << typedtree::toText(tree);
        CHECK(file.good());
    }
}
