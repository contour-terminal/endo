// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <frontend/check/ProcessorTime_testing.hpp>
#include <frontend/check/TestInference.hpp>
#include <frontend/syntax/TestCorpus.hpp>

using namespace endo::frontend;
using Catch::Matchers::ContainsSubstring;
using testing::inferred;
using testing::lastType;
using testing::typeErrorsIn;

namespace
{

/// Declarations that the samples use.
constexpr auto Types = std::string_view { "type P = { x: i64; y: i64 }\n"
                                          "type Q = { x: i64; name: str }\n"
                                          "type R = { x: i64; y: i64; z: f64 }\n"
                                          "type Pair<'a, 'b> = { left: 'a; right: 'b }\n"
                                          "type Hook = { run: i64 -> i64 }\n"
                                          "type Cell = { content: ref<i64> }\n"
                                          "type Chain<'a> = { item: 'a; rest: option<Chain<'a>> }\n" };

/// A source behind the declarations, and the type of its last function or value.
struct TypeSample
{
    std::string_view source;
    std::string_view type;
};

constexpr auto TypeSamples = std::to_array<TypeSample>({
    // Literals
    { .source = "let p = { x = 1; y = 2 }", .type = "P" },
    { .source = "let p = { y = 1; x = 2 }", .type = "P" },
    { .source = "let q = { x = 1; name = \"a\" }", .type = "Q" },
    { .source = "let make x y = { x; y }", .type = "i64 -> i64 -> P" },
    { .source = "let p = { left = 1; right = \"a\" }", .type = "Pair<i64, str>" },
    { .source = "let make left right = { left; right }", .type = "'a -> 'b -> Pair<'a, 'b>" },
    { .source = "let xs: list<P> = [{ x = 1; y = 2 }]", .type = "list<P>" },
    { .source = "let e = { code = 2; message = \"no input\" }", .type = "Error" },
    { .source = "let r: result<i64, Error> = Error { code = 2; message = \"no input\" }",
      .type = "result<i64, Error>" },
    { .source = "let c = { item = 1; rest = Some { item = 2; rest = None } }", .type = "Chain<i64>" },
    { .source = "let h = { run = fun n -> n + 1 }", .type = "Hook" },
    { .source = "let r = ref { x = 1; y = 2 }", .type = "ref<P>" },
    // Copies
    { .source = "let a (p: P) = { p with x = 3 }", .type = "P -> P" },
    { .source = "let swap (p: Pair<i64, 'a>) = { p with left = 3 }",
      .type = "Pair<i64, 'a> -> Pair<i64, 'a>" },
    { .source = "let rename q = { q with name = \"b\" }", .type = "Q -> Q" },
    { .source = "let fail (e: Error) = { e with code = 1 }", .type = "Error -> Error" },
    // Fields
    { .source = "let first (p: P) = p.x", .type = "P -> i64" },
    { .source = "let third r = r.z", .type = "R -> f64" },
    { .source = "let left p = p.left", .type = "Pair<'a, 'b> -> 'a" },
    { .source = "let deep (c: Chain<P>) = c.item.x", .type = "Chain<P> -> i64" },
    { .source = "let n = [{ x = 1; y = 2 }] |> map _.x", .type = "list<i64>" },
    { .source = "let big = ps () |> filter (_.pid > 10)", .type = "list<ProcessInfo>" },
    { .source = "let year (d: DateTime) = d.year", .type = "DateTime -> i64" },
    { .source = "let run (h: Hook) = h.run 3", .type = "Hook -> i64" },
    { .source = "let c = { content = ref 1 }\nc.content <- 2\nlet n = c.content.value", .type = "i64" },
    { .source = "module M =\n    type T = { inner: i64 }\n    let make n = { inner = n }\n"
                "let n = (M.make 1).inner",
      .type = "i64" },
    // Patterns
    { .source = "let sum { x; y } = x + y", .type = "P -> i64" },
    { .source = "let last { z = depth; _ } = depth", .type = "R -> f64" },
    { .source = "let { left; right } = { left = 1; right = \"a\" }", .type = "str" },
    { .source = "let code { code; message } = code", .type = "Error -> i64" },
    { .source = "let code { code; _ } = code", .type = "Error -> i64" },
    { .source = "let year ({ year; _ }: DateTime) = year", .type = "DateTime -> i64" },
    // Limits
    { .source = "let b = { x = 1; y = 2 } == { x = 1; y = 2 }", .type = "bool" },
    { .source = "let same (a: Pair<'a, i64>) b = a == b",
      .type = "Pair<'a, i64> -> Pair<'a, i64> -> bool with 'a: comparable" },
    // Members of the language's types
    { .source = "let n = [1; 2].length", .type = "i64" },
    { .source = "let n = [1; 2].last", .type = "option<i64>" },
    { .source = "let t = (1, \"a\", 2.0)\nlet x = (t.fst, t.snd, t.trd, t.0, t.1, t.2)",
      .type = "(i64, str, f64, i64, str, f64)" },
    { .source = "let t = (1, \"a\", 2.0, true)\nlet x = t.3", .type = "bool" },
    { .source = "let b = (Some 1).isSome", .type = "bool" },
    { .source = "let f (r: result<i64, str>) = r.isOk || r.isError", .type = "result<i64, str> -> bool" },
    { .source = "let f (m: FileMode) = m.isReadable", .type = "FileMode -> bool" },
    { .source = "let half n = Some (n / 2)\nlet x = (Some 10).bind half", .type = "option<i64>" },
    { .source = "let x = (Some 10).map (fun n -> toText n)", .type = "option<str>" },
    { .source = "let area (p: P) = p.x * p.y\nlet n = { x = 1; y = 2 }.area", .type = "i64" },
});

/// A source behind the declarations, and a part of the only message for it.
struct ErrorSample
{
    std::string_view source;
    std::string_view message;
};

constexpr auto ErrorSamples = std::to_array<ErrorSample>({
    // Literals
    { .source = "let p = { x = 1; y = \"a\" }", .message = "expected i64, got str" },
    { .source = "let f (p: P) = { p with x = 1; x = 2 }", .message = "the field 'x' is here twice" },
    { .source = "let rec f (n: i64): i64 = if n == 0 then 0 else (n - 1).f",
      .message = "'i64' has no field 'f'" },
    { .source = "let p: P = { x = 1 }", .message = "the field 'y' is missing" },
    { .source = "let p = { left = 1 }", .message = "the field 'right' is missing" },
    { .source = "let p: P = { x = 1; y = 2; w = 3 }", .message = "'P' has no field 'w'" },
    { .source = "let p = { x = 1; x = 2; y = 1 }", .message = "the field 'x' is here twice" },
    { .source = "let p = { apple = 1 }", .message = "no record type has the field apple" },
    { .source = "let p = { apple = 1; pear = 2 }", .message = "no record type has the fields apple, pear" },
    { .source = "type P2 = { x: i64; y: i64 }\nlet p = { x = 1; y = 2 }",
      .message = "several record types have these fields: P, P2 -> add a type annotation, as in (x: P)" },
    { .source = "let d = { year = 1; month = 1; day = 1; hour = 0; minute = 0; second = 0; epoch = 0 }",
      .message = "a DateTime cannot be put together by hand -> use DateTime.fromEpoch" },
    { .source = "let next (d: DateTime) = { d with year = 1 }", .message = "use DateTime.fromEpoch" },
    { .source = "let s: str = { x = 1; y = 2 }", .message = "expected str, got P" },
    // Copies
    { .source = "let f (p: P) = { p with z = 1 }", .message = "'P' has no field 'z'" },
    { .source = "let f (n: i64) = { n with x = 1 }", .message = "this is no record; its type is i64" },
    { .source = "let f p = { p with x = 1 }", .message = "several record types have this field: P, Q, R" },
    // Fields
    { .source = "let f p = p.x",
      .message = "several record types have this field: P, Q, R -> add a type annotation, as in (x: P)" },
    { .source = "let f p = p.message", .message = "the type of this is not known -> add a type annotation" },
    { .source = "let f (p: P) = p.z", .message = "'P' has no field 'z'" },
    { .source = "let f (q: Q) = q.nam", .message = "'Q' has no field 'nam' -> did you mean 'name'?" },
    { .source = "let f (n: i64) = n.x", .message = "'i64' has no field 'x'" },
    { .source = "let t = (1, 2)\nlet x = t.2",
      .message = "this tuple has 2 parts, and the first one is '.0'" },
    { .source = "let f (p: P) = p.x <- 3", .message = "a field cannot be changed" },
    { .source = "let t = (1, 2)\nt.0 <- 3", .message = "a field cannot be changed" },
    // Patterns
    { .source = "let { x } = { x = 1; y = 2 }",
      .message = "the field 'y' is missing -> write it, or '_' for all others" },
    { .source = "let f ({ w; _ }: P) = w", .message = "'P' has no field 'w'" },
    { .source = "let f { x; _ } = x", .message = "several record types have this field: P, Q, R" },
    { .source = "let f ({ x; _ }: i64) = x",
      .message = "this pattern is for a record, and the value is i64" },
    // Declarations
    { .source = "type T = { a: Pair<i64> }",
      .message = "the type 'Pair' needs 2 type arguments, but 1 is given" },
    { .source = "type T = { a: 'c }",
      .message = "'T' does not declare the type variable 'c -> write type T<'c>" },
    // Limits
    { .source = "let h = { run = fun n -> n + 1 }\nlet b = h == h",
      .message = "values of the type Hook cannot be compared" },
    { .source = "let r = ref { run = fun n -> n + 1 }", .message = "cannot hold a function" },
    { .source = "type Outer = { hooks: list<Hook> }\nlet f (a: Outer) b = a == b",
      .message = "values of the type Outer cannot be compared" },
    { .source = "let f (a: Cell) b = a == b", .message = "values of the type Cell cannot be compared" },
    { .source = "let f (a: P) b = a < b", .message = "cannot be compared with '<'" },
    { .source = "let f (a: Pair<(i64 -> i64), i64>) b = a == b", .message = "cannot be compared" },
});

} // namespace

