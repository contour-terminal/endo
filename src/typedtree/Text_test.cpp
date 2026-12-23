// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <typedtree/TestText.hpp>
#include <typedtree/TestTree.hpp>
#include <typedtree/Text.hpp>
#include <typedtree/TextForms.hpp>

using namespace endo::typedtree;
using namespace endo::typedtree::test;

std::string endo::typedtree::test::readGolden(std::string_view name)
{
    return readFile(std::string { ENDO_TYPEDTREE_TESTDATA "/" }.append(name).append(".tree"));
}

namespace
{

using Names = std::set<std::string_view>;

/// @return The names of all alternatives of a variant.
template <typename Variant>
Names namesOf()
{
    return []<std::size_t... Index>(std::index_sequence<Index...> /*indices*/) {
        return Names { text::NameOf<std::variant_alternative_t<Index, Variant>>... };
    }(std::make_index_sequence<std::variant_size_v<Variant>> {});
}

/// @return The name of what a variant holds.
template <typename Variant>
std::string_view nameOf(Variant const& variant)
{
    return std::visit([]<typename Item>(Item const& /*item*/) { return text::NameOf<Item>; }, variant);
}

/// @return The names of the forms that a `command` consists of.
Names partsOfCommand(CommandExpr const& command)
{
    auto names = Names {};
    if (!command.variables.empty())
        names.insert(text::NameOf<CommandVariable>);
    if (command.input)
        names.insert(text::NameOf<CommandInput>);
    for (auto const& stage: command.stages)
    {
        names.insert(nameOf(stage.runs));
        if (std::ranges::any_of(stage.arguments,
                                [](CommandArgument const& argument) { return argument.pattern.has_value(); }))
            names.insert(text::NameOf<CommandPattern>);
        if (!stage.redirects.empty())
            names.insert(text::NameOf<Redirect>);
    }
    return names;
}

/// @return A tree read from a text that must be valid.
Tree read(std::string_view text)
{
    auto tree = fromText(text);
    if (!tree)
        FAIL(tree.error().front().line << ":" << tree.error().front().column << ": "
                                       << tree.error().front().message);
    return *std::move(tree);
}

/// @return For each expression in the order of the ids: the number, kind and place of its marks.
std::vector<std::vector<std::tuple<MarkId, MarkKind, SourceRange>>> marksOf(Tree const& tree)
{
    auto result = std::vector<std::vector<std::tuple<MarkId, MarkKind, SourceRange>>> {};
    for (auto const index: std::views::iota(uint32_t { 0 }) | std::views::take_while([&](uint32_t id) {
                               return tree.contains(ExprId { id });
                           }))
    {
        auto& marks = result.emplace_back();
        for (auto const id: tree.expr(ExprId { index }).marks)
            marks.emplace_back(id, tree.mark(id).kind, tree.mark(id).range);
    }
    return result;
}

} // namespace

// {{{ the golden files

TEST_CASE("Text.golden_files_survive_a_round_trip")
{
    auto const name = GENERATE(from_range(GoldenFiles));
    INFO(name);
    auto const text = readGolden(name);
    auto const tree = read(text);
    CHECK(tree.fileName() == std::string { name } + ".endo");
    CHECK(toText(tree) == text);
}

TEST_CASE("Text.marks_are_numbered_in_memory_as_in_the_text")
{
    auto mostMarks = std::size_t { 0 };
    for (auto const name: GoldenFiles)
    {
        INFO(name);
        auto tree = read(readGolden(name));
        auto const expected = marksOf(tree);
        auto const count = static_cast<uint32_t>(tree.marks().size());
        mostMarks = std::max(mostMarks, tree.marks().size());

        // Reading gives the numbers of the text, so another order has to be undone.
        auto const backwards = std::views::iota(uint32_t { 0 }, count) | std::views::reverse
                               | std::views::transform([](uint32_t id) { return MarkId { id }; })
                               | std::ranges::to<std::vector>();
        tree.reorderMarks(backwards);
        CHECK((marksOf(tree) == expected) == (count < 2));
        CHECK(toText(tree) == readGolden(name));

        numberMarks(tree);
        CHECK(marksOf(tree) == expected);
        CHECK(tree.marks().size() == count);
        CHECK(toText(tree) == readGolden(name));
    }
    CHECK(mostMarks > 3);
}

