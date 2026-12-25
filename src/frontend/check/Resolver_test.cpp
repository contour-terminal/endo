// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <map>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <frontend/check/FileKind.hpp>
#include <frontend/check/ImportGraph.hpp>
#include <frontend/check/ProcessorTime_testing.hpp>
#include <frontend/check/TestProgram.hpp>
#include <frontend/check/TestResolver.hpp>
#include <frontend/syntax/TestCorpus.hpp>
#include <frontend/syntax/TestHint.hpp>

using namespace endo::frontend;
namespace typedtree = endo::typedtree;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::Equals;
using testing::errorsIn;
using testing::resolved;
using testing::targetsIn;
using testing::TestModule;

namespace
{

/// The programs with a mistake that the resolver finds, as paths below the corpus folder. The mistakes in the
/// others are found later.
constexpr auto ProgramsWithWrongNames = std::to_array<std::string_view>({
    "errors/RepeatedDefinition.endo",
    "errors/ambiguous_module.endo",
    "errors/ambiguous_name.endo",
    "errors/clause_behind_body.endo",
    "errors/command_in_function.endo",
    "errors/command_without_ampersand.endo",
    "errors/former_property.endo",
    "errors/former_type_name_in_record.endo",
    "errors/former_type_names.endo",
    "errors/import_script.endo",
    "errors/let_and_without_rec.endo",
    "errors/minus_without_spaces.endo",
    "errors/misplaced_open.endo",
    "errors/opened_name_before_definition.endo",
    "errors/private_member.endo",
    "errors/removed_function.endo",
    "errors/removed_open_csv.endo",
    "errors/removed_open_json.endo",
    "errors/removed_run_script.endo",
    "errors/repeated_parameter.endo",
    "errors/type_as_value.endo",
    "errors/type_in_function.endo",
    "errors/unknown_member.endo",
    "errors/unknown_name.endo",
    "errors/use_before_definition.endo",
    "module/inline_private_access_denied.endo",
    "module/inline_private_qualified_access_denied.endo",
    "module/open_selective_invalid_name.endo",
    "module/open_selective_private_name.endo",
});

/// A source and what the resolver makes of it.
struct Sample
{
    std::string_view source;   ///< The source.
    std::string_view expected; ///< Its targets or messages.
};

/// @return The source `count` times, with the number of the round in place of each `{0}`.
[[nodiscard]] std::string repeated(std::string_view pattern, std::size_t count)
{
    auto text = std::string {};
    for (auto const round: std::views::iota(std::size_t { 0 }, count))
        text += std::vformat(pattern, std::make_format_args(round));
    return text;
}

constexpr auto Text = std::string_view { "let trim x = x\n"
                                         "let private helper x = x\n"
                                         "type Port = i64 where self > 0\n"
                                         "type Shape =\n    | Circle of f64\n    | Dot\n"
                                         "module Inner =\n    let deep = 1\n" };

/// The modules for the tests of the places of names.
[[nodiscard]] std::vector<TestModule> placeModules()
{
    constexpr auto Size =
        std::string_view { "module Size =\n    let a = 1\n    let private p = 1\n    let Max = 1\n"
                           "type Path =\n    | Here\n    | There\n" };
    return {
        TestModule { .name = "A", .source = Size },
        TestModule { .name = "B",
                     .source = "module Size =\n    let a = 1\n    let b = 1\n"
                               "type Path =\n    | Here\n    | Away\n" },
        TestModule { .name = "C", .source = "module Size =\n    let c = 1\n" },
        TestModule { .name = "Broken", .source = "module In =\n    let rec g = )\n    and gone = 1" },
        TestModule { .name = "D", .source = "module In =\n    let gone = 1" },
        TestModule { .name = "Geo",
                     .source = "module Shape =\n    let x = 1\n"
                               "type Shape =\n    | Dot\n    | Line\n" },
        TestModule { .name = "E",
                     .source = "let Config = { port = 1 }\ntype Port = i64 where self > 0\nlet Dot = 1\n"
                               "let private hidden = 1\nmodule Tools =\n    let helper = 1\n" },
        TestModule { .name = "Tools.Text", .source = "let u = 1" },
        TestModule { .name = "P", .source = "type S =\n    | Port of i64\n" },
        TestModule { .name = "O", .source = "module Option =\n    let own = 1\n" },
        TestModule { .name = "Q", .source = "module Option =\n    let other = 1\n" },
        TestModule { .name = "R",
                     .source = "module Option =\n    let private map = 1\n    let private secret = 1\n" },
        TestModule { .name = "S", .source = "module Option =\n    let map = 1\n" },
        TestModule { .name = "V", .source = "let tryPort x = x\nlet length x = x\n" },
        TestModule { .name = "W", .source = "let private tryPort x = x\n" },
        TestModule { .name = "Both", .source = "type Port = i64 where self > 0\nlet tryPort x = x\n" },
        TestModule { .name = "Line", .source = "let line x = x\nlet pair x = x\nlet length x = x\n" },
        TestModule { .name = "Rec", .source = "type Port = { a: i64 }\n" },
        TestModule { .name = "Net", .source = "type Port = i64 where self > 1\n" },
        TestModule { .name = "Secret",
                     .source = "let x = 1\nlet private secret = 3\ntype T = i64 where self > 0\n" },
        TestModule { .name = "Tools", .source = "let t = 1\nmodule Make =\n    let m = 1\n" },
        TestModule { .name = "Tools.Text.Deep", .source = "let d = 1" },
        TestModule { .name = "G",
                     .source = "module B =\n    let x = 1\n    let i = 1\n    type T =\n        | One\n"
                               "    module C =\n        let c = 1\n" },
        TestModule { .name = "G.B",
                     .source = "let x = 1\nlet j = 1\ntype T =\n    | One\n"
                               "module C =\n    let k = 1\n" },
    };
}

} // namespace

TEST_CASE("Resolver: names refer to locals, definitions and built-in functions", "[frontend][resolver]")
{
    auto const sample = GENERATE(values<Sample>({
        // Parameters, locals and what is around them; one count for each function and one for main.
        { "let f x y = x + y\nlet z = f 1 2",
          "1:5 top 0, 1:7 local 0, 1:9 local 1, 1:13 local 0, 1:17 local 1, 2:5 top 1, 2:9 top 0" },
        { "let f = fun x -> x", "1:5 top 0, 1:13 local 0, 1:18 local 0" },
        { "for a in [1] do println a\nfor b in [2] do println b",
          "1:5 local 0, 1:17 builtin println, 1:25 local 0, 2:5 local 1, 2:17 builtin println, 2:25 local "
          "1" },
        { "let f x =\n    let y = x\n    let y = y\n    y",
          "1:5 top 0, 1:7 local 0, 2:9 local 1, 2:13 local 0, 3:9 local 2, 3:13 local 1, 4:5 local 2" },
        // Several names in one definition, and names of one's own instead of built-in ones.
        { "let (a, b) = (1, 2)\nlet map = b", "1:6 top 0, 1:9 top 1, 2:5 top 2, 2:11 top 1" },
        { "let map x = x\nlet y = map 1", "1:5 top 0, 1:9 local 0, 1:13 local 0, 2:5 top 1, 2:9 top 0" },
        { "let f args = args\nlet a = args",
          "1:5 top 0, 1:7 local 0, 1:14 local 0, 2:5 top 1, 2:9 builtin args" },
        // Recursion.
        { "let rec f x = g x\nand g x = f x",
          "1:9 top 0, 1:11 local 0, 1:15 top 1, 1:17 local 0, 2:5 top 1, 2:7 local 0, 2:11 top 0, 2:13 local "
          "0" },
        // All alternatives give the same locals.
        { "let f p =\n    match p with\n    | (Some x, _) | (_, Some x) -> x\n    | _ -> 0",
          "1:5 top 0, 1:7 local 0, 2:11 local 0, 3:8 case builtin:option.Some, 3:13 local 1, "
          "3:25 case builtin:option.Some, 3:30 local 1, 3:36 local 1" },
        // Fields without a value.
        { "let f { x; y } = { x; y }", "1:5 top 0, 1:9 local 0, 1:12 local 1, 1:20 local 0, 1:23 local 1" },
        // Conditions.
        { "let f (n: i64 where self > 0): i64\n    requires n > 1\n    ensures result == n\n  = n",
          "1:5 top 0, 1:8 local 0, 1:11 type builtin:i64, 1:21 condition self, 1:32 type builtin:i64, "
          "2:14 local 0, 3:13 condition result, 3:23 local 0, 4:5 local 0" },
        // Values with fields, of which only the first part is a name.
        { "let f x = x.y.z\nlet g x = x?.y",
          "1:5 top 0, 1:7 local 0, 1:11 local 0, 2:5 top 1, 2:7 local 0, "
          "2:11 local 0" },
        // The names in a comprehension, and those of a local function.
        { "let f xs = [for x in xs when x > 1 -> x]",
          "1:5 top 0, 1:7 local 0, 1:17 local 1, 1:22 local 0, 1:30 local 1, 1:39 local 1" },
        { "let f () =\n    let rec g x = g x\n    g 1",
          "1:5 top 0, 2:13 local 0, 2:15 local 1, 2:19 local 0, 2:21 local 1, 3:5 local 0" },
        // A property.
        { "let mut n = 1\nlet Counter with\n    get () = n\n    and set (v) = n <- v\nCounter <- Counter + 1",
          "1:9 top 0, 3:5 top 1, 3:14 top 0, 4:9 top 2, 4:14 local 0, 4:19 top 0, 4:24 local 0, 5:1 top 2, "
          "5:12 top 1" },
    }));
    CAPTURE(sample.source);
    CHECK_THAT(targetsIn(sample.source), Equals(std::string { sample.expected }));
}