TEST_CASE("Inference of records: the type of a definition")
{
    auto const sample = GENERATE(from_range(TypeSamples));
    CAPTURE(sample.source);
    CHECK(lastType(std::format("{}{}", Types, sample.source)) == sample.type);
}

TEST_CASE("Inference of records: errors")
{
    auto const sample = GENERATE(from_range(ErrorSamples));
    CAPTURE(sample.source);
    auto const messages = typeErrorsIn(std::format("{}{}", Types, sample.source));
    CHECK_THAT(messages, ContainsSubstring(std::string { sample.message }));
    CHECK(std::ranges::count(messages, '\n') == 1);
}

TEST_CASE("Inference of records: an own record comes before a built-in one")
{
    CHECK(lastType("type Own = { code: i64; message: str }\nlet e = { code = 1; message = \"a\" }") == "Own");
}

TEST_CASE("Inference of records: a type can be used before its declaration")
{
    CHECK(lastType("type A = { b: option<B> }\ntype B = { n: i64 }\nlet f (a: A) = a.b") == "A -> option<B>");
}

TEST_CASE("Inference of records: a function written like a field is noted")
{
    auto const result = inferred("let double (n: i64) = n * 2\n"
                                 "let half (n: i64) = Some (n / 2)\n"
                                 "let all = ([1].length, (3).double, (Some 4).bind half)\n"
                                 "let part = (1, 2).fst\n");
    CHECK(testing::messages(result.diagnostics).empty());
    auto found = std::vector<std::string> {};
    for (auto const& [node, member]: result.file.members)
        found.push_back(
            std::format("{} {}", std::visit(testing::TargetText {}, member.function), member.receiver));
    std::ranges::sort(found);
    CHECK(found == std::vector<std::string> { "builtin Option.bind 1", "builtin length 0", "top 0 0" });
}