TEST_CASE("Text.marks_of_no_node_are_dropped")
{
    // (1 + 2) + 3, built from the inside to the outside, and an expression that nothing refers to.
    auto t = TestTree {};
    auto const inner =
        t.add(ArithExpr { ArithOp::Add }, t.i64, { t.integer("1"), t.integer("2") }, { MarkKind::Overflow });
    auto const unused =
        t.add(ArithExpr { ArithOp::Add }, t.i64, { t.integer("4"), t.integer("5") }, { MarkKind::Overflow });
    auto const outer =
        t.add(ArithExpr { ArithOp::Add }, t.i64, { inner, t.integer("3") }, { MarkKind::Overflow });
    t.tree.setMain({ .statements = { t.let(0, outer) }, .notChecked = {}, .cleanup = {} });

    numberMarks(t.tree);
    CHECK(t.tree.marks().size() == 2);
    CHECK(t.tree.expr(outer).marks == std::vector { MarkId { 0 } });
    CHECK(t.tree.expr(inner).marks == std::vector { MarkId { 1 } });
    CHECK(t.tree.expr(unused).marks.empty());
}

TEST_CASE("Text.golden_files_contain_every_kind")
{
    auto exprs = Names {};
    auto patterns = Names {};
    auto types = Names {};
    auto declarations = Names {};
    auto uses = Names {};
    auto commandParts = Names {};
    auto marks = std::set<MarkKind> {};
    auto kinds = std::set<FileKind> {};
    for (auto const name: GoldenFiles)
    {
        auto const tree = read(readGolden(name));
        kinds.insert(tree.kind());
        if (!tree.usedCommands().empty())
            commandParts.insert(text::NameOf<CommandExpr>);
        for (auto const index: std::views::iota(uint32_t { 0 }) | std::views::take_while([&](uint32_t id) {
                                   return tree.contains(ExprId { id });
                               }))
        {
            auto const& kind = tree.expr(ExprId { index }).kind;
            exprs.insert(nodeInfo(kind).name);
            if (auto const* command = std::get_if<CommandExpr>(&kind))
                commandParts.merge(partsOfCommand(*command));
        }
        for (auto const index: std::views::iota(uint32_t { 0 }) | std::views::take_while([&](uint32_t id) {
                                   return tree.contains(PatternId { id });
                               }))
            patterns.insert(nodeInfo(tree.pattern(PatternId { index }).kind).name);
        for (auto const index: std::views::iota(std::size_t { 0 }, tree.types().size()))
            types.insert(nameOf(tree.types()[TypeId { static_cast<uint32_t>(index) }]));
        for (auto const& binding: tree.bindings())
            declarations.insert(nameOf(binding.definition));
        for (auto const& decl: tree.typeDecls())
            declarations.insert(nameOf(decl.definition));
        for (auto const& decl: tree.usedTypes())
            declarations.insert(nameOf(decl.definition));
        for (auto const& used: tree.usedFunctions())
            uses.insert(nameOf(used.target));
        for (auto const& mark: tree.marks())
            marks.insert(mark.kind);
    }
    CHECK(exprs == namesOf<ExprKind>());
    CHECK(patterns == namesOf<PatternKind>());
    CHECK(types == namesOf<Type>());
    auto allDeclarations = namesOf<decltype(TypeDecl::definition)>();
    allDeclarations.merge(namesOf<decltype(Binding::definition)>());
    CHECK(declarations == allDeclarations);
    CHECK(uses == namesOf<ExternalRef>());
    CHECK(commandParts
          == Names { "set", "input", "program", "builtinCommand", "pattern", "redirect", "command" });
    CHECK(marks.size() == text::CountOf<MarkKind>);
    CHECK(kinds == std::set { FileKind::Script, FileKind::Module });
}

