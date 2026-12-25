// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <map>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/EffectScheme.hpp>
#include <frontend/syntax/TestCorpus.hpp>
#include <frontend/syntax/TestParser.hpp>
#include <frontend/syntax/TextFunctions.hpp>

using namespace endo::frontend;
namespace typedtree = endo::typedtree;
using typedtree::MarkKind;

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

/// What a call of a built-in function with all its arguments does; nothing for a value.
[[nodiscard]] LatentEffects whenCalled(std::string_view name)
{
    auto const* const function = Catalogue::builtIn().findFunction(name);
    REQUIRE(function != nullptr);
    return function->arity == 0 ? LatentEffects {}
                                : effectsAtArgument(function->type, function->effects, function->arity);
}

/// The type of what a function returns, or of a value.
[[nodiscard]] typedtree::TypeId resultOf(CatalogueFunction const& function)
{
    auto type = function.type.type;
    for ([[maybe_unused]] auto const parameter: std::views::iota(uint32_t { 0 }, function.arity))
        type = std::get<typedtree::FunctionType>(function.type.types[type]).result;
    return type;
}

/// Whether a type is the built-in one with this name, or has it as a part.
[[nodiscard]] bool mentions(typedtree::TypeTable const& types, typedtree::TypeId type, std::string_view name)
{
    auto const* const named = std::get_if<typedtree::NamedType>(&types[type]);
    return (named != nullptr && named->name == name)
           || std::ranges::any_of(partsOf(types[type]),
                                  [&](typedtree::TypeId part) { return mentions(types, part, name); });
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
        // A condition can name what a function gets.
        if (auto const* const function = std::get_if<syntax::FunctionType>(&type.node))
            for (auto const& parameter: function->parameters)
                _names.defined.insert(parameter.name);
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

/// Commands with the same effects.
struct SameEffects
{
    std::string_view effects;
    std::vector<std::string_view> commands;
};

/// What each command does with any of its options, as its implementation says. A new command has to be added.
[[nodiscard]] std::vector<SameEffects> effectsOfCommands()
{
    return {
        { .effects = "none", .commands = { "basename", "dirname", "echo", "exit", "tr" } },
        { .effects = "console", .commands = { "clip", "read", "set-user-var" } },
        { .effects = "console, fs.write", .commands = { "rm" } },
        { .effects = "console, fs.read, fs.write", .commands = { "cp", "mv" } },
        { .effects = "fs.read",
          .commands = { "cat", "cut", "grep", "head", "ls", "realpath", "sort", "uniq", "wc" } },
        { .effects = "fs.read, clock", .commands = { "find" } },
        { .effects = "fs.read, diverge", .commands = { "tail" } },
        { .effects = "fs.read, fs.write, env, state", .commands = { "history" } },
        { .effects = "fs.read, env", .commands = { "which" } },
        { .effects = "fs.write", .commands = { "ln", "mkdir", "tee", "touch" } },
        { .effects = "fs.write, env, random", .commands = { "mktemp" } },
        { .effects = "process", .commands = { "pkill", "timeout" } },
        { .effects = "process, state",
          .commands = { ".", "bg", "dirconfig", "fg", "jobs", "kill", "source", "source-env", "wait" } },
        { .effects = "env",
          .commands = { "hostname", "nproc", "pgrep", "pidof", "ps", "pwd", "uname", "whoami" } },
        { .effects = "env, state", .commands = { "cd", "export", "set", "unset" } },
        { .effects = "clock", .commands = { "cal", "date", "sleep" } },
        { .effects = "state", .commands = { "bind" } },
    };
}

} // namespace