TEST_CASE("Resolver: types, cases and modules", "[frontend][resolver]")
{
    auto const modules = std::vector { TestModule { .name = "Text", .source = Text } };
    auto const sample = GENERATE(values<Sample>({
        // A type can be used above its declaration, and as a function.
        { "let p (s: Shape) = f64 1\ntype Shape =\n    | Dot",
          "1:5 top 0, 1:8 local 0, 1:11 type :Shape, 1:20 type builtin:f64" },
        { "type T = | A | B\nlet x = T.A\nlet y = B", "2:5 top 0, 2:9 case :T.A, 3:5 top 1, 3:9 case :T.B" },
        { "type Port = i64 where self > 0\nlet p = tryPort 1",
          "1:6 top 0, 1:13 type builtin:i64, 1:23 local 0, 1:23 local 0, 1:23 type :Port, 1:23 type "
          "builtin:bool, "
          "2:5 top 1, 2:9 try :Port" },
        // Inline modules see what is around them, and are seen with their name.
        { "module M =\n    let private a = 1\n    let b = a\nlet c = M.b",
          "2:17 top 0, 3:9 top 1, 3:13 top 0, 4:5 top 2, 4:9 top 1" },
        { "module M =\n    let b = 1\nopen M\nlet c = b", "2:9 top 0, 4:5 top 1, 4:9 top 0" },
        { "module Option =\n    let own = 1\nlet a = Option.own\nlet b = Option.map",
          "2:9 top 0, 3:5 top 1, 3:9 top 0, 4:5 top 2, 4:9 builtin Option.map" },
        // Imported modules.
        { "import Text\nlet a = Text.trim 1\nlet b = Text.Shape.Dot\nlet c = Text.Inner.deep\nlet d = "
          "Text.Dot",
          "2:5 top 0, 2:9 import Text:trim, 3:5 top 1, 3:9 case Text:Shape.Dot, 4:5 top 2, "
          "4:9 import Text:Inner.deep, 5:5 top 3, 5:9 case Text:Shape.Dot" },
        { "import Text\nopen Text with (trim, Shape)\nlet f (x: Shape) =\n    match x with\n    | Dot -> "
          "trim 1\n"
          "    | Text.Shape.Circle _ -> 2",
          "3:5 top 0, 3:8 local 0, 3:11 type Text:Shape, 4:11 local 0, 5:7 case Text:Shape.Dot, "
          "5:14 import Text:trim, 6:7 case Text:Shape.Circle" },
        { "import Text\nlet f (x: Text.Port) = Text.trim x.y",
          "2:5 top 0, 2:8 local 0, 2:11 type Text:Port, 2:24 import Text:trim, 2:34 local 0" },
        // An own name hides an opened one, and that hides a built-in one.
        { "import Text\nopen Text\nlet trim = trim\nlet b = trim",
          "3:5 top 0, 3:12 import Text:trim, 4:5 top 1, 4:9 top 0" },
    }));
    CAPTURE(sample.source);
    CHECK_THAT(targetsIn(sample.source, modules), Equals(std::string { sample.expected }));
}

TEST_CASE("Resolver: a name that refers to nothing", "[frontend][resolver]")
{
    auto const sample = GENERATE(values<Sample>({
        { "let total = 3\nprintln totl", "2:9 unknown name 'totl' -> did you mean 'total'?\n" },
        { "println qqqqqq", "1:9 unknown name 'qqqqqq'\n" },
        { "let total = 1\nlet a = totl + totl\nlet b = totl",
          "2:9 unknown name 'totl', used 3 times -> did you mean 'total'?\n" },
        { "let n = 1\nlet a = 2\nlet b = n-a", "3:9 unknown name 'n-a' -> write n - a\n" },
        { "let f (x: Shap) = x\ntype Shape = { a: i64 }",
          "1:11 unknown type 'Shap' -> did you mean 'Shape'?\n" },
        { "let f (x: int) = x", "1:11 unknown type 'int' -> write i64\n" },
        { "let f x =\n    match x with\n    | Sme y -> y",
          "3:7 unknown case 'Sme' -> did you mean 'Some'?\n" },
        { "let x = string 1", "1:9 'string' was removed -> write toText\n" },
        { "let x = Markdown.content md\n",
          "1:9 'Markdown.content' was removed -> write it as in md.content\n1:26 unknown name 'md'\n" },
        // Order.
        { "println total\nlet total = 3",
          "1:9 'total' is defined further down -> move its definition above this line\n" },
        { "let f () =\n    let g () = h ()\n    let h () = 1\n    g ()",
          "2:16 'h' is defined further down -> move its definition above this line\n" },
        { "module M =\n    let a = b\n    let b = 1\nlet c = N.d\nmodule N =\n    let d = 1",
          "2:13 'b' is defined further down -> move its definition above this line\n"
          "4:9 'N.d' is defined further down -> move its definition above this line\n" },
        { "let f x = f x",
          "1:11 unknown name 'f' -> to use a function in its own definition, write let rec f\n" },
        { "let x = x + 1", "1:9 'x' is used in its own definition\n" },
        { "let f x = g x\nand g x = 1",
          "1:11 'g' cannot be used in the 'let' that defines it -> to let the functions use each other, "
          "write let rec\n" },
        { "let a = 1\nand b = a",
          "2:9 'a' cannot be used in the 'let' that defines it -> write a definition of its own for it, "
          "above "
          "this line\n" },
        { "let p = tryPort 1", "1:9 unknown name 'tryPort'\n" },
        { "let n (x: option<i64>) = Option.mpa x",
          "1:26 the module 'Option' has no 'mpa' -> did you mean "
          "'map'?\n" },
        { "type T =\n    | One\n    | Two\nlet x = T.Tow",
          "4:9 the type 'T' has no case 'Tow' -> did you mean 'Two'?\n" },
        { "let Now with\n    get () = 1\nNow <- 2", "3:1 the property 'Now' has no 'set'\n" },
        // A clause on the line of the definition.
        { "let g x = x\nlet f x = g x ensures result > 0\nprintln zzzzz",
          "2:15 unknown name 'ensures' -> write the clause on a line of its own, in front of the '='\n"
          "3:9 unknown name 'zzzzz'\n" },
        // After an error of the parser, the names that it skipped are no further errors.
        { "let good = )\nprintln good", "1:12 " },
    }));
    CAPTURE(sample.source);
    if (sample.expected.ends_with(' '))
    {
        auto const errors = errorsIn(sample.source);
        CHECK(std::ranges::count(errors, '\n') == 1);
        CHECK_THAT(errors, Catch::Matchers::StartsWith(std::string { sample.expected }));
    }
    else
    {
        CHECK_THAT(errorsIn(sample.source), Equals(std::string { sample.expected }));
    }
}

TEST_CASE("Resolver: commands without their '&'", "[frontend][resolver]")
{
    constexpr auto Message = std::string_view { "commands in files start with '&'" };
    auto const sample = GENERATE(values<Sample>({
        { "let f () =\n    git status", "2:5 commands in files start with '&' -> write & in front of it\n" },
        { "let f () = ls -la",
          "1:12 commands in files start with '&' -> write & in front of it; to subtract, put spaces on both "
          "sides of the '-'\n" },
        { "let f () = ls -l -a",
          "1:12 commands in files start with '&' -> write & in front of it; to subtract, put spaces on both "
          "sides of the '-'\n" },
        { "let f () = git log -n",
          "1:12 commands in files start with '&' -> write & in front of it; to subtract, put spaces on both "
          "sides of the '-'\n" },
        { "let f () = cd \"/tmp\"", "1:12 commands in files start with '&' -> write & in front of it\n" },
        // What stands behind it means something in a file.
        { "let f () = failwith \"a\"",
          "1:12 unknown name 'failwith' -> to run a program, write & in front of it\n" },
        { "let f () = signum -5",
          "1:12 unknown name 'signum' -> to run a program, write & in front of it\n" },
        { "let f x = signum x", "1:11 unknown name 'signum' -> to run a program, write & in front of it\n" },
        // Rather a mistake in a name.
        { "let total = 1\npritnln total", "2:1 unknown name 'pritnln' -> did you mean 'println'?\n" },
        { "let f n = n -zzzz", "1:14 unknown name 'zzzz'\n" },
    }));
    CAPTURE(sample.source, Message);
    CHECK_THAT(errorsIn(sample.source), Equals(std::string { sample.expected }));
}

TEST_CASE("Resolver: errors about modules", "[frontend][resolver]")
{
    auto const modules = std::vector { TestModule { .name = "Text", .source = Text },
                                       TestModule { .name = "Other", .source = "let trim x = x" } };
    auto const sample = GENERATE(values<Sample>({
        { "import Text\nlet a = Text.helper 1", "2:9 'helper' is private in the module 'Text'\n" },
        { "import Text\nopen Text\nlet a = helper 1", "3:9 'helper' is private in the module 'Text'\n" },
        { "import Text\nlet a = Text.trm 1", "2:9 the module 'Text' has no 'trm' -> did you mean 'trim'?\n" },
        { "import Text\nopen Text with (trm)",
          "2:17 the module 'Text' has no 'trm' -> did you mean 'trim'?\n" },
        { "import Text\nimport Other\nopen Text\nopen Other\nlet a = trim 1",
          "5:9 'trim' is in more than one opened module -> write Text.trim or Other.trim\n" },
        { "type T = | A | B\ntype U = | A | C\nlet x = A",
          "3:9 more than one type has a case 'A' -> write T.A or U.A\n" },
        { "open Text", "1:6 unknown module 'Text' -> write import Text first\n" },
        { "let a = Text.trim 1", "1:9 unknown module 'Text' -> write import Text first\n" },
        { "type P = i64 where slef > 0", "1:20 unknown name 'slef' -> did you mean 'self'?\n" },
        // The loader has reported the import.
        { "import Gone\nopen Gone\nlet a = Gone.x\nlet b = anything", "" },
        { "import deploy",
          "1:8 'deploy' is a script and cannot be imported -> the file of a module has a name "
          "with a capital first letter, such as Deploy.endo\n" },
        { "let f () =\n    import Text\n    1",
          "2:5 'import' cannot be used here -> move it to the top level of the file\n" },
        { "let f () =\n    type T = { a: i64 }\n    1",
          "2:5 'type' cannot be used here -> move it to the top level of the file\n" },
        { "module M =\n    import Text",
          "2:5 'import' cannot be used here -> move it to the top level of the file\n" },
    }));
    CAPTURE(sample.source);
    CHECK_THAT(errorsIn(sample.source, modules), Equals(std::string { sample.expected }));
}