TEST_CASE("Text.the_examples_of_the_document_are_golden_files")
{
    auto const document = readFile(ENDO_TYPEDTREE_TESTDATA "/../../../docs/internals/typed-tree.md");
    auto const name = GENERATE(as<std::string> {}, "inc", "add");
    INFO(name);
    CHECK(document.contains("```\n" + readGolden(name) + "```\n"));
    CHECK(document.contains("```endo\n" + readFile(ENDO_TYPEDTREE_TESTDATA "/" + name + ".endo") + "```\n"));
}

// }}}
// {{{ what a tree looks like after reading

TEST_CASE("Text.reads_what_is_written")
{
    auto const tree = read(readGolden("inc"));
    CHECK(tree.kind() == FileKind::Script);
    REQUIRE(tree.bindings().size() == 1);
    auto const& inc = tree.bindings().front();
    CHECK(inc.name == "inc");
    auto const& function = std::get<Function>(inc.definition);
    auto const& body = tree.expr(function.body);
    CHECK(std::get<ArithExpr>(body.kind).op == ArithOp::Add);
    CHECK(body.range == SourceRange { .line = 1, .column = 13, .endLine = 1, .endColumn = 18 });
    CHECK(body.children.size() == 2);
    REQUIRE(tree.marks().size() == 1);
    CHECK(tree.marks().front().kind == MarkKind::Overflow);
    CHECK(tree.marks().front().range == body.range);
    CHECK(body.marks == std::vector { MarkId { 0 } });
    REQUIRE(tree.main().statements.size() == 1);
    auto const& call = std::get<CallDirectExpr>(tree.expr(tree.main().statements.front()).kind);
    CHECK(call.target == Target { BuiltinRef { "println" } });
}

TEST_CASE("Text.line_breaks_spaces_and_comments_do_not_matter")
{
    auto const golden = readGolden("cleanup");
    SECTION("carriage returns")
    {
        CHECK(toText(read(replaced(golden, "\n", "\r\n"))) == golden);
    }
    SECTION("everything on one line")
    {
        auto line = golden;
        std::ranges::replace(line, '\n', ' ');
        CHECK(toText(read(line)) == golden);
    }
    SECTION("no line feed at the end")
    {
        CHECK(toText(read(golden.substr(0, golden.size() - 1))) == golden);
    }
    SECTION("comments")
    {
        auto const commented =
            "; (a comment \" ü\n" + replaced(golden, "\n", " ; \"another)\n") + "; the last";
        CHECK(toText(read(commented)) == golden);
    }
    SECTION("a semicolon in a string starts no comment")
    {
        auto t = TestTree {};
        t.inFunction(t.block({ t.let(1, t.text("a;b")), t.integer() }));
        CHECK(toText(read(toText(t.tree))) == toText(t.tree));
    }
}

TEST_CASE("Text.types_may_have_any_numbers")
{
    auto const golden = readGolden("inc");
    auto const renumbered = replaced(
        replaced(replaced(golden, "(2 unit)", "(70 unit)"), " 2 @2", " 70 @2"), "(fun 3 2)", "(fun 3 70)");
    CHECK(toText(read(renumbered)) == golden);
    // A type that nothing mentions is no part of the tree.
    CHECK(toText(read(replaced(golden, "(2 unit)", "(2 unit) (9 (list 2)) (8 u16)"))) == golden);
}

TEST_CASE("Text.marks_keep_their_numbers")
{
    // Someone who writes a table of proofs by hand relies on the numbers in the text.
    auto const golden = readGolden("Geometry");
    auto const two = replaced(golden,
                              "(arith mul 0 @4:28-4:33 (marks (0 overflow))\n      (local 0 0 @4:28-4:29)",
                              "(arith mul 0 @4:28-4:33 (marks (1 overflow))\n"
                              "      (negate 0 @4:28-4:29 (marks (0 overflow)) (local 0 0 @4:28-4:29))");
    REQUIRE(two != golden);
    auto const tree = read(two);
    REQUIRE(tree.marks().size() == 2);
    CHECK(tree.mark(MarkId { 0 }).range.endColumn == 29);
    CHECK(tree.mark(MarkId { 1 }).range.endColumn == 33);
    // The writer numbers them in the order of the document.
    auto const written = toText(tree);
    CHECK(written.contains("(arith mul 0 @4:28-4:33 (marks (0 overflow))"));
    CHECK(written.contains("(negate 0 @4:28-4:29 (marks (1 overflow))"));
}