TEST_CASE("Inference of records: every built-in record has its fields")
{
    auto count = std::size_t { 0 };
    for (auto const& type: Catalogue::builtIn().types())
    {
        auto const* const record = type.declaration == nullptr
                                       ? nullptr
                                       : std::get_if<syntax::RecordDecl>(&type.declaration->definition);
        if (record == nullptr)
            continue;
        for (auto const& field: record->fields)
        {
            CAPTURE(type.name, field.name);
            auto const text = lastType(std::format("let f (x: {}) = x.{}", type.name, field.name));
            CHECK_THAT(text, ContainsSubstring(std::format("{} -> ", type.name)));
            ++count;
        }
    }
    CHECK(count > 25);
}

TEST_CASE("Inference of records: the time grows with the size of the file")
{
    // Compares two sizes, so that it does not depend on the speed of the machine.
    auto const measure = [](std::size_t count) {
        auto source = std::string {};
        for (auto const number: std::views::iota(std::size_t { 0 }, count))
            source += std::format("type T{0} = {{ a{0}: i64; b{0}: option<T{1}> }}\n"
                                  "let f{0} t = {{ a{0} = t.a{0}; b{0} = None }}\n",
                                  number,
                                  number + 1 == count ? 0 : number + 1);
        return testing::timeOf([&] { CHECK(testing::messages(inferred(source).diagnostics).empty()); });
    };
    // Linear would be 4 times as long, quadratic 16 times.
    auto const small = measure(250);
    auto const large = measure(1000);
    CAPTURE(small, large);
    CHECK(large < small * 10);
}