TEST_CASE("Resolver: names that are given twice", "[frontend][resolver]")
{
    auto const sample = GENERATE(values<Sample>({
        { "let f x x = 1",
          "1:9 the name 'x' is given twice -> write another name, or '_' for a value that is "
          "not needed\n" },
        { "let f x = 1\nand f y = 2", "2:5 the name 'f' is given twice -> write another name\n" },
        { "type T = { a: i64; a: i64 }", "1:20 the field 'a' is given twice\n" },
        { "type T = | A | B | A", "1:20 the case 'A' is given twice\n" },
        { "type T<'a, 'a> = { x: 'a }", "1:12 the type variable 'a is given twice\n" },
        { "type T = { a: i64 }\ntype T = { b: i64 }",
          "2:6 the type 'T' is defined twice -> write another name\n" },
        { "module M =\n    let a = 1\nmodule M =\n    let b = 1",
          "3:8 the module 'M' is defined twice -> write another name\n" },
        { "let f p =\n    match p with\n    | Some x | None -> 1",
          "3:7 the alternatives of a pattern must give the same names, but not all give 'x' -> write _ in "
          "place "
          "of 'x', or a case of its own\n" },
    }));
    CAPTURE(sample.source);
    CHECK_THAT(errorsIn(sample.source), Equals(std::string { sample.expected }));
}

TEST_CASE("Resolver: a name ends with its scope", "[frontend][resolver]")
{
    // Behind its scope, `zz` is unknown; so is a name in the source of a loop that defines it.
    auto const* const source =
        GENERATE("let f p =\n    match p with\n    | zz -> 1\n    | _ -> zz",
                 "let f p =\n    let a = match p with | zz -> 1\n    zz",
                 "let f p =\n    try p with\n    | Error zz -> 1\n    | _ -> zz",
                 "let f p =\n    if p then\n        let zz = 1\n        zz\n    else zz",
                 "let f p = (fun zz -> 1) zz",
                 "let f p = (let zz = 1 in p) + zz",
                 "let f p = [for zz in p -> 1] @ zz",
                 "let f p = [for zz in zz -> 1]",
                 "let f p =\n    for zz in p do\n        println 1\n    zz",
                 "let f p =\n    for zz in zz do\n        println 1",
                 "let f zz = 1\nlet g = zz",
                 "let f p =\n    let g zz = 1\n    zz",
                 "let f (p: i64 where zz > 0) (zz: i64) = 1",
                 "let f (p: i64 where p > 0): (i64 where zz > 0) = p",
                 "let f (g: (zz: i64) -> i64) = zz",
                 "if true then\n    let zz = 1\n    println zz\nprintln zz");
    CAPTURE(source);
    auto const errors = errorsIn(source);
    CHECK_THAT(errors, ContainsSubstring("unknown name 'zz'"));
    CHECK(std::ranges::count(errors, '\n') == 1);
}

TEST_CASE("Resolver: a later definition hides an earlier one", "[frontend][resolver]")
{
    auto const sample = GENERATE(values<Sample>({
        { "let x = 1\nlet x = x\nlet y = x", "1:5 top 0, 2:5 top 1, 2:9 top 0, 3:5 top 2, 3:9 top 1" },
        { "let f x =\n    let g = fun x -> x\n    x",
          "1:5 top 0, 1:7 local 0, 2:9 local 2, 2:17 local 1, 2:22 local 1, 3:5 local 0" },
        // Nested modules see the innermost name, private ones around them too.
        { "let x = 1\nmodule M =\n    let private x = 2\n    module N =\n        let y = x",
          "1:5 top 0, 3:17 top 1, 5:13 top 2, 5:17 top 1" },
        { "module M =\n    let private x = 2\n    module N =\n        let y = M.x",
          "2:17 top 0, 4:13 top 1, 4:17 top 0" },
        // The names in a function type are for its conditions.
        { "let f (g: (n: i64) -> (i64 where self > n)) = g",
          "1:5 top 0, 1:8 local 0, 1:15 type builtin:i64, 1:24 type builtin:i64, 1:34 condition self, "
          "1:41 condition n, 1:47 local 0" },
        // Clauses of loops, and an assignment to a field.
        { "let f n =\n    while n > 0 do\n        invariant n >= 0\n        n.a <- n",
          "1:5 top 0, 1:7 local 0, 2:11 local 0, 3:19 local 0, 4:9 local 0, 4:16 local 0" },
        { "let f xs n =\n    for x in xs do\n        invariant n >= 0\n        println x",
          "1:5 top 0, 1:7 local 0, 1:10 local 1, 2:9 local 2, 2:14 local 0, 3:19 local 1, 4:9 builtin "
          "println, "
          "4:17 local 2" },
        { "let r = 1\nlet C with\n    get () = r\n    and set (v) = r <- v\nC.a <- 1\nC?.a <- 1",
          "1:5 top 0, 3:5 top 1, 3:14 top 0, 4:9 top 2, 4:14 local 0, 4:19 top 0, 4:24 local 0, 5:1 top 1, "
          "6:1 top 1" },
    }));
    CAPTURE(sample.source);
    CHECK_THAT(targetsIn(sample.source), Equals(std::string { sample.expected }));
}

TEST_CASE("Resolver: a module defines each name once", "[frontend][resolver]")
{
    constexpr auto Again = std::string_view {
        "'x' is already defined in line 1; a module defines each name once -> write another name\n"
    };
    auto const messagesFor = [](std::string_view source, typedtree::FileKind kind) {
        return testing::messages(resolved(source, {}, kind).diagnostics);
    };
    auto const* const source = GENERATE("let x = 1\nlet x = 2",
                                        "let private x = 1\nlet (a, x) = (1, 2)",
                                        "let x = 1\nlet rec x n = x n",
                                        "let x = 1\nlet x with\n    get () = 1\n    and set (v) = ()");
    CAPTURE(source);
    CHECK_THAT(messagesFor(source, typedtree::FileKind::Module), ContainsSubstring(std::string { Again }));
    CHECK(std::ranges::count(messagesFor(source, typedtree::FileKind::Module), '\n') == 1);
    CHECK(messagesFor(source, typedtree::FileKind::Script).empty());
    CHECK(messagesFor(source, typedtree::FileKind::Session).empty());
    // Two in one `let` are reported once, and names in functions and other modules are no second definition.
    CHECK_THAT(messagesFor("let x = 1\nand x = 2", typedtree::FileKind::Module),
               Equals("2:5 the name 'x' is given twice -> write another name\n"));
    CHECK(messagesFor("let x = 1\nlet f x =\n    let x = x\n    x\nmodule M =\n    let x = 1",
                      typedtree::FileKind::Module)
              .empty());
    CHECK_THAT(
        errorsIn("module M =\n    let x = 1\n    let x = 2\nlet x = 1\nlet x = 1"),
        Equals("3:9 'x' is already defined in line 2; a module defines each name once -> write another "
               "name\n"));
}

TEST_CASE("Resolver: names with several parts", "[frontend][resolver]")
{
    constexpr auto Inner = std::string_view { "module Inner =\n    let x = 1\n    let private p = 1\n"
                                              "type T =\n    | One\n    | Two\n" };
    auto const modules = std::vector {
        TestModule { .name = "Geo",
                     .source = "type Shape =\n    | Circle of f64\n    | Dot\n"
                               "module Shape =\n    let area x = x\n" },
        TestModule { .name = "A", .source = Inner },
        TestModule { .name = "B", .source = Inner },
        TestModule { .name = "Tools", .source = "let t = 1" },
        TestModule { .name = "Tools.Text", .source = "let u = 1" },
        TestModule { .name = "Broken",
                     .source =
                         "let rec f = )\nand lost = 1\nmodule In =\n    let rec g = )\n    and gone = 1" },
    };
    auto const targets = GENERATE(values<Sample>({
        // A module and a type of the same name.
        { "import Geo\nlet a = Geo.Shape.Dot\nlet b = Geo.Shape.area",
          "2:5 top 0, 2:9 case Geo:Shape.Dot, 3:5 top 1, 3:9 import Geo:Shape.area" },
        { "import Geo\nlet f x =\n    match x with\n    | Geo.Shape.Dot -> 1",
          "2:5 top 0, 2:7 local 0, 3:11 local 0, 4:7 case Geo:Shape.Dot" },
        { "import Tools\nimport Tools.Text\nlet a = Tools.t\nlet b = Tools.Text.u",
          "3:5 top 0, 3:9 import Tools:t, 4:5 top 1, 4:9 import Tools.Text:u" },
        { "import Tools.Text\nimport Tools\nlet a = Tools.t\nlet b = Tools.Text.u",
          "3:5 top 0, 3:9 import Tools:t, 4:5 top 1, 4:9 import Tools.Text:u" },
        { "import Tools\nopen Tools with (t)\nlet t = t\nlet u = t",
          "3:5 top 0, 3:9 import Tools:t, 4:5 top 1, 4:9 top 0" },
        // The same module twice is no conflict, and what an inline module opens stays in there.
        { "import A\nopen A\nopen A\nlet a = Inner.x\nlet b = One",
          "4:5 top 0, 4:9 import A:Inner.x, 5:5 top 1, 5:9 case A:T.One" },
        { "import A\nopen A with (One, T)\nlet a = One", "3:5 top 0, 3:9 case A:T.One" },
        // One's own names count before opened ones.
        { "import A\nimport B\nopen A\nopen B\nmodule Inner =\n    let x = 1\nlet a = Inner.x",
          "6:9 top 0, 7:5 top 1, 7:9 top 0" },
        { "import A\nimport B\nopen A\nopen B\ntype Inner =\n    | X\nlet a = Inner.X",
          "7:5 top 0, 7:9 case :Inner.X" },
    }));
    CAPTURE(targets.source);
    CHECK_THAT(targetsIn(targets.source, modules), Equals(std::string { targets.expected }));

    auto const errors = GENERATE(values<Sample>({
        { "import A\nimport B\nopen A\nopen B\nlet a = Inner.x",
          "5:9 'Inner' is in more than one opened module -> write A.Inner or B.Inner\n" },
        { "import A\nimport B\nopen A\nopen B\nlet a = T.One\nlet f (x: T) = x",
          "5:9 'T' is in more than one opened module, used 2 times -> write A.T or B.T\n" },
        { "import A\nopen A\nlet a = Inner.p", "3:9 'p' is private in the module 'A.Inner'\n" },
        { "import A\nopen A with (Inner)", "2:14 'A.Inner' is a module -> write open A.Inner\n" },
        { "import A\nmodule M =\n    open A\n    let a = One\nlet b = One", "5:9 unknown name 'One'\n" },
        { "open M\nlet a = b\nmodule M =\n    let b = 1",
          "1:6 'M' is defined further down -> move its definition above this line\n" },
        { "open M.N\nlet a = b\nmodule M =\n    module N =\n        let b = 1",
          "1:6 'M.N' is defined further down -> move its definition above this line\n" },
        { "module M =\n    let a = b\nlet b = 1",
          "2:13 'b' is defined further down -> move its definition above this line\n" },
        { "import Geo\nlet a = Geo.Shape 1",
          "2:9 'Geo.Shape' is a type, not a function -> it is a union, write one of its cases\n" },
        { "import A\nlet a = A?.T", "2:9 unknown name 'A'\n" },
        { "import Broken\nopen Broken\nlet a = Broken.lost\nlet b = lost\nlet c = Broken.In.gone", "" },
    }));
    CAPTURE(errors.source);
    CHECK_THAT(errorsIn(errors.source, modules), Equals(std::string { errors.expected }));
}