// }}}
// {{{ what the writer does

TEST_CASE("Text.the_writer_numbers_types_locals_and_marks")
{
    // TestTree interns all primitive types first, so its numbers differ from those of the text.
    auto t = TestTree {};
    auto const sum = [&](uint32_t local) {
        return t.add(ArithExpr { ArithOp::Add },
                     t.i64,
                     { t.local(local, t.i64), t.integer() },
                     { MarkKind::Overflow });
    };
    auto const second = sum(7);
    auto const first = sum(9);
    t.function("f",
               { TestTree::param(7, t.i64) },
               t.block({
                   t.let(9, second),
                   t.let(3, t.lambda({ TestTree::param(5, t.str) }, first, { LocalId { 9 } })),
                   t.local(9, t.i64),
               }));
    auto const expected = std::string_view { R"((tree 3 "test.endo" script
  (types
    (0 i64)
    (1 (fun 0 0))
    (2 unit)
    (3 str)
    (4 (fun 3 0)))
  (uses)
  (function 0 "f" (type 1) (arity 1) (generics) (params (0 "x" 0)) (captures) (notChecked)
    (block 0 @1:1-1:2 (cleanup)
      (let 1 "v" 2 @1:1-1:2
        (arith add 0 @1:1-1:2 (marks (0 overflow))
          (local 0 0 @1:1-1:2)
          (int 1 0 @1:1-1:2)))
      (let 2 "v" 2 @1:1-1:2
        (lambda 4 @1:1-1:2 (params (3 "x" 3)) (captures 1) (notChecked)
          (arith add 0 @1:1-1:2 (marks (1 overflow))
            (local 1 0 @1:1-1:2)
            (int 1 0 @1:1-1:2))))
      (local 1 0 @1:1-1:2)))
  (main (notChecked) (cleanup)))
)" };
    CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    CHECK(toText(t.tree) == expected);
    CHECK(toText(t.tree) == expected);
    CHECK(toText(read(expected)) == expected);
}

TEST_CASE("Text.the_writer_numbers_locals_for_each_function")
{
    auto t = TestTree {};
    t.function("f", { TestTree::param(7, t.i64) }, t.local(7, t.i64));
    t.function("g", { TestTree::param(3, t.i64), TestTree::param(7, t.i64) }, t.local(7, t.i64));
    t.main({ t.block({ t.let(9, t.integer()), t.let(7, t.local(9, t.i64)), t.nothing() }) });
    REQUIRE_THAT(t.messages(), Catch::Matchers::IsEmpty());
    auto const written = toText(t.tree);
    CHECK(written.contains("(params (0 \"x\" 0))"));
    CHECK(written.contains("(params (0 \"x\" 0) (1 \"x\" 0))"));
    CHECK(written.contains("(local 1 0 @1:1-1:2)"));
    CHECK(written.contains("(let 0 \"v\""));
    CHECK(written.contains("(let 1 \"v\""));
}

