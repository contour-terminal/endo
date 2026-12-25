// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <map>
#include <ranges>
#include <set>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/TestLowering.hpp>
#include <frontend/syntax/TestCorpus.hpp>

/// No clause of a source may disappear: the tree has its check, or says that it has none, and then a consumer
/// refuses it.
using namespace endo;
using namespace endo::frontend;
using namespace endo::frontend::testing;

namespace
{

using typedtree::ClauseKind;

/// How many functions, lambdas and `main` have a clause of each kind.
using ClauseCounts = std::map<ClauseKind, std::size_t>;

/// Those of the tree. It has no `decreases`.
constexpr auto Kinds = std::to_array<std::pair<syntax::ClauseKind, ClauseKind>>({
    { syntax::ClauseKind::Requires, ClauseKind::Requires },
    { syntax::ClauseKind::Ensures, ClauseKind::Ensures },
    { syntax::ClauseKind::Invariant, ClauseKind::Invariant },
});

/// Finds the clauses in a syntax tree. Conditions of declared types are left out: they are noted where a
/// value of the type is made.
class SourceClauses
{
  public:
    [[nodiscard]] static ClauseCounts in(syntax::File const& file)
    {
        auto all = SourceClauses {};
        all._functions.emplace_back();
        for (auto const& statement: file.statements)
            all.walk(*statement, 0);
        auto counts = ClauseCounts {};
        for (auto const& function: all._functions)
            for (auto const kind: function)
                ++counts[kind];
        return counts;
    }

  private:
    template <typename Node>
    void walk(Node const& node, std::size_t function)
    {
        if constexpr (std::is_same_v<Node, syntax::TypeExpr>)
        {
            if (std::holds_alternative<syntax::ConditionedType>(node.node))
                _functions[function].insert(ClauseKind::Where);
        }
        else if constexpr (std::is_same_v<Node, syntax::Expr>)
        {
            if (std::holds_alternative<syntax::Lambda>(node.node)
                || std::holds_alternative<syntax::PlaceholderLambda>(node.node))
                function = newFunction();
            if (auto const* const lambda = std::get_if<syntax::Lambda>(&node.node))
                note(lambda->clauses, function);
        }
        else if constexpr (std::is_same_v<Node, syntax::Stmt>)
        {
            if (std::holds_alternative<syntax::TypeDecl>(node.node))
                return;
            if (auto const* const let = std::get_if<syntax::Let>(&node.node))
            {
                for (auto const& binding: let->bindings)
                    walkBinding(binding, function);
                return;
            }
            if (auto const* const property = std::get_if<syntax::PropertyDecl>(&node.node))
            {
                for (auto const& accessor: property->accessors)
                    walkBinding(accessor.function, function);
                return;
            }
            if (auto const* const loop = std::get_if<syntax::While>(&node.node))
                note(loop->clauses, function);
            if (auto const* const loop = std::get_if<syntax::For>(&node.node))
                note(loop->clauses, function);
            if (std::holds_alternative<syntax::Assert>(node.node))
                _functions[function].insert(ClauseKind::Assert);
            if (std::holds_alternative<syntax::Assume>(node.node))
                _functions[function].insert(ClauseKind::Assume);
        }
        syntax::forEachChild(node, [&](auto const& child) { walk(child, function); });
    }

    void walkBinding(syntax::Binding const& binding, std::size_t function)
    {
        // The clauses of `let f … = fun x -> …` are those of the `fun`.
        auto const* body = binding.body.get();
        while (auto const* const paren = std::get_if<syntax::Paren>(&body->node))
            body = paren->inner.get();
        auto const* const lambda =
            binding.parameters.empty() ? std::get_if<syntax::Lambda>(&body->node) : nullptr;
        if (lambda != nullptr || !binding.parameters.empty())
            function = newFunction();
        note(binding.clauses, function);
        if (lambda != nullptr)
            note(lambda->clauses, function);
        auto const visit = [&](auto const& child) {
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Expr>)
                if (&child == binding.body.get() && lambda != nullptr)
                {
                    syntax::forEachChild(*lambda, [&](auto const& part) { walk(part, function); });
                    return;
                }
            walk(child, function);
        };
        syntax::forEachChild(binding, visit);
    }

