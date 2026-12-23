// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <format>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/TestInference.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;
using Catch::Matchers::Equals;

namespace
{

/// A source that imports modules, and the type of its last definition or its messages.
struct Sample
{
    std::string_view source;
    std::string_view expected;
};

/// The modules that the samples can import.
[[nodiscard]] ModuleExports const& modules()
{
    static auto const exports = exportsOf({
        { .name = "Math",
          .source = "let square (x: i64): i64 = x * x\nlet twice x = (x, x)\nlet same a b = a == b\n"
                    "let join (first: str) ...rest = first :: rest\nlet keep f x = f x\nlet empty = []\n"
                    "let export Depth = 3\n" },
        { .name = "Geo",
          .source = "type Point = { x: i64; y: i64 }\ntype Box<'a> = { item: 'a }\n"
                    "type Shape =\n    | Circle of f64\n    | Named of (str, Point)\n    | Dot\n"
                    "type Tree<'a> =\n    | Leaf\n    | Node of ('a, Tree<'a>)\n"
                    "let origin = { x = 0; y = 0 }\nlet shift (p: Point) = { p with x = p.x + 1 }\n"
                    "let boxed x = { item = x }\nmodule Inner =\n    type Deep = { depth: i64 }\n"
                    "    let deep = { depth = 1 }\n" },
        { .name = "Other", .source = "type Point = { x: i64; y: i64 }\nlet norm (p: Point) = p.x + p.y\n" },
        { .name = "Net",
          .source = "type Port = i64 where self > 0\nlet listen (p: Port) = p + 1\nlet http = Port 80\n"
                    "let cell = ref http\ntype Vec<'a, 'n: i64> = { items: list<'a> }\n"
                    "let first (v: Vec<i64, 3>) = v.items\n"
                    "type In<'a, 'p: Port> = { inner: list<'a> }\n" },
        { .name = "State",
          .source = "let cell = ref 1\nlet mut count = 1\n"
                    "let Level with\n    get () = cell.value\n    and set (v: i64) = cell <- v\n" },
        { .name = "Hidden", .source = "type Secret = { code: i64 }\ntype Work = { run: i64 -> i64 }\n" },
        { .name = "Middle",
          .source = "import Hidden\nlet make (c: i64): Hidden.Secret = { code = c }\n"
                    "let read (s: Hidden.Secret) = s.code\ntype Job = { work: Hidden.Work }\n"
                    "let job: Job = { work = { run = fun x -> x } }\n" },
        { .name = "Broken",
          .source = "type Bad = { a: Missing }\nlet wrong = 1 + \"a\"\nlet good = 1\n"
                    "let bad (b: Bad) = b.a\n" },
    });
    return exports;
}

/// @return The modules that a source imports.
[[nodiscard]] ModuleExports importsOf(std::string_view source)
{
    auto imported = modules();
    std::erase_if(imported, [&](auto const& module) {
        return !source.contains(std::format("import {}\n", module.first));
    });
    return imported;
}

} // namespace