TEST_CASE("Text.the_writer_sorts_uses")
{
    auto t = TestTree {};
    t.tree.useFunction(
        { .target = ImportRef { .module = "N", .name = "a" }, .type = t.i64, .generics = {}, .marks = {} });
    t.tree.useFunction(
        { .target = ImportRef { .module = "M", .name = "é" }, .type = t.str, .generics = {}, .marks = {} });
    t.builtin("z", t.fun({ t.i64 }, t.i64), 1, {}, { MarkKind::Overflow, MarkKind::NegativeExponent });
    t.tree.useFunction({ .target = ImportRef { .module = "M", .name = "z" },
                         .type = t.boolean,
                         .generics = {},
                         .marks = {} });
    t.builtin("y", t.variable(0), 0, { { Constraint::Comparable, Constraint::FunctionFree } });
    t.tree.useType({ .module = "b", .name = "A", .definition = OpaqueDecl {} });
    t.error();
    t.tree.useType({ .module = "Z", .name = "T", .definition = OpaqueDecl {} });
    t.tree.useModule("N");
    t.tree.useModule("M");
    // Modules stand as the `import` lines do. The rest is sorted by module and name, compared by bytes,
    // and the types of these entries are numbered in that order.
    auto const expected = std::string_view { R"((tree 3 "test.endo" script
  (types
    (0 i64)
    (1 str)
    (2 (var 0))
    (3 (fun 0 0))
    (4 bool))
  (uses
    (module "N")
    (module "M")
    (opaque "Z" "T" 0)
    (opaque "b" "A" 0)
    (record "builtin" "Error" 0
      (field "code" 0)
      (field "message" 1))
    (builtin "y" (type 2) (arity 0) (generics (comparable functionFree)))
    (builtin "z" (type 3) (arity 1) (generics) (marks overflow negativeExponent))
    (import "M" "z" (type 4) (arity 0) (generics))
    (import "M" "é" (type 1) (arity 0) (generics))
    (import "N" "a" (type 0) (arity 0) (generics)))
  (main (notChecked) (cleanup)))
)" };
    CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    CHECK(toText(t.tree) == expected);
    CHECK(toText(read(expected)) == expected);

    // The reader takes the entries of a group in any order.
    auto const first = std::string_view { "    (import \"M\" \"z\" (type 4) (arity 0) (generics))\n" };
    auto const second = std::string_view { "    (import \"M\" \"é\" (type 1) (arity 0) (generics))\n" };
    auto const swapped = replaced(expected,
                                  std::string { first } + std::string { second },
                                  std::string { second } + std::string { first });
    REQUIRE(swapped != expected);
    CHECK(toText(read(swapped)) == expected);
}

TEST_CASE("Text.the_writer_numbers_locals_mentioned_before_they_are_bound")
{
    auto t = TestTree {};
    t.file();
    auto const recursive = t.fun({ t.i64 }, t.i64);
    // Each lambda of the group captures the other; the first one does so before the other is bound.
    auto const calling = [&](uint32_t parameter, uint32_t other) {
        auto const body =
            t.block({ t.let(parameter + 1, t.local(other, recursive)), t.local(parameter, t.i64) });
        return t.lambda({ TestTree::param(parameter, t.i64) }, body, { LocalId { other } });
    };
    auto const group = t.add(
        LetRecExpr { { { .local = LocalId { 60 }, .name = "a" }, { .local = LocalId { 50 }, .name = "b" } } },
        t.unit,
        { calling(70, 50), calling(80, 60) });
    // The cleanup of a block stands before the `let` that binds what it closes.
    auto const block = t.block({ t.let(40, t.open()), group, t.local(0, t.i64) },
                               { { .local = LocalId { 40 }, .close = BuiltinRef { "close" } } });
    t.function("f", { TestTree::param(0, t.i64) }, block);
    REQUIRE_THAT(t.messages(), Catch::Matchers::IsEmpty());
    auto const written = toText(t.tree);
    CHECK(written.contains("(cleanup (1 (builtin \"close\")))"));
    CHECK(written.contains("(let 1 \"v\""));
    CHECK(written.contains("(rec 2 \"a\""));
    CHECK(written.contains("(rec 5 \"b\""));
    CHECK(written.contains("(captures 5)"));
    CHECK(written.contains("(captures 2)"));
    CHECK(toText(read(written)) == written);
}

TEST_CASE("Text.a_local_bound_again_by_another_alternative_keeps_its_number")
{
    auto t = TestTree {};
    auto const either = t.pattern(OrPattern {}, t.i64, { t.bind(30, t.i64), t.bind(30, t.i64) });
    auto const body = t.block({ t.let(20, t.local(30, t.i64)), t.local(20, t.i64) });
    t.inFunction(t.matchOf(t.local(0, t.i64), { { .pattern = either, .guard = {}, .body = body } }, t.i64));
    REQUIRE_THAT(t.messages(), Catch::Matchers::IsEmpty());
    auto const written = toText(t.tree);
    CHECK(written.contains("(bind 1 \"p\" 0 @1:1-1:2)\n          (bind 1 \"p\" 0 @1:1-1:2))"));
    CHECK(written.contains("(let 2 \"v\""));
    CHECK(toText(read(written)) == written);
}