TEST_CASE("Catalogue: the embedded files have no errors", "[frontend][catalogue]")
{
    auto const files = embeddedLibraryFiles();
    CHECK(files.size() == 6);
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
          .type = "'a -> ('a -> 'b -> 'a) -> list<'b> -> 'a",
          .arity = 3,
          .origin = Origin::Endo,
          .marks = {} },
        { .name = "Command.quote", .type = "str -> str", .arity = 1, .origin = Origin::Native, .marks = {} },
        { .name = "Command.home", .type = "str -> str", .arity = 1, .origin = Origin::Native, .marks = {} },
        { .name = "Command.data", .type = "str -> str", .arity = 1, .origin = Origin::Native, .marks = {} },
        { .name = "Command.dataWords",
          .type = "list<str> -> list<str>",
          .arity = 1,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "Command.endLine",
          .type = "str -> str",
          .arity = 1,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "Prompt.show", .type = "'a -> unit", .arity = 1, .origin = Origin::Native, .marks = {} },
        { .name = "Prompt.lastExitCode", .type = "i64", .arity = 0, .origin = Origin::Native, .marks = {} },
        { .name = "Prompt.words",
          .type = "str -> list<str>",
          .arity = 1,
          .origin = Origin::Native,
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
          .type = "('a -> 'b) -> list<'a> -> list<('b, list<'a>)> with 'b: comparable",
          .arity = 2,
          .origin = Origin::Endo,
          .marks = {} },
        { .name = "Option.bind",
          .type = "('a -> option<'b>) -> option<'a> -> option<'b>",
          .arity = 2,
          .origin = Origin::Endo,
          .marks = {} },
        { .name = "Seq.take",
          .type = "i64 -> seq<'a> -> list<'a>",
          .arity = 2,
          .origin = Origin::Endo,
          .marks = {} },
        { .name = "sort",
          .type = "list<'a> -> list<'a> with 'a: ordered",
          .arity = 1,
          .origin = Origin::Endo,
          .marks = {} },
        { .name = "sortBy",
          .type = "('a -> 'b) -> list<'a> -> list<'a> with 'b: ordered",
          .arity = 2,
          .origin = Origin::Endo,
          .marks = {} },
        { .name = "take",
          .type = "i64 -> list<'a> -> list<'a>",
          .arity = 2,
          .origin = Origin::Endo,
          .marks = {} },
        { .name = "replicate",
          .type = "i64 -> 'a -> list<'a>",
          .arity = 2,
          .origin = Origin::Endo,
          .marks = {} },
        { .name = "Option.defaultValue",
          .type = "'a -> option<'a> -> 'a",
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
        { .name = "exit", .type = "i64 -> 'a", .arity = 1, .origin = Origin::Native, .marks = {} },
        { .name = "ls",
          .type = "str -> result<list<FileInfo>, str>",
          .arity = 1,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "Json.query",
          .type = "str -> str -> result<list<str>, str>",
          .arity = 2,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "File.readLine",
          .type = "FileHandle -> result<option<str>, str>",
          .arity = 1,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "repeat", .type = "i64 -> str -> str", .arity = 2, .origin = Origin::Native, .marks = {} },
        { .name = "split",
          .type = "str -> str -> list<str>",
          .arity = 2,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "formatNumber",
          .type = "str -> i64 -> str",
          .arity = 2,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "Process.signal",
          .type = "i64 -> i64 -> result<unit, str>",
          .arity = 2,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "tryBigint",
          .type = "'a -> option<bigint> with 'a: number",
          .arity = 1,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "checkedMod",
          .type = "'a -> 'a -> option<'a> with 'a: integer",
          .arity = 2,
          .origin = Origin::Native,
          .marks = {} },
        { .name = "env", .type = "str -> option<str>", .arity = 1, .origin = Origin::Native, .marks = {} },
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
          .marks = { MarkKind::Overflow, MarkKind::NotANumber } },
        { .name = "abs",
          .type = "'a -> 'a with 'a: number",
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

TEST_CASE("Catalogue: functions have the right effects", "[frontend][catalogue][effects]")
{
    auto const expectations = std::to_array<std::pair<std::string_view, std::string_view>>({
        { "map", "('a -> 'b) -> list<'a> -> list<'b>" },
        { "fold", "'a -> ('a -> 'b -> 'a) -> list<'b> -> 'a" },
        { "Seq.each", "('a -> unit) -> seq<'a> -> unit uses diverge" },
        { "Seq.toList", "seq<'a> -> list<'a> uses diverge" },
        { "time", "(unit -> 'a) -> TimeSpan uses clock" },
        { "which", "str -> option<str> uses fs.read, env" },
        { "Completion.register", "str -> (list<str> -> str -> list<Completion>) -> unit uses state" },
    });
    for (auto const& [name, type]: expectations)
    {
        INFO(name);
        auto const* const function = Catalogue::builtIn().findFunction(name);
        REQUIRE(function != nullptr);
        CHECK(toString(function->type, function->effects) == type);
    }
    // The functions passed in count too, whether the runtime or Endo calls them.
    CHECK(whenCalled("map").ofParameters == std::vector<uint32_t> { 0 });
    CHECK(whenCalled("fold").ofParameters == std::vector<uint32_t> { 1 });
    CHECK(whenCalled("Completion.register").ofParameters == std::vector<uint32_t> { 1 });

    for (auto const& function: Catalogue::builtIn().functions())
    {
        INFO(function.name);
        CHECK(function.effects.arrows.size() == countArrows(function.type.types, function.type.type));
    }
}

// Who adds a function without a thought for its effects sees `name: none` in the difference.
TEST_CASE("Catalogue: the effects of all functions of the runtime", "[frontend][catalogue][effects]")
{
    auto effects = std::string {};
    for (auto const& function: Catalogue::builtIn().functions())
        if (function.isNative)
            effects += std::format("{}: {}\n", function.name, toString(whenCalled(function.name).own));
    CHECK(effects == syntax::testing::readFile(ENDO_NATIVE_EFFECTS));
}

TEST_CASE("Catalogue: a function that keeps another one has the effect state",
          "[frontend][catalogue][effects]")
{
    // These call the function that they get, and forget it before they return.
    constexpr auto OnlyCall = std::to_array<std::string_view>({ "httpServe",
                                                                "time",
                                                                "Lock.change",
                                                                "Lock.read",
                                                                "Thread.both",
                                                                "Thread.each",
                                                                "Thread.map",
                                                                "Thread.serve" });
    auto keeping = std::vector<std::string_view> {};
    for (auto const& function: Catalogue::builtIn().functions())
    {
        if (!function.isNative || function.arity == 0 || whenCalled(function.name).ofParameters.empty()
            || std::ranges::contains(OnlyCall, function.name))
            continue;
        INFO(function.name);
        CHECK(whenCalled(function.name).own.contains(typedtree::Effect::State));
        keeping.push_back(function.name);
    }
    CHECK(keeping == std::vector<std::string_view> { "Completion.register", "Prompt.setFunction" });
}

// `let use` and the arms of a match close such a value without a call that a reader could see.
TEST_CASE("Catalogue: who gives a value to be closed has the effects of closing it",
          "[frontend][catalogue][effects]")
{
    auto givers = std::vector<std::string_view> {};
    for (auto const& type: Catalogue::builtIn().types())
    {
        if (type.closedBy.empty())
            continue;
        auto const closing = whenCalled(type.closedBy).own;
        // Nobody sees that memory is free again.
        CHECK(closing.empty() == (type.name == "Buffer"));
        for (auto const& function: Catalogue::builtIn().functions())
        {
            if (!mentions(function.type.types, resultOf(function), type.name))
                continue;
            INFO(function.name);
            REQUIRE(function.arity > 0);
            CHECK(closing.isSubsetOf(typedtree::withImplied(whenCalled(function.name).own)));
            givers.push_back(function.name);
        }
    }
    std::ranges::sort(givers);
    CHECK(givers
          == std::vector<std::string_view> {
              "Buffer.make", "Buffer.ofList", "File.open", "Server.listen", "Server.next" });
}

TEST_CASE("Catalogue: the functions with a text behind them", "[frontend][catalogue]")
{
    CHECK(std::ranges::is_sorted(syntax::TextFunctions));
    for (auto const name: syntax::TextFunctions)
    {
        INFO(name);
        auto const* const function = Catalogue::builtIn().findFunction(name);
        REQUIRE(function != nullptr);
        auto const type = toString(function->type);
        CHECK(function->arity == 1);
        CHECK((type.starts_with("str -> ") || type.starts_with("'a -> ")));
        // A path behind the name of a command can be meant for that.
        CHECK_FALSE(std::ranges::contains(BuiltinCommands, name, &BuiltinCommand::name));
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
        if (removed.kind == ReplacementKind::Function)
            CHECK(Catalogue::builtIn().findFunction(removed.replacement) != nullptr);
    }
}

TEST_CASE("Catalogue: the content of Markdown is a field now", "[frontend][catalogue]")
{
    auto const removed = std::ranges::find(removedFunctions(), "Markdown.content", &RemovedFunction::name);
    REQUIRE(removed != removedFunctions().end());
    CHECK(removed->replacement == "md.content");
    CHECK(removed->kind == ReplacementKind::Field);

    auto const* const markdown = Catalogue::builtIn().findType("Markdown");
    REQUIRE(markdown != nullptr);
    REQUIRE(markdown->declaration != nullptr);
    auto const* const record = std::get_if<syntax::RecordDecl>(&markdown->declaration->definition);
    REQUIRE(record != nullptr);
    CHECK(std::ranges::contains(record->fields, "content", &syntax::FieldDecl::name));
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
          .source = "val f : i64 -> i64 marks overflow, overflow",
          .line = 1,
          .column = 36,
          .message = "the mark 'overflow' is given twice" },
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
          .source = "val f : unit -> unit uses disk",
          .line = 1,
          .column = 27,
          .message = "unknown effect 'disk'" },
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
          .source = "type T closed by f\nval f : T -> unit marks overflow",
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
        { .file = "N.endoi",
          .source = "val f : i64 -> i64 marks index",
          .line = 1,
          .column = 26,
          .message = "a call of a built-in cannot have the mark 'index'" },
        { .file = "N.endoi",
          .source = "val f : i64 -> i64 marks narrowing",
          .line = 1,
          .column = 26,
          .message = "a call of a built-in cannot have the mark 'narrowing'" },
        { .file = "N.endoi",
          .source = "val f : i64 -> i64 marks unreachable",
          .line = 1,
          .column = 26,
          .message = "a call of a built-in cannot have the mark 'unreachable'" },
        { .file = "N.endoi",
          .source = "val f : i64 marks overflow",
          .line = 1,
          .column = 19,
          .message = "only a function has marks" },
        { .file = "N.endoi",
          .source = "val f : i64 keeps nothing",
          .line = 1,
          .column = 5,
          .message = "only a function can keep something" },
        // Who adds a function that takes code has to say whether it keeps that.
        { .file = "N.endoi",
          .source = "val f : i64 -> (str -> str) -> unit",
          .line = 1,
          .column = 5,
          .message = "'f' takes code that it could keep: write 'keeps' or 'keeps nothing'" },
        { .file = "N.endoi",
          .source = "val f : list<option<seq<i64>>> -> unit",
          .line = 1,
          .column = 5,
          .message = "'f' takes code that it could keep: write 'keeps' or 'keeps nothing'" },
        { .file = "N.endoi",
          .source = "val f : (i64, lazy<i64>) -> unit",
          .line = 1,
          .column = 5,
          .message = "'f' takes code that it could keep: write 'keeps' or 'keeps nothing'" },
        { .file = "N.endoi",
          .source = "val f : ref<i64> -> unit",
          .line = 1,
          .column = 5,
          .message = "'f' takes code that it could keep: write 'keeps' or 'keeps nothing'" },
        { .file = "N.endoi",
          .source = "val f<'n: integer, 'n: number> : 'n",
          .line = 1,
          .column = 20,
          .message = "the type variable 'n is given twice" },
        { .file = "N.endoi",
          .source = "type T<'a, 'a> = { x: 'a }",
          .line = 1,
          .column = 12,
          .message = "the type variable 'a is given twice" },
        { .file = "N.endoi",
          .source = "type T<'n: bigint> = { x: i64 }",
          .line = 1,
          .column = 8,
          .message = "a type in a library file cannot depend on a value" },
        { .file = "N.endoi",
          .source = "type T = { x: i64; x: str }",
          .line = 1,
          .column = 20,
          .message = "the field 'x' is given twice" },
        { .file = "N.endoi",
          .source = "type T = | A | A",
          .line = 1,
          .column = 16,
          .message = "the case 'A' is given twice" },
        { .file = "N.endoi",
          .source = "type T = | A of x: i64 * x: i64",
          .line = 1,
          .column = 26,
          .message = "the field 'x' is given twice" },
        { .file = "N.endoi",
          .source = "val f : (i64 where self > 0) -> i64",
          .line = 1,
          .column = 10,
          .message = "a type in a library file cannot have a condition yet" },
        { .file = "Prelude.endo",
          .source = "let private f (x: i64): i64 = x\nlet private f (x: i64): i64 = x",
          .line = 2,
          .column = 13,
          .message = "'f' is defined twice" },
        { .file = "Prelude.endo",
          .source = "let private f (x: i64): i64 = x\nlet f (x: i64): i64 = x",
          .line = 2,
          .column = 5,
          .message = "'f' is defined twice" },
        { .file = "Prelude.endo",
          .source = "let f (x: i64): i64 = x\nlet private f (x: i64): i64 = x",
          .line = 2,
          .column = 13,
          .message = "'f' is defined twice" },
        { .file = "Prelude.endo",
          .source = "let f (x: i64) (x: i64): i64 = x",
          .line = 1,
          .column = 17,
          .message = "the name 'x' is given twice" },
        { .file = "Prelude.endo",
          .source = "let mut f (x: i64): i64 = x",
          .line = 1,
          .column = 9,
          .message = "a library function is defined with 'let' or 'let private'" },
        { .file = "Prelude.endo",
          .source = "let use f (x: i64): i64 = x",
          .line = 1,
          .column = 9,
          .message = "a library function is defined with 'let' or 'let private'" },
        { .file = "Prelude.endo",
          .source = "let manual f (x: i64): i64 = x",
          .line = 1,
          .column = 12,
          .message = "a library function is defined with 'let' or 'let private'" },
        { .file = "Prelude.endo",
          .source = "let f (x: i64): i64 requires x > 0 = x",
          .line = 1,
          .column = 21,
          .message =
              "only a private library function can have a 'requires', as nothing tells programs about it" },
        { .file = "Prelude.endo",
          .source = "let f (x: i64 where self > 0): i64 = x",
          .line = 1,
          .column = 11,
          .message = "a type in a library file cannot have a condition yet" },
        { .file = "Prelude.endo",
          .source = "let f (x: i64): i64 =\n    assume x > 0 because \"it is\"\n    x",
          .line = 2,
          .column = 5,
          .message = "a library file cannot have an 'assume', as nothing proves it" },
        { .file = "Prelude.endo",
          .source = "module M =\n    type T = { x: i64 }",
          .line = 2,
          .column = 5,
          .message = "a type in a library file stands outside of modules" },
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

