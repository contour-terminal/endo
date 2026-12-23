// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/syntax/TestCorpus.hpp>
#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend;
using endo::typedtree::MarkKind;

namespace
{

/// Where a built-in function is defined.
enum class Origin : uint8_t
{
    Endo,
    Native,
};

/// What a built-in function has to be.
struct Expected
{
    std::string_view name;
    std::string_view type;
    uint32_t arity;
    Origin origin;
    std::vector<MarkKind> marks;
};

/// A library file with one mistake.
struct LibraryMistake
{
    std::string_view file;
    std::string_view source;
    uint32_t line;
    uint32_t column;
    std::string_view message;
};

/// The errors for some files as text; empty if there are none.
[[nodiscard]] std::string errorsOf(std::vector<LibraryFile> const& files)
{
    auto const catalogue = Catalogue::load(files);
    auto text = std::string {};
    if (!catalogue)
        for (auto const& error: catalogue.error())
            text += std::format(
                "{}:{}:{}: {}\n", error.file, error.range.line, error.range.column, error.message);
    return text;
}

// {{{ Names in a program

/// Names that are a part of the language.
constexpr auto LanguageNames = std::to_array<std::string_view>({
    "Some", "None", "Ok",  "Error", "ref", "force", "args", "result", "self",   "i8",
    "i16",  "i32",  "i64", "u8",    "u16", "u32",   "u64",  "f32",    "bigint", "f64",
});

/// Types that are a part of the language.
constexpr auto LanguageTypes = std::to_array<std::string_view>({
    "i8",     "i16",  "i32", "i64",  "u8",   "u16",    "u32",    "u64", "f32",  "f64",
    "bigint", "bool", "str", "unit", "list", "option", "result", "ref", "lazy", "seq",
});

/// The names that a program defines and those that it uses, without regard to where.
struct Names
{
    std::set<std::string> defined;
    std::set<std::string> used;
    std::set<std::string> usedTypes;
};

/// @return A name with the modules in front of it, or nothing if the expression is another one.
[[nodiscard]] std::string memberName(syntax::Expr const& expr)
{
    if (auto const* const name = std::get_if<syntax::Name>(&expr.node))
        return name->name;
    auto const* const field = std::get_if<syntax::Field>(&expr.node);
    if (field == nullptr)
        return {};
    auto const module = memberName(*field->base);
    auto const isModule = !module.empty() && module.front() >= 'A' && module.front() <= 'Z';
    return isModule ? std::format("{}.{}", module, field->name) : std::string {};
}

/// Collects the names in a node and below it.
class NameCollector
{
  public:
    explicit NameCollector(Names& names): _names { names } {}

    void operator()(syntax::Expr const& expr) const
    {
        if (auto name = memberName(expr); !name.empty())
            _names.used.insert(std::move(name));
        else
            visitParts(expr);
    }

    void operator()(syntax::Pattern const& pattern) const
    {
        if (auto const* const name = std::get_if<syntax::NamePattern>(&pattern.node))
            _names.defined.insert(name->name);
        if (auto const* const record = std::get_if<syntax::RecordPattern>(&pattern.node))
            for (auto const& field: record->fields)
                _names.defined.insert(field.name);
        visitParts(pattern);
    }

    void operator()(syntax::TypeExpr const& type) const
    {
        if (auto const* const named = std::get_if<syntax::NamedType>(&type.node))
            _names.usedTypes.insert(named->name);
        visitParts(type);
    }

    void operator()(syntax::Stmt const& statement) const
    {
        if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement.node))
            defineType(*type);
        if (auto const* const import = std::get_if<syntax::ImportStmt>(&statement.node))
            _names.defined.insert(import->module.name);
        if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement.node))
            _names.defined.insert(module->name.name);
        if (auto const* const property = std::get_if<syntax::PropertyDecl>(&statement.node))
            _names.defined.insert(property->name.name);
        visitParts(statement);
    }

  private:
    void defineType(syntax::TypeDecl const& type) const
    {
        _names.defined.insert(type.name.name);
        if (auto const* const cases = std::get_if<syntax::UnionDecl>(&type.definition))
            for (auto const& unionCase: cases->cases)
                _names.defined.insert(unionCase.name.name);
    }

    void visitParts(auto const& node) const { syntax::forEachChild(node, *this); }

    Names& _names;
};

/// @return Whether a program defines a name, or the module it is in.
[[nodiscard]] bool isDefined(Names const& names, std::string const& name)
{
    return names.defined.contains(name) || names.defined.contains(name.substr(0, name.find('.')));
}

// }}}

} // namespace

TEST_CASE("Catalogue: the embedded files have no errors", "[frontend][catalogue]")
{
    auto const files = embeddedLibraryFiles();
    CHECK(files.size() == 3);
    CHECK_THAT(errorsOf(files), Catch::Matchers::IsEmpty());
}