TEST_CASE("Text.the_writer_keeps_the_numbers_of_tryWith")
{
    auto t = TestTree {};
    auto const guarded = [&](uint32_t number) {
        return t.add(
            TryWithExpr {
                .number = TryId { number },
                .catches = t.option(t.str),
                .arms = { { .pattern = t.any(t.option(t.str)), .guard = {}, .body = t.integer() } },
            },
            t.i64,
            { t.add(
                ExitWithExpr { TryId { number } }, t.i64, { t.add(CaseExpr { "None" }, t.option(t.str)) }) });
    };
    auto const first = guarded(7);
    auto const second = guarded(3);
    t.inFunction(t.add(ArithExpr { ArithOp::Add }, t.i64, { first, second }, { MarkKind::Overflow }));
    REQUIRE_THAT(t.messages(), Catch::Matchers::IsEmpty());
    auto const written = toText(t.tree);
    CHECK(written.contains("(tryWith 7 "));
    CHECK(written.contains("(exitWith (try 7) "));
    CHECK(written.contains("(tryWith 3 "));
    CHECK(written.contains("(exitWith (try 3) "));
    CHECK(toText(read(written)) == written);
}

TEST_CASE("Text.the_writer_orders_captures_and_unchecked_clauses")
{
    auto t = TestTree {};
    auto const unordered = std::vector { ClauseKind::Assume, ClauseKind::Where, ClauseKind::Requires };
    auto const sum = t.add(
        ArithExpr { ArithOp::Add }, t.i64, { t.local(0, t.i64), t.local(5, t.i64) }, { MarkKind::Overflow });
    auto const lambda = t.add(LambdaExpr { .params = { TestTree::param(9, t.i64) },
                                           .captures = { LocalId { 5 }, LocalId { 0 } },
                                           .notChecked = unordered },
                              t.fun({ t.i64 }, t.i64),
                              { sum });
    t.tree.addBinding(
        { .name = "f",
          .type = t.fun({ t.i64 }, t.unit),
          .generics = {},
          .definition = Function { .params = { TestTree::param(0, t.i64) },
                                   .body = t.block({ t.let(5, t.integer()), t.let(6, lambda), t.nothing() }),
                                   .captures = {},
                                   .notChecked = unordered,
                                   .group = {} } });
    t.tree.setMain({ .statements = {}, .notChecked = unordered, .cleanup = {} });
    REQUIRE_THAT(t.messages(), Catch::Matchers::IsEmpty());
    auto const written = toText(t.tree);
    auto const clauses = std::string { R"((notChecked "requires" "where" "assume"))" };
    CHECK(written.contains("(captures 0 1) " + clauses));
    CHECK(written.contains("(params (0 \"x\" 0)) (captures) " + clauses));
    CHECK(written.contains("(main " + clauses + " (cleanup))"));

    // The reader takes both lists in any order.
    auto const shuffled = replaced(replaced(written, "(captures 0 1)", "(captures 1 0)"),
                                   clauses,
                                   R"((notChecked "assume" "requires" "where"))");
    REQUIRE(shuffled != written);
    CHECK(toText(read(shuffled)) == written);
}

TEST_CASE("Text.a_text_has_at_most_16_MiB")
{
    constexpr auto Limit = std::size_t { 16 } * 1024 * 1024;
    auto const golden = readGolden("inc");
    auto const padded = golden + ';' + std::string(Limit - golden.size() - 1, 'x');
    CHECK(toText(read(padded)) == golden);

    auto const errors = errorsOf(padded + 'x');
    REQUIRE(errors.size() == 1);
    CHECK(errors.front().message == "text is larger than 16 MiB");
    CHECK(errors.front().line == 1);
    CHECK(errors.front().column == 1);
}