    void note(syntax::Clauses const& clauses, std::size_t function)
    {
        for (auto const& clause: clauses.conditions)
            for (auto const& [source, tree]: Kinds)
                if (source == clause.kind)
                    _functions[function].insert(tree);
    }

    [[nodiscard]] std::size_t newFunction()
    {
        _functions.emplace_back();
        return _functions.size() - 1;
    }

    std::vector<std::set<ClauseKind>> _functions; ///< `main` is the first one.
};

/// @return What the lists of a tree say.
[[nodiscard]] ClauseCounts clausesIn(typedtree::Tree const& tree)
{
    auto counts = ClauseCounts {};
    auto const count = [&](std::vector<ClauseKind> const& kinds) {
        for (auto const kind: kinds)
            ++counts[kind];
    };
    count(tree.main().notChecked);
    for (auto const& binding: tree.bindings())
        if (auto const* const function = std::get_if<typedtree::Function>(&binding.definition))
            count(function->notChecked);
    for (auto const index: std::views::iota(uint32_t { 0 }) | std::views::take_while([&](uint32_t number) {
                               return tree.contains(typedtree::ExprId { number });
                           }))
        if (auto const* const lambda =
                std::get_if<typedtree::LambdaExpr>(&tree.expr(typedtree::ExprId { index }).kind))
            count(lambda->notChecked);
    return counts;
}

/// @return Those, and the checks in the tree. A function with two of a kind has two checks.
[[nodiscard]] ClauseCounts checkedOrListedIn(typedtree::Tree const& tree)
{
    using typedtree::MarkKind;
    constexpr auto Checks = std::to_array<std::pair<MarkKind, ClauseKind>>({
        { MarkKind::Requires, ClauseKind::Requires },
        { MarkKind::Ensures, ClauseKind::Ensures },
        { MarkKind::Invariant, ClauseKind::Invariant },
        { MarkKind::Assert, ClauseKind::Assert },
        { MarkKind::Assume, ClauseKind::Assume },
    });
    auto counts = clausesIn(tree);
    for (auto const& mark: tree.marks())
        for (auto const& [check, clause]: Checks)
            if (check == mark.kind)
                ++counts[clause];
    return counts;
}

/// @return The clauses that are written in a source.
[[nodiscard]] ClauseCounts clausesWrittenIn(std::string_view source)
{
    auto diagnostics = Diagnostics { "t.endo" };
    auto file = syntax::parse(std::string { source }, "t.endo", diagnostics);
    // Those in the types of parameters and results are clauses of the function from here on.
    liftConditions(file, typedtree::FileKind::Script);
    return SourceClauses::in(file);
}

} // namespace