// One test or more for each row of the tables at NameLookup::find().
TEST_CASE("Resolver: where a name is looked for", "[frontend][resolver]")
{
    auto const modules = placeModules();
    auto const found = GENERATE(values<Sample>({
        // Places. 1: the inline modules from inside to outside, then the file; all before 2: what is opened.
        { "import A\nopen A\nmodule Size =\n    let own = 1\n    let a = 2\nlet x = Size.a",
          "4:9 top 0, 5:9 top 1, 6:5 top 2, 6:9 top 1" },
        { "module Size =\n    let a = 1\nmodule M =\n    let x = Size.a",
          "2:9 top 0, 4:9 top 1, 4:13 top 0" },
        { "module Size =\n    let a = 1\nmodule M =\n    module Size =\n        let a = 2\n    let x = "
          "Size.a",
          "2:9 top 0, 5:13 top 1, 6:9 top 2, 6:13 top 1" },
        { "import C\nmodule Size =\n    let a = 1\nmodule M =\n    open C\n    let x = Size.a",
          "3:9 top 0, 6:9 top 1, 6:13 top 0" },
        { "import E\nlet Dot = 2\nmodule M =\n    open E\n    let x = Dot",
          "2:5 top 0, 5:9 top 1, 5:13 top 0" },
        // The definition of a name is not above itself, so what is opened is found there.
        { "import E\nopen E\nlet Dot = Dot", "3:5 top 0, 3:11 import E:Dot" },
        { "import E\nopen E\nlet f () =\n    let Dot = Dot\n    Dot",
          "3:5 top 0, 4:9 local 0, 4:15 import E:Dot, 5:5 local 0" },
        // That there is one more definition further down does not matter.
        { "import Line\nopen Line\nlet line = line 1\nlet line = line + 1",
          "3:5 top 0, 3:12 import Line:line, 4:5 top 1, 4:12 top 0" },
        { "import Line\nopen Line\nlet f () =\n    let line = line 1\n    let line = line + 1\n    line",
          "3:5 top 0, 4:9 local 0, 4:16 import Line:line, 5:9 local 1, 5:16 local 0, 6:5 local 1" },
        // A name inside a definition hides that of its partner.
        { "let f x =\n    let g = x\n    g\nand g x = x",
          "1:5 top 0, 1:7 local 0, 2:9 local 1, 2:13 local 0, 3:5 local 1, 4:5 top 1, 4:7 local 0, "
          "4:11 local 0" },
        { "let f g = g\nand g x = x",
          "1:5 top 0, 1:7 local 0, 1:11 local 0, 2:5 top 1, 2:7 local 0, 2:11 local 0" },
        // What the file defines above the place counts, whatever is further down.
        { "let Dot = 1\nmodule M =\n    let a = Dot\n    let Dot = 2",
          "1:5 top 0, 3:9 top 1, 3:13 top 0, 4:9 top 2" },
        { "import V\nopen V\nlet f length =\n    let a = length\n    let length = 2\n    a",
          "3:5 top 0, 3:7 local 0, 4:9 local 1, 4:13 local 0, 5:9 local 2, 6:5 local 1" },
        // A built-in name is found above a definition of the same name.
        { "let a = length\nlet length = 3", "1:5 top 0, 1:9 builtin length, 2:5 top 1" },
        { "let f () =\n    let a = length\n    let length = 3\n    a",
          "1:5 top 0, 2:9 local 0, 2:13 builtin length, 3:9 local 1, 4:5 local 0" },
        { "let a = Option.map\nlet Option = 3", "1:5 top 0, 1:9 builtin Option.map, 2:5 top 1" },
        // 2 before 3.
        { "import A\nopen A\nlet x = Size.a", "3:5 top 0, 3:9 import A:Size.a" },
        // Names. 1: a value or case before a type, also if the type is one's own.
        { "import E\nopen E\ntype Dot = { a: i64 }\nlet x = Dot",
          "3:17 type builtin:i64, 4:5 top 0, 4:9 import E:Dot" },
        { "type length = { a: i64 }\nlet x = length",
          "1:20 type builtin:i64, 2:5 top 0, 2:9 builtin length" },
        { "import E\nopen E\nlet x = Port 1", "3:5 top 0, 3:9 type E:Port" },
        // A type that can be called counts like a value, so the innermost place decides.
        { "import P\nopen P\ntype Port = i64 where self > 0\nlet x = Port 1",
          "3:6 top 0, 3:13 type builtin:i64, 3:23 local 0, 3:23 local 0, 3:23 type :Port, 3:23 type "
          "builtin:bool, "
          "4:5 top 1, 4:9 type :Port" },
        { "import E\nopen E\ntype S =\n    | Port of i64\nlet x = Port 1",
          "4:15 type builtin:i64, 5:5 top 0, 5:9 case :S.Port" },
        { "import P\nopen P\ntype Port = { a: i64 }\nlet x = Port 1",
          "3:18 type builtin:i64, 4:5 top 0, 4:9 case P:S.Port" },
        // `tryPort` belongs to the type `Port`, and is found like it.
        { "import V\nopen V\ntype Port = i64 where self > 0\nlet x = tryPort 1",
          "3:6 top 0, 3:13 type builtin:i64, 3:23 local 0, 3:23 local 0, 3:23 type :Port, 3:23 type "
          "builtin:bool, "
          "4:5 top 1, 4:9 try :Port" },
        { "import W\nopen W\ntype Port = i64 where self > 0\nlet x = tryPort 1",
          "3:6 top 0, 3:13 type builtin:i64, 3:23 local 0, 3:23 local 0, 3:23 type :Port, 3:23 type "
          "builtin:bool, "
          "4:5 top 1, 4:9 try :Port" },
        { "import E\nopen E\nlet x = tryPort 1", "3:5 top 0, 3:9 try E:Port" },
        { "import E\nopen E with (Port)\nlet x = tryPort 1", "3:5 top 0, 3:9 try E:Port" },
        // With its module in front it is clear, whatever is opened.
        { "import E\nimport Net\nopen E\nopen Net\nlet x = E.tryPort 1", "5:5 top 0, 5:9 try E:Port" },
        { "import E\nimport Net\nimport Rec\nopen Net\nopen Rec\nlet x = E.tryPort 1",
          "6:5 top 0, 6:9 try E:Port" },
        { "import E\nopen E\nlet tryPort = 1\nlet x = tryPort", "3:5 top 0, 4:5 top 1, 4:9 top 0" },
        { "let tryPort x = x\nmodule M =\n    type Port = i64 where self > 0\n    let x = tryPort 1",
          "1:5 top 0, 1:13 local 0, 1:17 local 0, 3:10 top 1, 3:17 type builtin:i64, 3:27 local 0, "
          "3:27 local 0, 3:27 type :M.Port, 3:27 type builtin:bool, 4:9 top 2, 4:13 try :M.Port" },
        { "import Both\nlet x = Both.tryPort 1", "2:5 top 0, 2:9 import Both:tryPort" },
        // 2: a case or type of its kind.
        { "import A\nopen A\nlet Here = 1\nlet f x =\n    match x with\n    | Here -> 1",
          "3:5 top 0, 4:5 top 1, 4:7 local 0, 5:11 local 0, 6:7 case A:Path.Here" },
        // 3: a local or value, with fields, before a module, and that before a type.
        { "let f s = s.a", "1:5 top 0, 1:7 local 0, 1:11 local 0" },
        { "module Size =\n    let a = 1\nlet Size = { a = 1 }\nlet x = Size.a",
          "2:9 top 0, 3:5 top 1, 4:5 top 2, 4:9 top 1" },
        { "import E\nopen E\nlet x = Config.port", "3:5 top 0, 3:9 import E:Config" },
        { "module T =\n    let a = 1\ntype T =\n    | One\nlet x = T.a\nlet y = T.One",
          "2:9 top 0, 5:5 top 1, 5:9 top 0, 6:5 top 2, 6:9 case :T.One" },
        { "import Geo\nlet x = Geo.Shape.Line", "2:5 top 0, 2:9 case Geo:Shape.Line" },
        { "import Geo\nopen Geo\nlet x = Shape.Line\nlet y = Shape.x",
          "3:5 top 0, 3:9 case Geo:Shape.Line, 4:5 top 1, 4:9 import Geo:Shape.x" },
        { "import A\nopen A\ntype Size =\n    | X\nlet x = Size.X", "5:5 top 0, 5:9 case :Size.X" },
        // A value does not count in the name of a type.
        { "import Geo\nopen Geo\nlet Shape = 1\nlet f x =\n    match x with\n    | Shape.Dot -> 1",
          "3:5 top 0, 4:5 top 1, 4:7 local 0, 5:11 local 0, 6:7 case Geo:Shape.Dot" },
        { "import Geo\nopen Geo\nlet f x =\n    match x with\n    | Shape.Dot -> 1\nlet Shape = 1",
          "3:5 top 0, 3:7 local 0, 4:11 local 0, 5:7 case Geo:Shape.Dot, 6:5 top 1" },
        // The exception: what the first place lacks can come from a built-in module.
        { "module Option =\n    let map f x = Option.map f x",
          "2:9 top 0, 2:13 local 0, 2:15 local 1, 2:19 builtin Option.map, 2:30 local 0, 2:32 local 1" },
        { "type Size = { a: i64 }\nlet x = Size.fromBytes",
          "1:18 type builtin:i64, 2:5 top 0, 2:9 builtin Size.fromBytes" },
        { "import A\nopen A\nlet y = Size.fromBytes", "3:5 top 0, 3:9 builtin Size.fromBytes" },
        { "import O\nimport Q\nopen O\nopen Q\nlet x = Option.map", "5:5 top 0, 5:9 builtin Option.map" },
        { "import R\nopen R\nlet x = Option.map", "3:5 top 0, 3:9 builtin Option.map" },
        { "import R\nimport O\nopen R\nopen O\nlet x = Option.map", "5:5 top 0, 5:9 builtin Option.map" },
        // `import Tools.Text` defines no `Tools`.
        { "import E\nimport Tools.Text\nopen E\nlet x = Tools.helper\nlet y = Tools.Text.u",
          "4:5 top 0, 4:9 import E:Tools.helper, 5:5 top 1, 5:9 import Tools.Text:u" },
        { "import Tools.Text\nmodule Tools =\n    let own = 1\nlet x = Tools.own\nlet y = Tools.Text.u",
          "3:9 top 0, 4:5 top 1, 4:9 top 0, 5:5 top 2, 5:9 import Tools.Text:u" },
        { "import Tools.Text.Deep\nmodule Tools =\n    module Text =\n        let own = 1\nlet x = "
          "Tools.Text.own\nlet y = Tools.Text.Deep.d",
          "4:13 top 0, 5:5 top 1, 5:9 top 0, 6:5 top 2, 6:9 import Tools.Text.Deep:d" },
        // An inline module and a file of the same name both count.
        { "import G\nimport G.B\nlet x = G.B.i\nlet y = G.B.j",
          "3:5 top 0, 3:9 import G:B.i, 4:5 top 1, 4:9 import G.B:j" },
        { "import G.B\nimport G\nopen G.B\nlet x = i\nlet y = j",
          "4:5 top 0, 4:9 import G:B.i, 5:5 top 1, 5:9 import G.B:j" },
        { "import G\nimport G.B\nopen G\nlet x = B.x", "4:5 top 0, 4:9 import G:B.x" },
    }));
    CAPTURE(found.source);
    CHECK_THAT(targetsIn(found.source, modules), Equals(std::string { found.expected }));
}