TEST_CASE("Inference: names of other modules have types")
{
    auto const sample = GENERATE(values<Sample>({
        { "import Math\nlet y = Math.square 3", "i64" },
        // Each use of something generic has types of its own, with the limits.
        { "import Math\nlet y = (Math.twice 1, Math.twice \"a\")", "((i64, i64), (str, str))" },
        { "import Math\nopen Math\nlet f = fun x -> same x x", "'a -> bool with 'a: comparable" },
        { "import Math\nlet y = (1 :: Math.empty, \"a\" :: Math.empty)", "(list<i64>, list<str>)" },
        { "import Math\nlet y = Math.join \"a\" \"b\" \"c\"", "list<str>" },
        { "import Math\nlet y = Math.join \"a\"", "list<str>" },
        { "import Math\nlet y = Math.Depth", "i64" },
        // Records
        { "import Geo\nlet x = Geo.origin.x", "i64" },
        { "import Geo\nlet p = { x = 1; y = 2 }", "Geo.Point" },
        { "import Geo\nlet f p = p.y", "Geo.Point -> i64" },
        { "import Geo\nlet f (p: Geo.Point) = Geo.shift { p with y = 1 }", "Geo.Point -> Geo.Point" },
        { "import Geo\nlet b = Geo.boxed \"a\"", "Geo.Box<str>" },
        { "import Geo\nlet b = { item = [1] }", "Geo.Box<list<i64>>" },
        { "import Geo\nlet same = Geo.origin == { x = 1; y = 2 }", "bool" },
        { "import Geo\nlet d = Geo.Inner.deep.depth", "i64" },
        { "import Geo\nlet f (d: Geo.Inner.Deep) = d", "Geo.Inner.Deep -> Geo.Inner.Deep" },
        // Own types come first in name and stay their own.
        { "import Geo\ntype Mine = { z: i64 }\nlet p = { z = 1 }", "Mine" },
        // Unions
        { "import Geo\nlet c = Geo.Circle 1.0", "Geo.Shape" },
        { "import Geo\nopen Geo\nlet f s =\n    match s with\n    | Circle r -> r\n    | Named (_, p) -> f64 "
          "p.x\n"
          "    | Dot -> 0.0",
          "Geo.Shape -> f64" },
        { "import Geo\nlet t = Geo.Node (1, Geo.Leaf)", "Geo.Tree<i64>" },
        // Types with a condition
        { "import Net\nlet r = Net.listen (Net.Port 80)", "i64" },
        { "import Net\nlet r = Net.tryPort 80", "option<Net.Port>" },
        { "import Net\nlet f (v: Net.Vec<i64, 3>) = Net.first v", "Net.Vec<i64> -> list<i64>" },
        { "import Net\nlet size = 3\nlet f (v: Net.Vec<i64, size>) = 1", "Net.Vec<i64> -> i64" },
        // References and properties
        { "import State\nlet f () =\n    State.cell <- 2\n    State.cell.value", "unit -> i64" },
        { "import State\nlet f () =\n    State.Level <- 2\n    State.Level", "unit -> i64" },
        { "import State\nlet n = State.count", "i64" },
        // Types of a module that the file does not import
        { "import Middle\nlet s = Middle.make 1", "Hidden.Secret" },
        { "import Middle\nlet c = (Middle.make 1).code + Middle.read (Middle.make 2)", "i64" },
        { "import Middle\nlet r = Middle.job.work.run 1", "i64" },
    }));
    CAPTURE(sample.source);
    CHECK_THAT(lastType(sample.source, importsOf(sample.source)), Equals(std::string { sample.expected }));
}

TEST_CASE("Inference: wrong uses of other modules")
{
    auto const sample = GENERATE(values<Sample>({
        { "import Math\nlet y = Math.square \"a\"", "2:21 expected i64, got str\n" },
        { "import Math\nlet y = Math.same Math.twice Math.twice",
          "2:19 values of the type 'a -> ('a, 'a) cannot be compared\n" },
        // Two types of the same name
        { "import Geo\nimport Other\nlet n = Other.norm Geo.origin",
          "3:20 expected Other.Point, got Geo.Point\n" },
        { "import Geo\ntype Point = { x: i64; y: i64 }\nlet f (p: Point) = Geo.shift p",
          "3:30 expected Geo.Point, got Point\n" },
        { "import Geo\nimport Other\nlet p = { x = 1; y = 2 }",
          "3:9 several record types have these fields: Geo.Point, Other.Point -> add a type annotation, as "
          "in "
          "(x: Geo.Point)\n" },
        // A condition is not lost, also in a 'ref'.
        { "import Net\nlet r = Net.listen 80",
          "2:20 expected Net.Port, got i64 -> convert it with 'Net.Port'\n" },
        { "import Net\nlet f () = Net.cell <- 0",
          "2:24 expected Net.Port, got i64 -> convert it with 'Net.Port'\n" },
        { "import Net\nlet r: ref<i64> = Net.cell", "2:19 expected ref<i64>, got ref<Net.Port>\n" },
        { "import Net\nlet s = \"a\"\nlet f (v: Net.Vec<i64, s>) = 1", "3:24 expected i64, got str\n" },
        // The type of a value argument is one of the module.
        { "import Net\nlet s = \"a\"\nlet f (v: Net.In<i64, s>) = 1", "3:23 expected Net.Port, got str\n" },
        { "import Net\nlet f (v: Net.Vec<i64>) = 1",
          "2:11 the type 'Net.Vec' needs 2 type arguments, but 1 is given\n" },
        // What can be changed
        { "import State\nlet f () = State.cell <- \"a\"", "2:26 expected i64, got str\n" },
        { "import State\nlet f () = State.Level <- \"a\"", "2:27 expected i64, got str\n" },
        { "import State\nlet f () = State.count <- 2",
          "2:12 another file cannot change this -> write a function for it in the module, or make it a 'ref' "
          "there\n" },
        // A type that the file does not import cannot be guessed from its fields.
        { "import Middle\nlet f s = s.code",
          "2:11 the type of this is not known -> add a type annotation, as in (x: list<i64>)\n" },
        { "import Middle\nlet s = { code = 1 }",
          "2:9 no record type has the field code -> declare the type before it is used\n" },
        { "import Middle\nlet b = Middle.job == Middle.job",
          "2:9 values of the type Middle.Job cannot be compared\n" },
    }));
    CAPTURE(sample.source);
    auto const errors = typeErrorsIn(sample.source, importsOf(sample.source));
    CHECK(std::ranges::count(errors, '\n') == 1);
    CHECK_THAT(errors, Equals(std::string { sample.expected }));
}