TEST_CASE("Lowering: every clause has a check, or is in the list of its function")
{
    // A source, and what its tree has.
    using Sample = std::pair<std::string_view, std::string_view>;

    auto const samples = std::to_array<Sample>({
        // Definitions without parameters.
        { "let f (n: i64) =\n    let h: i64 -> i64\n        requires n > 0\n      = fun x -> x + n\n    h 1",
          R"((captures 0) (notChecked) (block (cleanup) (if (compare gt (local 0) (int 0)) (unit) (unreachable (marks (0 requires)))))" },
        { "let f (n: i64) =\n    let h: i64 -> i64\n        requires n > 0\n      = _ + 1\n    h 1",
          R"((captures) (notChecked "requires"))" },
        { "let f (n: i64) =\n    let rec h: i64 -> i64\n        decreases n\n"
          "      = fun x -> if x < 1 then n else h (x - 1)\n    h 1",
          R"((captures 0 1) (notChecked) (block (cleanup) (if (compare ge (convert (local 0)) (int 0)) (unit) (unreachable (marks (0 decreases)))) (if )" },
        { "let rec f (n: i64): i64\n    decreases n\n  = if n < 1 then 0 else f (n - 1)",
          R"((params (0 "n" 0)) (captures) (notChecked) (block (cleanup) (if (compare ge (convert (local 0)) (int 0)) (unit) (unreachable (marks (0 decreases)))) (if )" },
        { "let f (n: i64) =\n    let x: i64\n        ensures result > 0\n      = n\n    x",
          R"((let 2 "result" (local 0)) (if (compare gt (local 2) (int 0)) (unit) (unreachable (marks (0 ensures)))) (local 2))" },
        { "let f (p: (i64, i64)) =\n    let (a, b): (i64, i64)\n        ensures true\n      = p\n    a + b",
          R"((if (bool true) (unit) (unreachable (marks (0 ensures)))))" },
        { "let x: i64\n    ensures result > 0\n  = 5",
          R"((block (cleanup) (let 0 "result" (int 5)) (if (compare gt (local 0) (int 0)) (unit) (unreachable (marks (0 ensures)))) (local 0))" },
        { "let h: i64 -> i64\n    requires true\n  = _ + 1", R"((notChecked "requires"))" },
        { "let h: i64 -> i64\n    requires true\n  = fun x -> x + 1",
          R"((notChecked) (block (cleanup) (if (bool true) (unit) (unreachable (marks (0 requires)))))" },
        { "let x: (i64 where self > 0) = 5",
          R"((block (cleanup) (let 0 "result" (int 5)) (if (compare gt (local 0) (int 0)) (unit) (unreachable (marks (0 ensures)))) (local 0))" },
        // What is assigned to a variable has to fulfil the condition in its type.
        { "let mut x: (i64 where self > 0) = 5\nx <- 6",
          R"((let 1 "" (int 6)) (if (compare gt (local 1) (int 0)) (unit) (unreachable (marks (1 where)))) (local 1))" },
        { "let f (n: i64) =\n    let mut x: (i64 where self > 0) = 5\n    x <- n\n    x",
          R"((unreachable (marks (1 where)))) (local 3))" },
        // Definitions with parameters, inside and outside.
        { "let f (n: i64)\n    requires n > 0\n    ensures result > 0\n    decreases n\n  = n",
          R"((let 1 "result" (local 0)) (if (compare gt (local 1) (int 0)) (unit) (unreachable (marks (2 ensures)))) (local 1)))" },
        { "let f (n: i64) =\n    let h (x: i64)\n        requires x > 0\n      = x + n\n    h 1",
          R"((captures 0) (notChecked) (block (cleanup) (if (compare gt (local 2) (int 0)) (unit) (unreachable (marks (0 requires)))))" },
        // A generic one, for each copy, and one that nobody uses.
        { "let f (n: i64) =\n    let h x\n        requires n > 0\n      = x\n    h n",
          R"((captures 0) (notChecked) (block (cleanup) (if (compare gt (local 0) (int 0)) (unit) (unreachable (marks (0 requires)))))" },
        { "let f (n: i64) =\n    let h x\n        requires n > 0\n      = x\n    n",
          R"((params (0 "n" 0)) (captures) (notChecked "requires"))" },
        { "let f (n: i64) =\n    let h x =\n        let g y =\n            assert n > 0\n            y\n     "
          "   x\n"
          "    n",
          R"((params (0 "n" 0)) (captures) (notChecked "assert"))" },
        // Loops and statements.
        { "let f (n: i64) =\n    let mut i = n\n    while i > 0 do\n        invariant i >= 0\n"
          "        decreases i\n        i <- i - 1",
          R"((while (block (cleanup) (if (compare ge (local 1) (int 0)) (unit) (unreachable (marks (0 invariant)))) (if (compare ge (convert (local 1)) (int 0)) (unit) )"
          R"((unreachable (marks (1 decreases)))) (compare gt)" },
        { "let f (n: i64) =\n    for i in 1..n do\n        invariant i > 0\n        println i",
          R"((local 0) (block (cleanup) (if (compare gt (local 1) (int 0)) (unit) (unreachable (marks (0 invariant)))) (callDirect)" },
        { "let f (n: i64) =\n    assert n > 0\n    assume n < 9 because \"so\"\n    n",
          R"((unreachable (marks (0 assert)))) (if (compare lt (local 0) (int 9)) (unit) (unreachable (marks (1 assume)))) (local 0)))" },
        // Conditions of types.
        { "let f (n: i64): (i64 where self > 0) = n",
          R"((let 1 "result" (local 0)) (if (compare gt (local 1) (int 0)) (unit) (unreachable (marks (0 ensures)))))" },
        { "let f (n: i64) = map (fun (x: i64 where self > 0) -> x) [n]",
          R"((params (1 "x" 0)) (captures) (notChecked) (block (cleanup) (if (compare gt (local 1) (int 0)) (unit) (unreachable (marks (0 requires)))) (local 1)))" },
        { "let f (n: i64) = map (fun (x: i64): (i64 where self > x) -> x) [n]",
          R"((let 2 "result" (local 1)) (if (compare gt (local 2) (local 1)) (unit) (unreachable (marks (0 ensures)))) (local 2)))" },
        { "let f = fun (x: i64 where self > 0): (i64 where self > 1) -> x",
          R"((if (compare gt (local 0) (int 0)) (unit) (unreachable (marks (0 requires)))) (let 1 "result" (local 0)) (if (compare gt (local 1) (int 1)) )" },
        { "let f (n: i64) =\n    if n > 0 then\n        let h (x: i64 where self > 0) = x\n        h n\n    "
          "else n",
          R"((unreachable (marks (0 requires)))))" },
        { "let f (n: i64) =\n    let x: (i64 where self > 0) = n\n    x",
          R"((let 2 "result" (local 0)) (if (compare gt (local 2) (int 0)) (unit) (unreachable (marks (0 ensures)))) (local 2))" },
        // Those of elements are checked for the whole list, whatever the program calls `forall`.
        { "let f (n: list<(i64 where self > 0)>) = n",
          R"((notChecked) (block (cleanup) (if (callDirect (builtin "forall") (typeArgs 0) (lambda (params (1 "self" 0)) )"
          R"((captures) (notChecked) (compare gt (local 1) (int 0))) (local 0)) (unit) (unreachable (marks (0 requires)))) (local 0)))" },
        { "let forall (p: i64 -> bool) (xs: list<i64>) = false\nlet f (n: list<(i64 where self > 0)>) = n",
          R"((if (callDirect (builtin "forall"))" },
        { "let f (n: i64): list<(i64 where self > 0)> = [n]",
          R"((unit) (unreachable (marks (0 ensures)))) (local 1)))" },
        { "let f (n: list<list<(i64 where self > 0)>>) = n",
          R"((lambda (params (1 "self" 1)) (captures) (notChecked) (callDirect (builtin "forall") tail (typeArgs 0) (lambda (params (2 "self" 0)) )" },
        { "let f (k: i64) (n: list<(i64 where self > k)>) = n",
          R"((lambda (params (2 "self" 0)) (captures 0) )" },
        { "let f (n: i64) =\n    let mut x: list<(i64 where self > 0)> = []\n    x <- [n]\n    x",
          R"((unreachable (marks (1 where))))" },
        { "let h = fun (x: list<(i64 where self > 0)>) -> x", R"((unreachable (marks (0 requires))))" },
        // Nothing checks those of other types, and of a list that the program declares.
        { "let f (n: seq<(i64 where self > 0)>) = n", R"((notChecked "where"))" },
        { "let f (n: list<seq<(i64 where self > 0)>>) = n", R"((notChecked "where"))" },
        { "type Some<'a> = { x: 'a }\ntype U = | Some of i64\nlet f (n: option<(i64 where self > 0)>) = n",
          R"((notChecked "where"))" },
        // A `match` looks into an option and a result, and each position of a tuple at its own.
        { "let f (n: option<(i64 where self > 0)>) = n",
          R"((if (match (local 0) (arm (case "Some" (bind 1 "self")) (compare gt (local 1) (int 0))) (arm (wildcard) (bool true))) (unit) (unreachable (marks (0 requires)))))" },
        { "let f (n: result<i64, (i64 where self > 0)>) = n", R"((arm (case "Error" (bind 1 "self")) )" },
        { "let f (n: (i64, (i64 where self > 0))) = n",
          R"((compare gt (match (local 0) (arm (tuple (wildcard) (bind 1 "")) (local 1))) (int 0)))" },
        { "let f (n: option<list<(i64 where self > 0)>>) = n",
          R"((arm (case "Some" (bind 1 "self")) (callDirect (builtin "forall") )" },
        { "type list<'a> = { x: 'a }\nlet f (n: list<(i64 where self > 0)>) = n", R"((notChecked "where"))" },
        // Properties are functions; what runs later belongs to the function around it.
        { "let mut s = 1\nlet x with get () = s and set (v: i64 where self > 0) = s <- v",
          R"((params (0 "v" 0)) (captures) (notChecked) (block (cleanup) (if (compare gt (local 0) (int 0)) )"
          R"((unit) (unreachable (marks (0 requires)))))" },
        { "let x with get () =\n    assert true\n    1",
          R"((notChecked) (block (cleanup) (if (bool true) (unit) (unreachable (marks (0 assert)))) (int 1)))" },
        { "let f (n: i64) =\n    let l = lazy {\n        assert n > 0\n        n\n    }\n    force l",
          R"((lazy (captures 0) (block (cleanup) (if (compare gt (local 0) (int 0)) (unit) (unreachable (marks (0 assert)))) (local 0))))" },
        { "let f (n: i64) =\n    let q = seq {\n        assert n > 0\n        yield n\n    }\n    q",
          R"((seq (captures 0) (block (cleanup) (if (compare gt (local 0) (int 0)) (unit) (unreachable (marks (0 assert)))) (yield)" },
    });
    for (auto const& [source, part]: samples)
    {
        CAPTURE(source);
        auto const result = lowered(source);
        auto const reported = messages(result.diagnostics);
        CAPTURE(reported);
        REQUIRE(result.tree);
        CHECK(mistakesOf(*result.tree).empty());
        CHECK(checkedOrListedIn(*result.tree) == clausesWrittenIn(source));
        auto const shape = shapeOf(source);
        CAPTURE(shape, part);
        CHECK(shape.contains(part));
    }
}