TEST_CASE("Catalogue: library files have the contracts that the build proves", "[frontend][catalogue]")
{
    static constexpr auto Sources = std::to_array<std::string_view>({
        "let f (x: i64): i64 ensures result > 0 = x",
        "let f (x: i64): i64 decreases x = x",
        "let private f (x: i64): i64 requires x > 0 = x",
        "let f (x: i64): i64 =\n    let g (y: i64): i64 requires y > 0 = y\n    g x",
        "let f (x: i64): unit =\n    while x > 0 do\n        invariant x > 0\n        ()",
        "let f (x: i64): i64 =\n    assert x > 0\n    x",
    });
    for (auto const source: Sources)
    {
        INFO(source);
        CHECK(errorsOf({ { .name = "Prelude.endo", .content = std::string { source } } }).empty());
    }
}

TEST_CASE("Catalogue: a name in two files is reported in the second", "[frontend][catalogue]")
{
    CHECK(errorsOf({ { .name = "N.endoi", .content = "val f : i64\nval M.g : i64" },
                     { .name = "Prelude.endo", .content = "let f (x: i64): i64 = x" },
                     { .name = "M.endo", .content = "let f (x: i64): i64 = x\nlet g (x: i64): i64 = x" } })
          == "Prelude.endo:1:5: 'f' is defined twice\nM.endo:2:5: 'M.g' is defined twice\n");
}