TEST_CASE("Text.flags_of_bindings")
{
    auto t = TestTree { FileKind::Session, "test.endo", "session:1" };
    t.tree.addBinding({
        .name = "v",
        .type = t.i64,
        .generics = {},
        .isMutable = true,
        .outlivesCommand = true,
        .isPrivate = true,
        .definition = Value {},
    });
    t.tree.addBinding({
        .name = "f",
        .type = t.fun({ t.i64 }, t.i64),
        .generics = {},
        .outlivesCommand = true,
        .isPrivate = true,
        .definition =
            Function {
                .params = { TestTree::param(0, t.i64) },
                .body = t.integer(),
                .captures = {},
                .notChecked = { ClauseKind::Requires, ClauseKind::Assume },
                .group = {},
            },
    });
    t.tree.setMain({
        .statements = { t.init(BindingId { 0 }, t.integer()) },
        .notChecked = { ClauseKind::Assert },
        .cleanup = {},
    });
    auto const written = toText(t.tree);
    CHECK(written.starts_with("(tree 4 \"test.endo\" session \"session:1\"\n"));
    CHECK(written.contains("  (value 0 \"v\" mutable private outlivesCommand (type 0) (generics))\n"));
    CHECK(written.contains("  (function 1 \"f\" private outlivesCommand (type 1) (arity 1) (generics) "
                           "(params (0 \"x\" 0)) (captures) (notChecked \"requires\" \"assume\")\n"));
    CHECK(written.contains("  (main (notChecked \"assert\") (cleanup)\n"));
    CHECK(toText(read(written)) == written);
}

TEST_CASE("Text.literals")
{
    auto t = TestTree {};
    auto const arm = [&](decltype(LiteralPattern::value) literal, TypeId type) {
        auto const value =
            std::visit([]<typename Literal>(Literal const& kept) { return ExprKind { kept }; }, literal);
        auto const arms = std::vector<Arm> {
            { .pattern = t.pattern(LiteralPattern { literal }, type), .guard = {}, .body = t.nothing() },
            { .pattern = t.any(type), .guard = {}, .body = t.nothing() },
        };
        return t.matchOf(t.add(value, type), arms, t.unit);
    };
    t.main({
        arm(IntExpr { "-5" }, t.i64),
        arm(IntExpr { "123456789012345678901234567890" }, t.bigint),
        arm(FloatExpr { 0.5 }, t.f64),
        arm(FloatExpr { 1e300 }, t.f64),
        arm(FloatExpr { static_cast<double>(0.1F) }, t.f32),
        arm(FloatExpr { std::numeric_limits<double>::infinity() }, t.f32),
        arm(FloatExpr { -std::numeric_limits<double>::infinity() }, t.f64),
        arm(FloatExpr { std::numeric_limits<double>::quiet_NaN() }, t.f64),
        arm(StringExpr { std::string { "a\"\\\n\t\r\0\x1F\x7F\u0085ü\U0001F600", 17 } }, t.str),
        arm(BoolExpr { true }, t.boolean),
        arm(BoolExpr { false }, t.boolean),
        arm(UnitExpr {}, t.unit),
    });
    REQUIRE_THAT(t.messages(), Catch::Matchers::IsEmpty());
    auto const written = toText(t.tree);
    for (auto const* const literal: {
             "-5",
             "123456789012345678901234567890",
             "0.5",
             "1e300",
             "0.1",
             "inf",
             "-inf",
             "nan",
             "true",
             "false",
             "unit",
         })
        CHECK(written.contains(std::string { "(literal " } + literal + " "));
    CHECK(written.contains(R"((literal "a\"\\\n\t\r\u{0}\u{1f}\u{7f}\u{85}ü)"));
    auto const tree = read(written);
    CHECK(toText(tree) == written);
    // The writer cannot hide a string that was read wrongly, but it could make the same mistake.
    auto const isText = [](Expr const& expr) {
        return std::holds_alternative<StringExpr>(expr.kind);
    };
    auto found = std::vector<std::string> {};
    for (auto const statement: tree.main().statements)
        if (auto const& value = tree.expr(tree.expr(statement).children.front()); isText(value))
            found.push_back(std::get<StringExpr>(value.kind).value);
    CHECK(found == std::vector { std::string { "a\"\\\n\t\r\0\x1F\x7F\u0085ü\U0001F600", 17 } });
}