TEST_CASE("Lowering: the conditions of a list come behind those of its elements")
{
    // So `self[0]` is not 0 where the second one is computed.
    CHECK(shapeOf("let f (n: list<(i64 where self != 0)> where 9 / self[0] > 1) = n")
              .contains(R"((unreachable (marks (0 requires)))) (if (compare gt (arith div )"));
}

TEST_CASE("Lowering: no condition inside of a type with a condition of its own disappears")
{
    CHECK(
        shapeOf("type Few = list<(i64 where self > 0)> where self != []\nlet f () = Few [1]")
            .contains(
                R"((lambda (params (1 "self" 0)) (captures) (notChecked) (compare gt (local 1) (int 0))))"));
    constexpr auto Type = std::string_view { "type Some5 = seq<(i64 where self > 0)> where true\n" };
    for (auto const* const use: { "let f (s: seq<i64>) = Some5 s", "let f (s: seq<i64>) = trySome5 s" })
        CHECK(shapeOf(std::string { Type } + use).contains(R"((notChecked "where"))"));
}

TEST_CASE("Lowering: no clause of the corpus disappears")
{
    auto found = std::size_t { 0 };
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
    {
        if (program.source.contains("# expect-error:") || program.source.contains("# expect-parse-error:"))
            continue;
        auto const result = lowered(program.source);
        if (!result.tree)
            continue;
        CAPTURE(program.name);
        auto const listed = checkedOrListedIn(*result.tree);
        for (auto const& [kind, count]: clausesWrittenIn(program.source))
        {
            // Copies of generic functions repeat theirs, and conditions of declared types come on top.
            CAPTURE(static_cast<int>(kind));
            REQUIRE(listed.contains(kind));
            CHECK(listed.at(kind) >= count);
            ++found;
        }
    }
    CAPTURE(found);
    CHECK(found > 5);
}