TEST_CASE("Inference: errors in a module are not reported again")
{
    auto const* const source = GENERATE("import Broken\nlet a = Broken.wrong + 1",
                                        "import Broken\nlet a (b: Broken.Bad) = b.a + 1",
                                        "import Broken\nlet a = Broken.bad { a = 1 }",
                                        "import Broken\nlet a = Broken.good");
    CAPTURE(source);
    CHECK_THAT(typeErrorsIn(source, importsOf(source)), Equals(""));
}

TEST_CASE("Inference: a mistake in the type of a module is not reported again")
{
    /// A declaration with a mistake, and a use that would be right without it.
    struct WrongType
    {
        std::string_view declaration;
        std::string_view use;
    };

    constexpr auto Match = std::string_view { "let f (x: A.U): i64 =\n    match x with\n    | A.One y -> 1\n"
                                              "    | _ -> 2" };
    constexpr auto MatchTwo = std::string_view { "let f (x: A.U): i64 =\n    match x with\n"
                                                 "    | A.One (y, z) -> 1\n    | _ -> 2" };
    auto const sample = GENERATE_COPY(values<WrongType>({
        { "type U =\n    | One of Missing\n    | Two", Match },
        { "type U =\n    | One of Missing\n    | Two", "let f () = A.One 1" },
        { "type U =\n    | One of Missing\n    | Two", "let f (x: A.U) (y: A.U) = x == y" },
        { "type U =\n    | One of (i64, Missing)\n    | Two", MatchTwo },
        { "type U =\n    | One of (i64, Missing)\n    | Two", "let f () = A.One (1, 2)" },
        { "type U =\n    | One of list<i64, i64>\n    | Two", Match },
        { "type U =\n    | One of 'b\n    | Two", Match },
        { "type U =\n    | One of 'b\n    | Two", "let f () = A.One 1" },
        { "type U =\n    | One of i64\n    | One\n    | Two", Match },
        { "type U<'a> =\n    | One of 'a\n    | Two\ntype U =\n    | Six",
          "let f (x: A.U<i64>): i64 =\n    match x with\n    | A.One y -> y\n    | _ -> 2" },
        { "type V = V where true\ntype U =\n    | One of V\n    | Two", Match },
        { "type U = { one: Missing; two: i64 }", "let f (x: A.U) = x.one" },
        { "type U = { one: Missing; two: i64 }", "let f (x: A.U) = { x with one = 1 }" },
        { "type U = { one: Missing; two: i64 }", "let f () = { one = 1; two = 2 }" },
        { "type U = { one: i64; one: str }", "let f () = { one = 1 }" },
        { "type U = Missing where true", "let f () = A.U 1" },
        { "type U = Missing where true", "let f () = A.tryU 1" },
        { "type U = U where true", "let f () = A.U 1" },
        { "type U = U where true", "let f () = A.tryU 1" },
        { "type U = U where true", "let f (x: A.U) = x" },
    }));
    CAPTURE(sample.declaration, sample.use);
    auto const imported = exportsOf({ { .name = "A", .source = sample.declaration } });
    CHECK_THAT(typeErrorsIn(std::format("import A\n{}", sample.use), imported), Equals(""));
}

TEST_CASE("Inference: a module that is imported under two names is one module")
{
    auto const& geo = modules().at("Geo");
    auto const imported = ModuleExports { { "Geo", geo }, { "Tools.Geo", geo } };
    CHECK_THAT(lastType("import Geo\nimport Tools.Geo\nlet p = Tools.Geo.shift Geo.origin", imported),
               Equals("Geo.Point"));
    CHECK_THAT(lastType("import Geo\nimport Tools.Geo\nlet p = { x = 1; y = 2 }", imported),
               Equals("Geo.Point"));
}