TEST_CASE("Resolver: a name that its place does not have", "[frontend][resolver]")
{
    auto const modules = placeModules();
    auto const failed = GENERATE(values<Sample>({
        // Two opened modules that define the name, whatever each has in it.
        { "import A\nimport B\nopen A\nopen B\nlet x = Size.a",
          "5:9 'Size' is in more than one opened module -> write A.Size or B.Size\n" },
        { "import A\nimport B\nopen A\nopen B\nlet x = Size.b",
          "5:9 'Size' is in more than one opened module -> write A.Size or B.Size\n" },
        { "import A\nimport B\nopen A\nopen B\nlet x = Path.Away",
          "5:9 'Path' is in more than one opened module -> write A.Path or B.Path\n" },
        { "import E\nimport Geo\nopen E\nopen Geo\nlet x = Dot",
          "5:9 'Dot' is in more than one opened module -> write E.Dot or Geo.Shape.Dot\n" },
        { "import E\nimport C\nopen C\nmodule M =\n    open A\n    let x = Size.c\nimport A",
          "6:13 'Size' is in more than one opened module -> write A.Size or C.Size\n" },
        { "import Broken\nimport D\nopen Broken\nopen D\nlet x = In.gone", "" },
        { "import V\nimport E\nopen V\nopen E\nlet x = tryPort 1",
          "5:9 'tryPort' is in more than one opened module -> write V.tryPort or E.tryPort\n" },
        // The function of a type is as unclear as the type.
        { "import E\nimport Rec\nopen E\nopen Rec\nlet x = tryPort 1",
          "5:9 'Port' is in more than one opened module -> write E.tryPort\n" },
        { "import E\nimport Rec\nopen E\nopen Rec\nlet x = Port 1",
          "5:9 'Port' is in more than one opened module -> write E.Port or Rec.Port\n" },
        { "import R\nimport S\nopen R\nopen S\nlet x = Option.map",
          "5:9 'Option' is in more than one opened module -> write R.Option or S.Option\n" },
        // An inline module and a file of the same name that both define it.
        { "import G\nimport G.B\nlet x = G.B.x",
          "3:9 'x' is defined in G.endo and in G/B.endo -> rename one of them\n" },
        { "import G.B\nimport G\nlet x = G.B.x",
          "3:9 'x' is defined in G.endo and in G/B.endo -> rename one of them\n" },
        { "import G\nimport G.B\nlet f (x: G.B.T) = 1",
          "3:11 'T' is defined in G.endo and in G/B.endo -> rename one of them\n" },
        { "import G\nimport G.B\nlet x = G.B.T.One",
          "3:9 'One' is defined in G.endo and in G/B.endo -> rename one of them\n" },
        { "import G\nimport G.B\nopen G.B\nlet y = x",
          "4:9 'x' is defined in G.endo and in G/B.endo -> rename one of them\n" },
        { "import G.B\nmodule G =\n    module B =\n        let x = 1\nlet y = G.B.x",
          "3:12 the module 'G.B' has the name of the imported file G/B.endo -> write another name\n" },
        { "import G\nimport G.B\nopen G.B.C\nlet y = c",
          "3:6 'C' is defined in G.endo and in G/B.endo -> rename one of them\n" },
        // The file E/Tools.endo cannot be loaded, so it could have the name.
        { "import E\nimport E.Tools\nlet x = E.Tools.zz", "" },
        { "import E\nimport E.Tools\nopen E.Tools with (zz)\nlet x = zz", "" },
        // A misplaced 'open' is the only error, whichever of the two has the name.
        { "import G\nimport G.B\nlet f () =\n    open G.B\n    i + j",
          "4:5 'open' cannot be used here -> move it to the top level of the file\n" },
        // The other definitions of a 'let' without 'rec', whatever else has the name.
        { "import Line\nopen Line\nlet f x = pair x\nand pair x = x",
          "3:11 'pair' cannot be used in the 'let' that defines it -> to let the functions use each other, "
          "write let rec\n" },
        { "import Line\nopen Line\nlet h () =\n    let f x = pair x\n    and pair x = x\n    f 1",
          "4:15 'pair' cannot be used in the 'let' that defines it -> to let the functions use each other, "
          "write let rec\n" },
        { "let f x = length x\nand length x = 1",
          "1:11 'length' cannot be used in the 'let' that defines it -> to let the functions use each other, "
          "write let rec\n" },
        { "let g x = x\nlet f x = g x\nand g x = f x",
          "2:11 'g' cannot be used in the 'let' that defines it -> to let the functions use each other, "
          "write let rec\n3:11 'f' cannot be used in the 'let' that defines it -> to let the functions use "
          "each other, write let rec\n" },
        { "let h g =\n    let f x = g x\n    and g x = x\n    f 1",
          "2:15 'g' cannot be used in the 'let' that defines it -> to let the functions use each other, "
          "write let rec\n" },
        { "import Line\nopen Line\nlet f x =\n    let pair = pair x\n    pair\nand pair x = x",
          "4:16 'pair' cannot be used in the 'let' that defines it -> to let the functions use each other, "
          "write let rec\n" },
        // A definition inside another one of the same name is one further down.
        { "import Line\nopen Line\nlet line x =\n    let a = line x\n    let line = a\n    line",
          "4:13 'line' is defined further down -> move its definition above this line\n" },
        { "import Line\nopen Line\nlet f () =\n    let g () =\n        let line = 1\n        line\n"
          "    let a = line g\n    let line = 3\n    a",
          "7:13 'line' is defined further down -> move its definition above this line\n" },
        { "import Line\nopen Line\nlet f () =\n    let g () =\n        let line = line 1\n        line\n"
          "    let line = 3\n    g",
          "5:20 'line' is defined further down -> move its definition above this line\n" },
        { "import Line\nopen Line\nlet f () =\n    let a = let line = line 1 in line\n    let line = 3\n    "
          "a",
          "4:24 'line' is defined further down -> move its definition above this line\n" },
        { "import Line\nopen Line\nmodule M =\n    let line = line 1\nlet line = 2",
          "4:16 'line' is defined further down -> move its definition above this line\n" },
        // A module with the name of an imported file is the only error, whatever is used of either.
        { "import Secret\nmodule Secret =\n    let b = secret\nlet a = Secret.x\nlet c = Secret.b",
          "2:8 the module 'Secret' has the name of the imported file Secret.endo -> write another name\n" },
        { "import Secret\nlet a = Secret.x\nopen Secret\nmodule Secret =\n    let x = 1\nlet b = Secret.x",
          "4:8 the module 'Secret' has the name of the imported file Secret.endo -> write another name\n" },
        { "module Secret =\n    type T = i64 where self > 0\nimport Secret\nlet f (x: Secret.T) = 1",
          "1:8 the module 'Secret' has the name of the imported file Secret.endo -> write another name\n" },
        { "import G\nimport G.B\nmodule G =\n    module B =\n        let x = 1\nlet y = G.B.x",
          "3:8 the module 'G' has the name of the imported file G.endo -> write another name\n" },
        { "import Gone\nmodule Gone =\n    let x = 1",
          "2:8 the module 'Gone' has the name of the imported file Gone.endo -> write another name\n" },
        // What the file or the block defines further down hides what is opened.
        { "import E\nopen E\nlet f () = Dot\nlet Dot = 3",
          "3:12 'Dot' is defined further down -> move its definition above this line\n" },
        { "import E\nopen E\nlet a = Config.port\nlet Config = { port = 2 }",
          "3:9 'Config' is defined further down -> move its definition above this line\n" },
        { "import E\nopen E\nlet a = Port 1\nlet Port = 3",
          "3:9 'Port' is defined further down -> move its definition above this line\n" },
        { "import E\nopen E\nlet a = tryPort 1\nlet tryPort = 3",
          "3:9 'tryPort' is defined further down -> move its definition above this line\n" },
        { "import V\nopen V\nlet a = length\nlet length = 3",
          "3:9 'length' is defined further down -> move its definition above this line\n" },
        { "import E\nopen E\nmodule M =\n    let a = Dot\nlet Dot = 3",
          "4:13 'Dot' is defined further down -> move its definition above this line\n" },
        { "import E\nopen E\nlet f () =\n    let a = Dot\n    let Dot = 3\n    a",
          "4:13 'Dot' is defined further down -> move its definition above this line\n" },
        { "import E\nopen E\nlet f () =\n    let a = fun () -> Config.port\n    let Config = 3\n    a",
          "4:23 'Config' is defined further down -> move its definition above this line\n" },
        { "import Geo\nopen Geo\nlet a = Shape\nlet Shape = 3",
          "3:9 'Shape' is defined further down -> move its definition above this line\n" },
        { "type Port = i64 where self > 0\nlet a = tryPort 1\nlet tryPort = 3",
          "2:9 'tryPort' is defined further down -> move its definition above this line\n" },
        // What the first place lacks, hides or defines later never comes from an opened module,
        { "import E\nopen E\nmodule Config =\n    let host = 1\nlet x = Config.port",
          "5:9 the module 'Config' has no 'port'\n" },
        { "import E\nopen E\ntype Port = { a: i64 }\nlet x = Port 1",
          "4:9 'Port' is a type, not a function -> it is a record, write its fields in braces\n" },
        { "import E\nopen E\ntype Port = { a: i64 }\nlet x = tryPort 1", "4:9 unknown name 'tryPort'\n" },
        { "import A\nopen A\ntype Size = { a: i64 }\nlet x = Size.Max",
          "4:9 the type 'Size' has no case 'Max'\n" },
        { "import A\nopen A\ntype Size = { a: i64 }\nlet x = Size.a", "4:9 the type 'Size' has no 'a'\n" },
        { "import A\nopen A\nmodule Size =\n    let private a = 1\nlet x = Size.a",
          "5:9 'a' is private in the module 'Size'\n" },
        { "import A\nopen A\nlet x = Size.a\nmodule Size =\n    let a = 1",
          "3:9 'Size.a' is defined further down -> move its definition above this line\n" },
        { "import A\nopen A\ntype Path =\n    | Home\nlet x = Path.There",
          "5:9 the type 'Path' has no case 'There'\n" },
        // nor from a module of the same name further out,
        { "module Size =\n    let a = 1\nmodule M =\n    module Size =\n        let b = 1\n    let x = "
          "Size.a",
          "6:13 the module 'M.Size' has no 'a'\n" },
        // nor from a built-in one, unless it is missing altogether.
        { "module Option =\n    let private map = 1\nlet b = Option.map",
          "3:9 'map' is private in the module 'Option'\n" },
        { "let a = Option.map\nmodule Option =\n    let map = 1",
          "1:9 'Option.map' is defined further down -> move its definition above this line\n" },
        { "module Option =\n    let one = 1\nlet x = Option.zzz", "3:9 the module 'Option' has no 'zzz'\n" },
        { "module M =\n    let f x = M.f x",
          "2:15 unknown name 'f' -> to use a function in its own definition, write let rec f\n" },
        // `import Tools.Text` defines no `Tools`.
        { "import Tools.Text\nlet x = Tools.zzz",
          "2:9 unknown module 'Tools' -> write import Tools first\n" },
        { "import Tools\nimport Tools.Text\nopen Tools\nlet x = Text.u",
          "4:9 unknown module 'Text' -> write import Text first\n" },
        { "import Tools.Text\nimport Tools\nopen Tools\nlet x = Text.u",
          "4:9 unknown module 'Text' -> write import Text first\n" },
        { "import Tools.Text.Deep\nimport Tools\nopen Tools\nlet x = Text.Deep.d",
          "4:9 unknown module 'Text.Deep' -> write import Text.Deep first\n" },
        { "import Tools.Text\nmodule Tools =\n    let x = Text.u",
          "3:13 unknown module 'Text' -> write import Text first\n" },
        { "import Tools.Text\nopen Tools", "2:6 unknown module 'Tools' -> write import Tools first\n" },
        { "import E\nopen E\nlet x = hidden", "3:9 'hidden' is private in the module 'E'\n" },
        { "import W\nopen W\nlet x = tryPort 1", "3:9 'tryPort' is private in the module 'W'\n" },
        { "import R\nopen R\nlet x = Option.secret", "3:9 'secret' is private in the module 'R.Option'\n" },
    }));
    CAPTURE(failed.source);
    CHECK_THAT(errorsIn(failed.source, modules), Equals(std::string { failed.expected }));
}

