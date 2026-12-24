// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/TestInference.hpp>
#include <frontend/check/TestLowering.hpp>

/// Properties, in the file itself and from other modules, in the typed tree.
using namespace endo::frontend;
using namespace endo::frontend::testing;

namespace
{

/// A property with both halves, and what it stands for.
constexpr auto Level = std::string_view { "let mut store = 1\n"
                                          "let level with get () = store and set (v: i64) = store <- v\n" };

/// Checks that a text has some parts.
void checkParts(std::string const& text, std::vector<std::string_view> const& parts)
{
    CAPTURE(text);
    for (auto const part: parts)
    {
        CAPTURE(part);
        CHECK(text.contains(part));
    }
}

/// Lowers a source behind the property `level`.
std::string withLevel(std::string_view source)
{
    return shapeOf(std::string { Level } + std::string { source });
}

} // namespace

TEST_CASE("Lowering: a property is one or two functions")
{
    checkParts(withLevel("println level\nlevel <- 2"),
               { R"((function 1 "level" (type 2) (arity 1) (generics) (params (0 "" 1)))",
                 R"((function 2 "level.set" (type 3) (arity 1) (generics) (params (0 "v" 0)))",
                 "(captures) (notChecked) (assign (topLevel 0) (local 0)))",
                 R"((builtin "println") (typeArgs 0) (callDirect (topLevel 1) (typeArgs) (unit))))",
                 "(callDirect (topLevel 2) (typeArgs) (int 2))" });
    // The order in which they are written counts.
    checkParts(
        shapeOf("let mut s = 1\nlet x with set (v: i64) = s <- v and get () = s\nprintln x"),
        { R"((function 1 "x.set")", R"((function 2 "x")", "(callDirect (topLevel 2) (typeArgs) (unit))" });
    checkParts(shapeOf("module M =\n    let x with get () = 1\nprintln M.x"),
               { R"((function 0 "M.x")", "(callDirect (topLevel 0) (typeArgs) (unit))" });
    checkParts(shapeOf("let private x with get () = 1\nlet n = x"), { R"((function 0 "x" private)" });
}

TEST_CASE("Lowering: the use of a property is a call")
{
    // At the end of a function it is a tail call.
    checkParts(withLevel("let f () = level\nlet g (n: i64) = level <- n\nlet h () = level + 1"),
               { "(callDirect (topLevel 1) tail (typeArgs) (unit))",
                 "(callDirect (topLevel 2) tail (typeArgs) (local 0))",
                 "(callDirect (topLevel 1) (typeArgs) (unit)) (int 1))" });
    // Its value can be a function, a cell or a record.
    checkParts(shapeOf("let next with get () = fun (n: i64) -> n + 1\nlet a = next 1\nlet b = 1 |> next"),
               { "(callIndirect (callDirect (topLevel 0) (typeArgs) (unit)) (int 1))" });
    checkParts(shapeOf("let c = ref 1\nlet cell with get () = c\ncell.value <- 2\nprintln cell.value"),
               { "(writeRef (callDirect (topLevel 1) (typeArgs) (unit)) (int 2))",
                 "(readRef (callDirect (topLevel 1) (typeArgs) (unit)))" });
    checkParts(shapeOf("type P = { x: i64 }\nlet p with get () = { x = 1 }\nprintln p.x\nprintln [1].length"),
               { R"((field "x" (callDirect (topLevel 0) (typeArgs) (unit))))" });
    checkParts(shapeOf("let o with get () = Some [1]\nlet n = o?.length"),
               { "(match (callDirect (topLevel 0) (typeArgs) (unit))" });
    // A condition in it is checked there.
    checkParts(shapeOf("let x with get () =\n    assert true\n    1\nprintln x"),
               { "(unreachable (marks (0 assert)))" });
}

TEST_CASE("Lowering: properties of other modules")
{
    auto const modules = exportsOf({
        { .name = "Lib",
          .source = "let mut store = 1\n"
                    "let level with get () = store and set (v: i64) = store <- v\n"
                    "let fixed with get () = \"a\"\n"
                    "let sink with set (v: i64) = store <- v\n" },
    });
    auto const textOf = [&](std::string_view source) {
        return treeOf(source, "t.endo", endo::typedtree::FileKind::Script, modules);
    };
    auto const both = textOf("import Lib\nprintln Lib.level\nLib.level <- 2\nlet f () = Lib.level");
    checkParts(both,
               { R"((import "Lib" "level" (type )",
                 R"((import "Lib" "level.set" (type )",
                 R"((callDirect (import "Lib" "level"))",
                 R"((callDirect (import "Lib" "level.set"))" });
    checkParts(textOf("import Lib\nprintln Lib.fixed\nLib.sink <- 2"),
               { R"((callDirect (import "Lib" "fixed"))", R"((callDirect (import "Lib" "sink.set"))" });
    // The module itself has the same names.
    checkParts(treeOf(std::string { Level }, "Lib.endo", endo::typedtree::FileKind::Module),
               { R"((function 1 "level")", R"((function 2 "level.set")" });
}