TEST_CASE("Catalogue: functions have the right types", "[frontend][catalogue]")
{
    auto const expectations = std::vector<Expected> {
        // Written in Endo
        { .name = "map",
          .type = "('a -> 'b) -> list<'a> -> list<'b>",
          .arity = 2,
          .origin = Origin::Endo,
          .marks = {} },
        { .name = "fold",
          .type = "('a -> 'b -> 'a) -> 'a -> list<'b> -> 'a",
          .arity = 3,
          .origin = Origin::Endo,
          .marks = {} },
        { .name = "head", .type = "list<'a> -> option<'a>", .arity = 1, .origin = Origin::Endo, .marks = {} },
        { .name = "nth",
          .type = "i64 -> list<'a> -> option<'a>",
          .arity = 2,
          .origin = Origin::Endo,
          .marks = {} },
        { .name = "last", .type = "list<'a> -> option<'a>", .arity = 1, .origin = Origin::Endo, .marks = {} },
        { .name = "reduce",
          .type = "('a -> 'a -> 'a) -> list<'a> -> option<'a>",
          .arity = 2,
          .origin = Origin::Endo,
          .marks = {} },
        { .name = "tail", .type = "list<'a> -> list<'a>", .arity = 1, .origin = Origin::Endo, .marks = {} },
        { .name = "trd", .type = "('a, 'b, 'c) -> 'c", .arity = 1, .origin = Origin::Endo, .marks = {} },
        { .name = "groupBy",
          .type = "('a -> 'b) -> list<'a> -> list<('b, list<'a>)>",
          .arity = 2,
          .origin = Origin::Endo,
          .marks = {} },
        { .name = "Option.bind",
          .type = "('a -> option<'b>) -> option<'a> -> option<'b>",
          .arity = 2,
          .origin = Origin::Endo,
          .marks = {} },
        { .name = "Seq.take",
          .type = "i64 -> seq<'a> -> seq<'a>",
          .arity = 2,
          .origin = Origin::Endo,
          .marks = {} },
        // In the runtime
        { .name = "println", .type = "'a -> unit", .arity = 1, .origin = Origin::Native, .marks = {} },
        { .name = "ps",
          .type = "unit -> list<ProcessInfo>",
          .arity = 1,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "exec",
          .type = "str -> list<str> -> result<unit, Error>",
          .arity = 2,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "env", .type = "str -> option<str>", .arity = 1, .origin = Origin::Native, .marks = {} },
        { .name = "sort",
          .type = "list<'a> -> list<'a> with 'a: ordered",
          .arity = 1,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "range",
          .type = "'a -> 'a -> list<'a> with 'a: integer",
          .arity = 2,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "rangeStep",
          .type = "'a -> 'a -> 'a -> list<'a> with 'a: integer",
          .arity = 3,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "charRange",
          .type = "str -> str -> list<str>",
          .arity = 2,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "parseI64",
          .type = "str -> result<i64, str>",
          .arity = 1,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "tryU8",
          .type = "'a -> option<u8> with 'a: number",
          .arity = 1,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "checkedAdd",
          .type = "'a -> 'a -> option<'a> with 'a: integer",
          .arity = 2,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "checkedDiv",
          .type = "'a -> 'a -> option<'a> with 'a: integer",
          .arity = 2,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "wrappingDiv",
          .type = "'a -> 'a -> 'a with 'a: integer",
          .arity = 2,
          .origin = Origin::Native,
          .marks = { MarkKind::DivisionByZero } },
        { .name = "saturatingPow",
          .type = "'a -> 'a -> 'a with 'a: integer",
          .arity = 2,
          .origin = Origin::Native,
          .marks = { MarkKind::NegativeExponent } },
        { .name = "shiftLeft",
          .type = "'a -> i64 -> 'a with 'a: integer",
          .arity = 2,
          .origin = Origin::Native,
          .marks = { MarkKind::ShiftAmount } },
        { .name = "sum",
          .type = "list<'a> -> 'a with 'a: number",
          .arity = 1,
          .origin = Origin::Native,
          .marks = { MarkKind::Overflow } },
        { .name = "Size.fromKB",
          .type = "i64 -> Size",
          .arity = 1,
          .origin = Origin::Native,
          .marks = { MarkKind::Overflow } },
        { .name = "File.close",
          .type = "FileHandle -> unit",
          .arity = 1,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "Path.separator", .type = "str", .arity = 0, .origin = Origin::Native, .marks = {} },
        { .name = "Completion.register",
          .type = "str -> (list<str> -> str -> list<Completion>) -> unit",
          .arity = 2,
          .origin = Origin::Native,
          .marks = {} },
    };
    for (auto const& expected: expectations)
    {
        INFO(expected.name);
        auto const* const function = Catalogue::builtIn().findFunction(expected.name);
        CHECK(function != nullptr);
        if (function == nullptr)
            continue;
        CHECK(function->name == expected.name);
        CHECK(toString(function->type) == expected.type);
        CHECK(function->arity == expected.arity);
        CHECK(function->isNative == (expected.origin == Origin::Native));
        CHECK(function->marks == expected.marks);
    }
}