TEST_CASE("Resolver: the names that a hint suggests for an unclear one are accepted", "[frontend][resolver]")
{
    /// A program with `{}` in place of the unclear name.
    struct Unclear
    {
        std::string_view program;
        std::string_view name;
        std::vector<std::string_view> suggested;
    };

    auto const modules = placeModules();
    auto const unclear = GENERATE(values<Unclear>({
        { "import E\nimport Both\nopen E\nopen Both\nlet x = {} 1",
          "tryPort",
          { "E.tryPort", "Both.tryPort" } },
        { "import E\nimport Net\nopen E\nopen Net\nlet x = {} 1", "tryPort", { "E.tryPort", "Net.tryPort" } },
        { "import E\nimport Net\nopen E\nopen Net\nlet x = {} 1", "Port", { "E.Port", "Net.Port" } },
        { "import E\nimport Net\nopen E\nopen Net\nlet f (x: {}) = 1", "Port", { "E.Port", "Net.Port" } },
        { "import E\nimport Rec\nopen E\nopen Rec\nlet x = {} 1", "tryPort", { "E.tryPort" } },
        { "import E\nimport Rec\nopen Rec\nopen E\nlet x = {} 1", "tryPort", { "E.tryPort" } },
        { "import E\nimport V\nopen E\nopen V\nlet x = {} 1", "tryPort", { "E.tryPort", "V.tryPort" } },
        { "import A\nimport B\nopen A\nopen B\nlet x = {}.a", "Size", { "A.Size", "B.Size" } },
        { "import E\nimport Geo\nopen E\nopen Geo\nlet x = {}", "Dot", { "E.Dot", "Geo.Shape.Dot" } },
    }));
    auto const with = [&](std::string_view name) {
        return errorsIn(std::vformat(unclear.program, std::make_format_args(name)), modules);
    };
    CAPTURE(unclear.program, unclear.name);
    auto hint = std::string { "-> write " };
    for (auto const& name: unclear.suggested)
        hint += std::format("{}{}", name == unclear.suggested.front() ? "" : " or ", name);
    CHECK_THAT(with(unclear.name), ContainsSubstring(hint + "\n"));
    for (auto const& name: unclear.suggested)
    {
        CAPTURE(name);
        CHECK_THAT(with(name), Equals(""));
    }
}

TEST_CASE("Resolver: what a module tells about its names", "[frontend][resolver]")
{
    constexpr auto Things = std::string_view {
        "type Rec = { a: i64 }\ntype Shape =\n    | Dot\ntype Port = i64 where self > 0\n"
        "type env = { b: i64 }\ntype Vec<'a, 'n: i64> = { items: list<'a> }\nlet size = 3\n"
        "let Level with\n    get () = 1\nlet Sink with\n    set (x: i64) = ()\n"
        "let Both with\n    get () = 1\n    and set (x: i64) = ()\nlet cell = ref 1\n"
    };
    auto const modules = std::vector { TestModule { .name = "Text", .source = Things } };
    auto const found = GENERATE(values<Sample>({
        { "import Text\nlet a = Text.Port 1\nlet b = Text.tryPort 1",
          "2:5 top 0, 2:9 type Text:Port, 3:5 top 1, 3:9 try Text:Port" },
        // An opened record does not hide a function.
        { "import Text\nopen Text\nlet a = env", "3:5 top 0, 3:9 builtin env" },
        // The declaration says which arguments are values, also if there is a type of that name.
        { "import Text\ntype size = { a: i64 }\nlet size = 4\nlet f (v: Text.Vec<size, size>) = 1",
          "2:18 type builtin:i64, 3:5 top 0, 4:5 top 1, 4:8 local 0, 4:11 type Text:Vec, 4:20 type :size, "
          "4:26 top 0" },
        { "import Text\nText.Both <- Text.Both", "2:1 import Text:Both, 2:14 import Text:Both" },
        { "import Text\nText.Sink <- Text.Level", "2:1 import Text:Sink, 2:14 import Text:Level" },
        { "import Text\nText.cell <- 2", "2:1 import Text:cell" },
        { "println args", "1:1 builtin println, 1:9 builtin args" },
    }));
    CAPTURE(found.source);
    CHECK_THAT(targetsIn(found.source, modules), Equals(std::string { found.expected }));
}

TEST_CASE("Resolver: wrong uses of the names of a module", "[frontend][resolver]")
{
    auto const modules = std::vector { TestModule {
        .name = "Text",
        .source = "type Rec = { a: i64 }\ntype Shape =\n    | Dot\nlet Level with\n    get () = 1\n"
                  "let Sink with\n    set (x: i64) = ()\n" } };
    auto const failed = GENERATE(values<Sample>({
        { "import Text\nlet a = Text.Rec 1",
          "2:9 'Text.Rec' is a type, not a function -> it is a record, write its fields in braces\n" },
        { "import Text\nlet a = Text.tryRec 1", "2:9 the module 'Text' has no 'tryRec'\n" },
        { "import Text\nopen Text\nlet a = Shape 1",
          "3:9 'Shape' is a type, not a function -> it is a union, write one of its cases\n" },
        { "import Text\nText.Level <- 2", "2:1 the property 'Text.Level' has no 'set'\n" },
        { "import Text\nopen Text\nlet a = Sink", "3:9 the property 'Text.Sink' has no 'get'\n" },
    }));
    CAPTURE(failed.source);
    CHECK_THAT(errorsIn(failed.source, modules), Equals(std::string { failed.expected }));

    auto const inModule =
        resolved("let f x = args\nlet g args = args\nlet h = 1", {}, typedtree::FileKind::Module);
    CHECK_THAT(testing::messages(inModule.diagnostics),
               Equals("1:11 only a script has 'args' -> pass it as a parameter\n"));
    CHECK(resolved("println args", {}, typedtree::FileKind::Session).diagnostics.empty());
}