TEST_CASE("Text.other_forms_of_strings_and_numbers")
{
    auto const around = TextAround {};
    auto const stringOf = [&](std::string const& literal) {
        auto const tree = read(around.statement("(string " + literal + " 3 @1:1-1:2)", "3"));
        return std::get<StringExpr>(
                   tree.expr(tree.expr(tree.main().statements.front()).children.front()).kind)
            .value;
    };
    CHECK(stringOf(R"("\u{41}\u{00FC}\u{1F600}\u{0a}")") == "Aü\U0001F600\n");
    CHECK(stringOf(R"("\u{10FFFF}")") == "\U0010FFFF");
}

// }}}
// {{{ sessions

TEST_CASE("Text.a_session_survives_a_round_trip")
{
    auto const text = std::string_view { R"((tree 4 "" session "session:17"
  (types
    (0 (named "session:17" "Point"))
    (1 unit)
    (2 i64))
  (uses
    (import "session:16" "x" mutable (type 2) (arity 0) (generics)))
  (record "session:17" "Point" 0
    (field "x" 2))
  (value 0 "point" outlivesCommand (type 0) (generics))
  (main (notChecked) (cleanup)
    (assign (import "session:16" "x") 1 @1:1-1:7
      (int 1 2 @1:6-1:7))
    (initTopLevel 0 1 @2:1-2:9
      (record ("x") 0 @2:1-2:9
        (int 2 2 @2:8-2:9)))))
)" };
    auto const tree = read(text);
    CHECK(tree.sessionName() == "session:17");
    CHECK(messagesOf(tree).empty());
    CHECK(toText(tree) == text);
}

TEST_CASE("Text.a_module_keeps_a_name_that_is_not_that_of_its_file")
{
    auto const text = std::string_view { R"((tree 3 "Text.endo" module "./Text"
  (types
    (0 i64))
  (uses)
  (record "./Text" "Point" 0
    (field "x" 0))
  (main (notChecked) (cleanup)))
)" };
    auto const tree = read(text);
    CHECK(tree.moduleName() == "./Text");
    CHECK(messagesOf(tree).empty());
    CHECK(toText(tree) == text);

    // That of the file is not written.
    auto const plain = Tree { "tools/Text.endo", FileKind::Module, {}, "Text" };
    CHECK(toText(plain).starts_with("(tree 3 \"tools/Text.endo\" module\n"));
}

// }}}
// {{{ depth

TEST_CASE("Text.nesting")
{
    // The body of the function is the third parenthesis: tree, function, body.
    auto const nested = [](std::size_t depth) {
        auto t = TestTree {};
        auto body = t.flag();
        for ([[maybe_unused]] auto const level: std::views::iota(std::size_t { 3 }, depth))
            body = t.add(NotExpr {}, t.boolean, { body });
        t.inFunction(body);
        return toText(t.tree);
    };
    auto const deepest = nested(1'000);
    CHECK(toText(read(deepest)) == deepest);

    auto const errors = errorsOf(nested(1'001));
    REQUIRE(errors.size() == 1);
    CHECK(errors.front().message == "nested too deeply");
    CHECK(errors.front().column > 2'000 - 10);

    // The writer has no limit, since the checker can build deeper trees.
    CHECK(errorsOf(nested(2'000)).front().message == "nested too deeply");
}

TEST_CASE("Text.nested_patterns")
{
    auto t = TestTree {};
    auto pattern = t.any(t.i64);
    for (auto const level: std::views::iota(uint32_t { 5 }, uint32_t { 1'000 }))
        pattern = t.pattern(AsPattern { .local = LocalId { level }, .name = "p" }, t.i64, { pattern });
    t.main({ t.matchOf(t.integer(), { { .pattern = pattern, .guard = {}, .body = t.nothing() } }, t.unit) });
    auto const written = toText(t.tree);
    CHECK(toText(read(written)) == written);
}

// }}}