TEST_CASE("Catalogue: types", "[frontend][catalogue]")
{
    auto const& catalogue = Catalogue::builtIn();

    auto const* const file = catalogue.findType("FileHandle");
    REQUIRE(file != nullptr);
    CHECK(file->closedBy == "File.close");
    CHECK(file->declaration == nullptr);

    auto const* const error = catalogue.findType("Error");
    REQUIRE(error != nullptr);
    CHECK(error->closedBy.empty());
    REQUIRE(error->declaration != nullptr);
    auto const* const record = std::get_if<syntax::RecordDecl>(&error->declaration->definition);
    REQUIRE(record != nullptr);
    CHECK(record->fields.size() == 2);
}

TEST_CASE("Catalogue: what is not in it", "[frontend][catalogue]")
{
    auto const& catalogue = Catalogue::builtIn();
    for (auto const* const name: { "", "Map", "take2", "Prelude.map", "Option", "sortByKey", "format" })
    {
        INFO(name);
        CHECK(catalogue.findFunction(name) == nullptr);
    }
    CHECK(catalogue.findType("i64") == nullptr);
    CHECK(catalogue.findType("list") == nullptr);
}

TEST_CASE("Catalogue: removed functions have a replacement in it", "[frontend][catalogue]")
{
    for (auto const& removed: removedFunctions())
    {
        INFO(removed.name);
        CHECK(Catalogue::builtIn().findFunction(removed.name) == nullptr);
        CHECK(Catalogue::builtIn().findFunction(removed.replacement) != nullptr);
    }
}

TEST_CASE("Catalogue: mistakes in library files are reported with file and place", "[frontend][catalogue]")
{
    auto const mistakes = std::vector<LibraryMistake> {
        { .file = "N.endoi",
          .source = "val f : i64\nval f : str",
          .line = 2,
          .column = 5,
          .message = "'f' is defined twice" },
        { .file = "N.endoi",
          .source = "val f : i64 -> i64 marks overflow, big",
          .line = 1,
          .column = 36,
          .message = "unknown mark 'big'" },
        { .file = "N.endoi",
          .source = "val f : i64 marks index, index",
          .line = 1,
          .column = 26,
          .message = "the mark 'index' is given twice" },
        { .file = "N.endoi",
          .source = "val f : i64 -> int",
          .line = 1,
          .column = 16,
          .message = "there is no type 'int'" },
        { .file = "N.endoi",
          .source = "val f : list<i64, i64>",
          .line = 1,
          .column = 9,
          .message = "the type 'list' needs 1 type argument(s), but 2 are given" },
        { .file = "N.endoi",
          .source = "val f<'n: even> : 'n",
          .line = 1,
          .column = 11,
          .message = "unknown limit of a type variable" },
        { .file = "N.endoi",
          .source = "val f<'m: integer> : 'n",
          .line = 1,
          .column = 7,
          .message = "the type does not use 'm" },
        { .file = "N.endoi",
          .source = "val f : i64 -> i64 uses fs.look",
          .line = 1,
          .column = 25,
          .message = "unknown effect 'fs.look'" },
        { .file = "N.endoi",
          .source = "type T = { x: int }",
          .line = 1,
          .column = 15,
          .message = "there is no type 'int'" },
        { .file = "N.endoi",
          .source = "type T = { x: 'a }",
          .line = 1,
          .column = 15,
          .message = "there is no type variable 'a" },
        { .file = "N.endoi",
          .source = "type list = { x: i64 }",
          .line = 1,
          .column = 6,
          .message = "the type 'list' is defined twice" },
        { .file = "N.endoi",
          .source = "type T = { x: i64 }\ntype T = { y: i64 }",
          .line = 2,
          .column = 6,
          .message = "the type 'T' is defined twice" },
        { .file = "N.endoi",
          .source = "type T closed by f",
          .line = 1,
          .column = 18,
          .message = "there is no function 'f'" },
        { .file = "N.endoi",
          .source = "type T closed by f\nval f : i64 -> unit",
          .line = 1,
          .column = 18,
          .message = "'f' cannot close a 'T'" },
        { .file = "N.endoi",
          .source = "type T closed by f\nval f : T -> unit marks index",
          .line = 1,
          .column = 18,
          .message = "'f' cannot close a 'T'" },
        { .file = "Prelude.endo",
          .source = "let f (x: i64): i64 = x\nlet f (x: i64): i64 = x",
          .line = 2,
          .column = 5,
          .message = "'f' is defined twice" },
        { .file = "Prelude.endo",
          .source = "let f x: i64 = x",
          .line = 1,
          .column = 7,
          .message = "'f' must state all its types" },
        { .file = "Prelude.endo",
          .source = "let f (x: i64) = x",
          .line = 1,
          .column = 5,
          .message = "'f' must state all its types" },
        { .file = "Prelude.endo",
          .source = "let f (x: i32): int = x",
          .line = 1,
          .column = 17,
          .message = "there is no type 'int'" },
        { .file = "Prelude.endo",
          .source = "let private f (x: int): i32 = x",
          .line = 1,
          .column = 19,
          .message = "there is no type 'int'" },
        { .file = "Prelude.endo",
          .source = "let f (x: i64): i64 uses look = x",
          .line = 1,
          .column = 26,
          .message = "unknown effect 'look'" },
        { .file = "Prelude.endo",
          .source = "let x: i64 = 1",
          .line = 1,
          .column = 5,
          .message = "a library file defines only functions" },
        { .file = "Prelude.endo",
          .source = "print 1",
          .line = 1,
          .column = 1,
          .message = "a library file has only functions, types and modules" },
        { .file = "Prelude.endo",
          .source = "module M =\n    let f (x: int): i64 = 1",
          .line = 2,
          .column = 15,
          .message = "there is no type 'int'" },
    };
    for (auto const& mistake: mistakes)
    {
        INFO(mistake.source);
        auto const errors =
            errorsOf({ { .name = std::string { mistake.file }, .content = std::string { mistake.source } } });
        INFO(errors);
        CHECK(errors.starts_with(
            std::format("{}:{}:{}: {}", mistake.file, mistake.line, mistake.column, mistake.message)));
        CHECK(std::ranges::count(errors, '\n') == 1);
    }
}