TEST_CASE("Catalogue: a private name in one file cannot be a public one in another", "[frontend][catalogue]")
{
    CHECK(errorsOf({ { .name = "N.endoi", .content = "val f : i64" },
                     { .name = "Prelude.endo", .content = "let private f (x: i64): i64 = x" } })
          == "Prelude.endo:1:13: 'f' is defined twice\n");
}

TEST_CASE("Catalogue: private names in different modules do not meet", "[frontend][catalogue]")
{
    auto const catalogue = Catalogue::load(std::vector<LibraryFile> {
        { .name = "Prelude.endo",
          .content = "let private f (x: i64): i64 = x\nmodule M =\n    let private f (x: i64): i64 = x" },
        { .name = "N.endo", .content = "let f (x: i64): i64 = x" } });
    REQUIRE(catalogue.has_value());
    CHECK(catalogue->findFunction("f") == nullptr);
    CHECK(catalogue->findFunction("M.f") == nullptr);
    CHECK(catalogue->findFunction("N.f") != nullptr);
}

TEST_CASE("Catalogue: a library function can have no arguments", "[frontend][catalogue]")
{
    auto const catalogue = Catalogue::load(
        std::vector<LibraryFile> { { .name = "Prelude.endo", .content = "let f (): i64 = 1" } });
    REQUIRE(catalogue.has_value());
    auto const* const function = catalogue->findFunction("f");
    REQUIRE(function != nullptr);
    CHECK(toString(function->type) == "unit -> i64");
    CHECK(function->arity == 1);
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

TEST_CASE("Catalogue: it lists its functions and types", "[frontend][catalogue]")
{
    auto const catalogue = Catalogue::load(std::vector<LibraryFile> {
        { .name = "N.endoi", .content = "type U = | A\ntype T = { x: i64 }\nval Mn.h : i64" },
        { .name = "Prelude.endo", .content = "let g (x: i64): i64 = x\nlet private p (x: i64): i64 = x" },
        { .name = "M.endo",
          .content = "let f (x: i64): i64 = x\nmodule In =\n    let i (x: i64): i64 = x" } });
    REQUIRE(catalogue.has_value());
    CHECK(std::ranges::equal(catalogue->functions() | std::views::transform(&CatalogueFunction::name),
                             std::to_array<std::string_view>({ "M.In.i", "M.f", "Mn.h", "g" })));
    CHECK(std::ranges::equal(catalogue->types() | std::views::transform(&CatalogueType::name),
                             std::to_array<std::string_view>({ "T", "U" })));

    for (auto const* const module: { "M", "M.In", "Mn" })
    {
        INFO(module);
        CHECK(catalogue->hasModule(module));
    }
    for (auto const* const name: { "", "g", "p", "In", "M.f", "M.", "T", "Z", "m" })
    {
        INFO(name);
        CHECK_FALSE(catalogue->hasModule(name));
    }
}

TEST_CASE("Catalogue: the types of the language", "[frontend][catalogue]")
{
    CHECK(std::ranges::is_permutation(languageTypes(), LanguageTypes));
    CHECK(std::ranges::all_of(LanguageTypes, isLanguageType));
    for (auto const* const name: { "", "I64", "int", "Option", "Error" })
    {
        INFO(name);
        CHECK_FALSE(isLanguageType(name));
    }
}

TEST_CASE("Catalogue: it has every name that the strict programs use", "[frontend][catalogue][corpus]")
{
    auto const& catalogue = Catalogue::builtIn();
    auto checked = std::size_t { 0 };
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
    {
        // The mistakes can be about names. Resolver_test.cpp looks at all programs.
        auto const parsed = syntax::testing::parsed(program.source);
        if (!parsed.diagnostics.empty() || !syntax::testing::valuesOf(program, "# expect-error:").empty())
            continue;

        auto names = Names {};
        std::ranges::for_each(parsed.file.statements,
                              [&](auto const& statement) { NameCollector { names }(*statement); });
        INFO(program.name);
        for (auto const& name: names.used)
            // `tryPort` belongs to the type `Port`.
            if (auto const isTry = name.starts_with("try") && syntax::isCapitalized(name.substr(3));
                !isTry && !isDefined(names, name) && !std::ranges::contains(LanguageNames, name))
            {
                INFO(name);
                CHECK((catalogue.findFunction(name) != nullptr || catalogue.findProperty(name) != nullptr));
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

TEST_CASE("Catalogue: the effects of all built-in commands", "[frontend][catalogue][effects]")
{
    auto expected = std::map<std::string_view, std::string_view> {};
    for (auto const& [effects, commands]: effectsOfCommands())
        for (auto const command: commands)
            CHECK(expected.emplace(command, effects).second);

    for (auto const& command: BuiltinCommands)
    {
        INFO(command.name);
        auto const known = expected.extract(command.name);
        REQUIRE_FALSE(known.empty());
        CHECK(toString(command.effects) == known.mapped());
    }
    CHECK(expected.empty());
}

TEST_CASE("Catalogue: only the name of a built-in command finds one", "[frontend][catalogue]")
{
    REQUIRE(findBuiltinCommand("ls") != nullptr);
    CHECK(findBuiltinCommand("ls")->name == "ls");
    for (auto const name: std::to_array<std::string_view>({ "git", "", "zzz" }))
    {
        INFO(name);
        CHECK(findBuiltinCommand(name) == nullptr);
    }
}