TEST_CASE("Resolver: a file that is imported under two names", "[frontend][resolver]")
{
    auto const shared = std::make_shared<ModuleInterface const>(interfaceOf(
        resolved("let trim x = x\ntype T =\n    | One\nmodule Inner =\n    module Deep =\n        let d = 1",
                 {},
                 typedtree::FileKind::Module)
            .file,
        "Tools.Text"));
    auto const imported = ModuleExports { { "Text", shared }, { "Tools.Text", shared } };
    auto const errorsWith = [&](std::string_view opens) {
        auto diagnostics = Diagnostics { "t.endo" };
        auto file =
            syntax::parse(std::format("import Text\nimport Tools.Text\n{}let a = trim One\nlet b (x: T) = "
                                      "T.One\nlet c = Inner.Deep.d\nopen Inner\nlet e = Deep.d\n",
                                      opens),
                          "t.endo",
                          diagnostics);
        std::ignore = resolve(
            std::move(file), typedtree::FileKind::Script, Catalogue::builtIn(), imported, diagnostics);
        return testing::messages({ diagnostics.all().begin(), diagnostics.all().end() });
    };
    CHECK(errorsWith("open Text\nopen Tools.Text\n").empty());
    CHECK(errorsWith("open Text\nopen Tools.Text with (trim, T)\n").empty());
    CHECK(errorsWith("open Text\nopen Text.Inner\nopen Tools.Text.Inner\n").empty());
}

TEST_CASE("Resolver: a parameter in the condition of its own type", "[frontend][resolver]")
{
    auto const sample = GENERATE(values<Sample>({
        { "let f (i: i64 where i >= 0) = i",
          "1:5 top 0, 1:8 local 0, 1:11 type builtin:i64, 1:21 local 0, 1:31 local 0" },
        // It hides an outer name, and the parameters in front of it are known as well.
        { "let i = 1\nlet f n (i: i64 where i < n) = i",
          "1:5 top 0, 2:5 top 1, 2:7 local 0, 2:10 local 1, 2:13 type builtin:i64, 2:23 local 1, "
          "2:27 local 0, 2:32 local 1" },
        { "let f = fun (i: i64 where i >= 0) -> i",
          "1:5 top 0, 1:14 local 0, 1:17 type builtin:i64, 1:27 local 0, 1:38 local 0" },
        // A name inside the condition hides that of the parameter.
        { "let g x = x\nlet f (i: i64 where g (fun (i: i64): (i64 where self > i) -> i)) = 1",
          "1:5 top 0, 1:7 local 0, 1:11 local 0, 2:5 top 1, 2:8 local 0, 2:11 type builtin:i64, 2:21 top 0, "
          "2:29 local 1, 2:32 type builtin:i64, 2:39 type builtin:i64, 2:49 condition self, 2:56 local 1, "
          "2:62 local 1" },
        { "let g (h: (i: i64 where i >= 0) -> i64) = h",
          // The condition is a function of its own, see liftConditions().
          "1:5 top 1, 1:8 local 0, 1:11 local 0, 1:11 top 0, 1:15 type builtin:i64, 1:15 type builtin:i64, "
          "1:25 local 0, 1:25 type builtin:bool, 1:36 type builtin:i64, 1:43 local 0" },
    }));
    CAPTURE(sample.source);
    CHECK_THAT(targetsIn(sample.source), Equals(std::string { sample.expected }));
}

TEST_CASE("Resolver: a name as a value argument of a type", "[frontend][resolver]")
{
    constexpr auto Vec = std::string_view { "type Vec<'a, 'n: i64> = { items: list<'a> }\nlet size = 3\n" };
    auto const modules = std::vector { TestModule { .name = "Math", .source = Vec } };
    auto const found = GENERATE(values<Sample>({
        { "let f (n: i64) (v: Vec<i64, n>) = 1",
          "3:5 top 1, 3:8 local 0, 3:11 type builtin:i64, 3:17 local 1, 3:20 type :Vec, 3:24 type "
          "builtin:i64, "
          "3:29 local 0" },
        { "let f (v: Vec<i64, size>) = 1",
          "3:5 top 1, 3:8 local 0, 3:11 type :Vec, 3:15 type builtin:i64, 3:20 top 0" },
        // The own name of a parameter is known in the conditions of its type only.
        { "let f (size: Vec<i64, size>) = size",
          "3:5 top 1, 3:8 local 0, 3:14 type :Vec, 3:18 type builtin:i64, 3:23 top 0, 3:32 local 0" },
        { "let f (size: Vec<(i64 where size > 0), size>) = 1",
          "3:19 type builtin:i64, 3:29 condition size, 3:40 top 0" },
        // The place in the declaration decides, also if there is a type of that name.
        { "type size = { a: i64 }\nlet f (v: Vec<size, size>) = 1",
          "3:18 type builtin:i64, 4:5 top 1, 4:8 local 0, 4:11 type :Vec, 4:15 type :size, 4:21 top 0" },
        { "import Math\nlet f (v: Math.Vec<i64, Math.size>) = 1",
          "4:5 top 1, 4:8 local 0, 4:11 type Math:Vec, 4:20 type builtin:i64, 4:25 import Math:size" },
    }));
    CAPTURE(found.source);
    CHECK_THAT(targetsIn(std::string { Vec } + std::string { found.source }, modules),
               ContainsSubstring(std::string { found.expected }));

    auto const failed = GENERATE(values<Sample>({
        { "let f (v: Vec<i64, siez>) = 1", "3:20 unknown name 'siez' -> did you mean 'size'?\n" },
        { "let f (v: Vec<size, 3>) = 1", "3:15 unknown type 'size' -> did you mean 'Size'?\n" },
        { "let f (v: list<size>) = 1", "3:16 unknown type 'size' -> did you mean 'Size'?\n" },
        { "let f (v: Vce<i64, size>) = 1", "3:11 unknown type 'Vce' -> did you mean 'Vec'?\n" },
    }));
    CAPTURE(failed.source);
    CHECK_THAT(errorsIn(std::string { Vec } + std::string { failed.source }),
               Equals(std::string { failed.expected }));
}

TEST_CASE("Resolver: many modules are open", "[frontend][resolver]")
{
    auto const source =
        repeated("module M{0} =\n    let v{0} = 1\n    let private p{0} = 1\nopen M{0}\n", 12);
    CHECK(errorsIn(source + "println (v0 + v11)").empty());
    // Each opened one has a module `In`: an error, also if only the last has the member.
    auto const inner = repeated("module M{0} =\n    module In =\n        let w{0} = 1\nopen M{0}\n", 14);
    CHECK_THAT(errorsIn(inner + "println In.w13"),
               ContainsSubstring("'In' is in more than one opened module"));
    CHECK_THAT(errorsIn(source + "println p11"), ContainsSubstring("'p11' is private in the module 'M11'"));
    CHECK_THAT(errorsIn(source + "module Last =\n    let v0 = 2\nopen Last\nprintln v0"),
               ContainsSubstring("'v0' is in more than one opened module"));
}

TEST_CASE("Resolver: one mistake gives one error", "[frontend][resolver]")
{
    auto const modules = std::vector { TestModule { .name = "Text", .source = Text } };

    /// What must stand at the top level, and its use in the function around it or behind it.
    struct Misplaced
    {
        std::string_view word;
        std::string_view source;
    };

    auto const sample = GENERATE(values<Misplaced>({
        { "type",
          "let f y =\n    type T = | A | B\n    let g (x: T) =\n        match x with\n        | A -> B\n"
          "        | T.B -> A\n    g y" },
        { "type", "let g (x: Port) = tryPort x\nlet f y =\n    type Port = i64 where self > 0\n    Port y" },
        { "open", "import Text\nlet f y =\n    open Text\n    let g (x: Port) = helper x\n    trim y" },
        { "open", "import Text\nif true then\n    open Text with (trim)\n    trim 1\ntrim 2" },
        { "open",
          "import Text\nlet f y =\n    open Text\n    match y with\n    | Circle x -> Inner.deep\n    | _ -> "
          "1" },
        { "open", "let f y =\n    open Gone\n    trim y" },
        { "import", "let f y =\n    import Text\n    Text.trim y" },
        { "import", "let f y =\n    import Tools.Text\n    Tools.Text.trim y\nopen Tools.Text\ntrim 1" },
        { "import",
          "module M =\n    import Text\n    open Text\n    let a = Text.trim 1\n    let b (x: Text.T) = trim "
          "2" },
        { "module", "let f y =\n    module M =\n        let a = 1\n    M.a + y" },
        { "let … with", "let f y =\n    let now with\n        get () = 1\n    now + y" },
    }));
    CAPTURE(sample.source);
    auto const errors = errorsIn(sample.source, modules);
    CHECK_THAT(
        errors,
        ContainsSubstring(std::format("'{}' cannot be used here -> move it to the top level", sample.word)));
    CHECK(std::ranges::count(errors, '\n') == 1);
}

TEST_CASE("Resolver: a module with an error gives no further errors", "[frontend][resolver]")
{
    auto const* const source =
        GENERATE("import Gone\nlet f (x: Gone.T) = Gone.In.y x",
                 "import Gone\nlet f x =\n    match x with\n    | Gone.T.A -> Gone.tryT 1",
                 "import Gone\nopen Gone with (T, a)\nlet f (x: T) = a x",
                 "import Gone\nopen Gone.Inner\nlet f x = y x",
                 "import Gone.In\nimport Gone\nlet f x = Gone.y x",
                 "let rec f = )\nand g = 1\nlet h = g + 1",
                 "let f x =\n    let a = )\n    a + x");
    CAPTURE(source);
    auto const errors = errorsIn(source);
    CHECK(std::ranges::count(errors, '\n') == (std::string_view { source }.contains("= )") ? 1 : 0));
    CHECK_THAT(errorsIn("import Text\nopen Text with (trm)\nlet a = trm 1",
                        { TestModule { .name = "Text", .source = Text } }),
               Equals("2:17 the module 'Text' has no 'trm' -> did you mean 'trim'?\n"));
}