TEST_CASE("Catalogue: a name in two files is reported in the second", "[frontend][catalogue]")
{
    CHECK(errorsOf({ { .name = "N.endoi", .content = "val f : i64\nval M.g : i64" },
                     { .name = "Prelude.endo", .content = "let f (x: i64): i64 = x" },
                     { .name = "M.endo", .content = "let f (x: i64): i64 = x\nlet g (x: i64): i64 = x" } })
          == "Prelude.endo:1:5: 'f' is defined twice\nM.endo:2:5: 'M.g' is defined twice\n");
}

TEST_CASE("Catalogue: files can use types of later files", "[frontend][catalogue]")
{
    auto const catalogue = Catalogue::load(
        std::vector<LibraryFile> { { .name = "M.endo", .content = "let f (x: T<i64>): U = y" },
                                   { .name = "N.endoi",
                                     .content = "type T<'a> = { x: 'a; u: U }\n"
                                                "type U = | A of T<i64> | B" } });
    REQUIRE(catalogue.has_value());
    auto const* const function = catalogue->findFunction("M.f");
    REQUIRE(function != nullptr);
    CHECK(toString(function->type) == "T<i64> -> U");
}

TEST_CASE("Catalogue: it has every name that the strict programs use", "[frontend][catalogue][corpus]")
{
    auto const& catalogue = Catalogue::builtIn();
    auto checked = std::size_t { 0 };
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
    {
        auto const errors = syntax::testing::valuesOf(program, "# expect-error:");
        auto const parsed = syntax::testing::parsed(program.source);
        if (!parsed.diagnostics.empty()
            || std::ranges::any_of(errors, [](auto const& text) { return text.contains("unknown name"); }))
            continue;

        auto names = Names {};
        std::ranges::for_each(parsed.file.statements,
                              [&](auto const& statement) { NameCollector { names }(*statement); });
        INFO(program.name);
        for (auto const& name: names.used)
            if (!isDefined(names, name) && !std::ranges::contains(LanguageNames, name))
            {
                INFO(name);
                CHECK(catalogue.findFunction(name) != nullptr);
                ++checked;
            }
        for (auto const& name: names.usedTypes)
            if (!isDefined(names, name) && !std::ranges::contains(LanguageTypes, name))
            {
                INFO(name);
                CHECK(catalogue.findType(name) != nullptr);
                ++checked;
            }
    }
    CHECK(checked > 300);
}

TEST_CASE("Catalogue: it has the functions that the language itself calls", "[frontend][catalogue]")
{
    // See "What the surface language turns into" in docs/internals/typed-tree.md.
    for (auto const* const name: { "concat",
                                   "toText",
                                   "append",
                                   "range",
                                   "rangeStep",
                                   "charRange",
                                   "Size.fromBytes",
                                   "TimeSpan.fromMilliseconds",
                                   "Env.set" })
    {
        INFO(name);
        CHECK(Catalogue::builtIn().findFunction(name) != nullptr);
    }
}