TEST_CASE("Resolver: only a script has a 'uses' line", "[frontend][resolver]")
{
    constexpr auto Source = "uses console\n\nlet f x = x";
    CHECK_THAT(errorsIn(Source), Equals(""));
    CHECK_THAT(
        testing::messages(resolved(Source, {}, typedtree::FileKind::Module).diagnostics),
        Equals("1:1 a module has no 'uses' line -> delete it; each function states its own effects\n"));
    constexpr auto Export = "let export X = 1";
    CHECK_THAT(errorsIn(Export), Equals(""));
    CHECK_THAT(testing::messages(resolved(Export, {}, typedtree::FileKind::Module).diagnostics),
               Equals("1:12 a module has no 'let export' -> only a script or a session file changes the "
                      "environment; write 'let'\n"));
}

TEST_CASE("Resolver: hints for names from other languages", "[frontend][resolver]")
{
    auto const sample = GENERATE(values<Sample>({
        { "let f n = int n + float n",
          "1:11 unknown name 'int' -> write i64\n1:19 unknown name 'float' -> write f64\n" },
        { "let f xs = List.map not xs", "1:12 unknown module 'List' -> write map\n" },
        { "let f s = String.length s", "1:11 unknown module 'String' -> write grapheme_length\n" },
        { "let f a b c = a-b-c", "1:15 unknown name 'a-b-c' -> write a - b - c\n" },
        { "let f a-b c = a-b-c", "1:15 unknown name 'a-b-c' -> write a-b - c\n" },
        { "let f () =\n    git status\n    npm install\n    git log",
          "2:5 commands in files start with '&', used 2 times -> write & in front of it\n"
          "3:5 commands in files start with '&' -> write & in front of it\n" },
        { "let f () = println -zz", "1:21 unknown name 'zz'\n" },
        // The case of a type of the prompt means nothing here.
        { "let f () = SingleLine", "1:12 unknown name 'SingleLine'\n" },
        { "let cats = 1\nlet f x = cat x",
          "2:11 commands in files start with '&' -> write & in front of it\n" },
        { "let f xs = list xs", "1:12 'list' is a type, not a function\n" },
        { "let f xs = result xs", "1:12 'result' is a type, not a function\n" },
        { "let head n = n\nlet f () = head -zz", "2:18 unknown name 'zz'\n" },
        { "let f head = head -zz", "1:20 unknown name 'zz'\n" },
        // Types that cannot be called.
        { "let n = length list", "1:16 'list' is a type, not a value\n" },
        { "type R = { a: i64 }\nlet n = R 1\nlet m = tryR 1",
          "2:9 'R' is a type, not a function -> it is a record, write its fields in braces\n3:9 unknown name "
          "'tryR'\n" },
    }));
    CAPTURE(sample.source);
    CHECK_THAT(errorsIn(sample.source), Equals(std::string { sample.expected }));

    CHECK_THAT(
        targetsIn("type env = { a: i64 }\nlet h = env \"HOME\"\nlet f (x: env) = u8 1"),
        Equals("1:17 type builtin:i64, 2:5 top 0, 2:9 builtin env, 3:5 top 1, 3:8 local 0, 3:11 type :env, "
               "3:18 type builtin:u8"));
}

TEST_CASE("Resolver: a property inside its own definition", "[frontend][resolver]")
{
    CHECK_THAT(targetsIn("let mut n = 1\nlet C with\n    get () = n\n    and set (v) = n <- C + v"),
               Equals("1:9 top 0, 3:5 top 1, 3:14 top 0, 4:9 top 2, 4:14 local 0, 4:19 top 0, 4:24 top 1, "
                      "4:28 local 0"));
    auto const sample = GENERATE(values<Sample>({
        { "let mut n = 1\nlet C with\n    set (v) = n <- C\n    and get () = n",
          "3:20 'C' is used in its own definition -> a 'set' can read it if the 'get' stands in front of "
          "it\n" },
        { "let C with\n    get () = C",
          "2:14 'C' is used in its own definition -> a 'set' can read it if the 'get' stands in front of "
          "it\n" },
        { "let C with\n    set (v) = ()\n    and get () = C", "3:18 'C' is used in its own definition\n" },
        { "let C with\n    get () = 1\n    and set (v) = C <- v",
          "3:19 'C' is assigned in its own definition\n" },
    }));
    CAPTURE(sample.source);
    CHECK_THAT(errorsIn(sample.source), Equals(std::string { sample.expected }));
}

TEST_CASE("Resolver: what the hints suggest can be written", "[frontend][resolver]")
{
    auto const* const source = GENERATE("let n = 1\nlet a = 2\nprintln (n-a)",
                                        "println (string_of_int 5)",
                                        "let f x = f x",
                                        "let f (x: int) = x",
                                        "let f p =\n    match p with\n    | Some x | None -> 1");
    auto const result = resolved(source);
    REQUIRE(!result.diagnostics.empty());
    for (auto const& diagnostic: result.diagnostics)
        for (auto const& code: syntax::testing::codeIn(diagnostic.hint))
            CHECK_THAT(syntax::testing::mistakeInCode(code), Equals(std::string {}));
}

TEST_CASE("Resolver: a file states its bindings and imports", "[frontend][resolver]")
{
    auto const result =
        resolved("import Other\nimport Text\nimport Other\n"
                 "let f x = fun y -> y\nlet mut g = fun x -> x\nlet h = (fun x -> x)\n"
                 "module M =\n    let private v = 1",
                 { { .name = "Text", .source = Text }, { .name = "Other", .source = "let a = 1" } });
    CHECK(testing::messages(result.diagnostics).empty());
    CHECK(result.file.imports == std::vector<std::string> { "Other", "Text" });
    auto text = std::string {};
    for (auto const& binding: result.file.bindings)
        text += std::format("{} {} {} {}; ",
                            binding.name,
                            std::to_underlying(binding.kind),
                            std::to_underlying(binding.visibility),
                            binding.localCount);
    CHECK(text == "f 1 0 2; g 0 0 0; h 1 0 1; M.v 0 1 0; ");
    CHECK(result.file.mainLocalCount == 1);

    auto const interface = interfaceOf(result.file, "This");
    CHECK(interface.name == "This");
    CHECK(interface.values.size() == 4);

    auto const property = resolved("let P with\n    get () = [for x in [1] -> x]\n    and set (v) = ()");
    REQUIRE(property.file.bindings.size() == 2);
    CHECK(property.file.bindings.front().localCount == 1);
    CHECK(property.file.bindings.back().localCount == 1);
    CHECK(interface.values.at("M.v").visibility == syntax::Visibility::Private);
}

TEST_CASE("Resolver: every program of the corpus", "[frontend][resolver][corpus]")
{
    auto const programs = syntax::testing::corpus(ENDO_STRICT_TESTS_DIR);
    REQUIRE(!programs.empty());
    auto files = core::platform::testing::InMemoryFileSystem {};
    for (auto const& program: programs)
        REQUIRE(files.writeFile("/" + program.name, program.source).has_value());
    auto source = FileModuleSource { files, {} };
    for (auto const& program: programs)
    {
        if (!syntax::testing::valuesOf(program, "# expect-parse-error:").empty())
            continue;
        INFO(program.name);
        auto const text = testing::messagesOf(program, source, testing::CheckedUntil::Names);
        auto const expected = syntax::testing::valuesOf(program, "# expect-error:");
        if (!std::ranges::contains(ProgramsWithWrongNames, program.name))
            CHECK_THAT(text, Equals(std::string {}));
        else
            for (auto const& error: expected)
                CHECK_THAT(text, ContainsSubstring(error));
    }
}

TEST_CASE("Resolver: a large module is opened in many places in time", "[frontend][resolver]")
{
    auto const* const place =
        GENERATE("module M{0} =\n    open Big\n    let a = n{0}\n", "let f{0} x =\n    open Big\n    n{0}\n");
    CAPTURE(place);
    auto const timeFor = [&](std::size_t count) {
        auto const source = "module Big =\n" + repeated("    let n{0} = 1\n", count) + repeated(place, count);
        return testing::timeOf([&] { std::ignore = resolved(source); });
    };
    constexpr auto Count = std::size_t { 1'000 };
    auto const once = timeFor(Count);
    CHECK(timeFor(4 * Count) < (8 * once) + 0.5);
}

TEST_CASE("Resolver: many opened modules have a module of the same name", "[frontend][resolver]")
{
    auto const timeFor = [](std::size_t count) {
        auto const source =
            repeated("module M{0} =\n    module In =\n        let a{0} = 1\nopen M{0}\n", count)
            + "println In.a0\n";
        return testing::timeOf([&] {
            CHECK_THAT(errorsIn(source), ContainsSubstring("'In' is in more than one opened module"));
        });
    };
    constexpr auto Count = std::size_t { 3'000 };
    auto const once = timeFor(Count);
    CHECK(timeFor(4 * Count) < (8 * once) + 0.5);
}

TEST_CASE("Resolver: the time is in proportion to the size of the file", "[frontend][resolver]")
{
    /// A part of a program that repeats, and what stands around that.
    struct Large
    {
        std::string_view start;
        std::string_view part;
        std::string_view end;
    };

    auto const large = GENERATE(values<Large>({
        { "", "let f{0} x =\n    let y = x + 1\n    y * zz{0}\n", "" },
        { "", "module M{0} =\n    let a = 1\nopen M{0}\n", "" },
        { "let f x =\n", "    let a{0} = x\n    let a = a{0}\n", "    x\n" },
        { "", "type T{0} = | A{0} | B\n", "" },
        { "let f x =\n    match x with\n", "    | {0} -> misspelt\n", "" },
        // Commands without their '&', each with all names in reach.
        { "", "let some-name{0} = 1\nlet g{0} () =\n    zq{0}x status\n", "" },
        // Names that are too long to compare.
        { "",
          "let a__________________________________________________________________{0} = 1\n"
          "let b{0} = a_________________________________________________________________x{0}\n",
          "" },
    }));
    auto const timeFor = [&](std::size_t count) {
        auto const source =
            std::string { large.start } + repeated(large.part, count) + std::string { large.end };
        return testing::timeOf([&] { std::ignore = resolved(source); });
    };
    CAPTURE(large.part);
    constexpr auto Count = std::size_t { 5'000 };
    auto const once = timeFor(Count);
    // Four times the size should take about four times as long, not sixteen times.
    CHECK(timeFor(4 * Count) < (8 * once) + 0.5);
}
