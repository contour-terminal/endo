// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>

#include <format>
#include <functional>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <typedtree/TestTree.hpp>

using namespace endo::typedtree;
using namespace endo::typedtree::test;

TEST_CASE("Validator.type_declarations")
{
    auto t = TestTree {};
    auto const expect = [&](Messages const& messages) {
        CHECK(t.messages() == messages);
    };

    SECTION("declared twice")
    {
        t.tree.addTypeDecl({ .module = "", .name = "A", .definition = OpaqueDecl {} });
        t.tree.addTypeDecl({ .module = "", .name = "A", .definition = OpaqueDecl {} });
        expect({ "type 'A' is declared twice" });
    }
    SECTION("listed twice in uses")
    {
        t.tree.useType({ .module = "geo", .name = "A", .definition = OpaqueDecl {} });
        t.tree.useType({ .module = "geo", .name = "A", .definition = OpaqueDecl {} });
        expect({ "type 'geo.A' is declared twice" });
    }
    SECTION("a script's type with a module")
    {
        t.tree.addTypeDecl({ .module = "geo", .name = "A", .definition = OpaqueDecl {} });
        expect({ "type 'geo.A' has module 'geo', expected ''" });
    }
    SECTION("a type that is not listed")
    {
        t.inFunction(t.add(ListExpr {}, t.list(t.named("geo", "Ghost"))));
        expect({ "type 'geo.Ghost' is not listed in uses" });
    }
    SECTION("a type that is not listed, in a field")
    {
        t.tree.addTypeDecl({
            .module = "",
            .name = "A",
            .definition = RecordDecl { { { .name = "x", .type = t.named("geo", "Ghost") } } },
        });
        expect({ "type 'geo.Ghost' is not listed in uses" });
    }
    SECTION("a type with too few arguments")
    {
        t.tree.addTypeDecl({ .module = "", .name = "Box", .parameters = 1, .definition = OpaqueDecl {} });
        t.inFunction(t.add(ListExpr {}, t.list(t.named("", "Box"))));
        expect({ "type 'Box' expects 1 type argument, got 0" });
    }
    SECTION("a type parameter that is not declared")
    {
        t.tree.addTypeDecl({
            .module = "",
            .name = "Box",
            .parameters = 1,
            .definition = RecordDecl { { { .name = "a", .type = t.list(t.variable(1)) } } },
        });
        expect({ "type 'Box' uses type variable 1, but has 1 type parameter" });
    }
    SECTION("two fields with one name")
    {
        t.tree.addTypeDecl({
            .module = "",
            .name = "A",
            .definition =
                RecordDecl {
                    { { .name = "x", .type = t.i64 }, { .name = "x", .type = t.str } },
                },
        });
        expect({ "type 'A' has two fields named 'x'" });
    }
    SECTION("two fields of a case with one name")
    {
        t.tree.addTypeDecl({
            .module = "",
            .name = "A",
            .definition =
                UnionDecl {
                    {
                        {
                            .name = "C",
                            .fields = { { .name = "x", .type = t.i64 }, { .name = "x", .type = t.str } },
                        },
                    },
                },
        });
        expect({ "type 'A' has two fields named 'x'" });
    }
    SECTION("unnamed fields of a case")
    {
        t.tree.addTypeDecl({
            .module = "",
            .name = "A",
            .definition = UnionDecl { { { .name = "C",
                                          .fields = { { .name = "", .type = t.i64 },
                                                      { .name = "", .type = t.str }, }, }, }, },
        });
        expect({});
    }
    SECTION("two cases with one name")
    {
        t.tree.addTypeDecl({
            .module = "",
            .name = "A",
            .definition = UnionDecl { { { .name = "C", .fields = {} }, { .name = "C", .fields = {} } } },
        });
        expect({ "type 'A' has two cases named 'C'" });
    }
    SECTION("a record field without a name")
    {
        t.tree.addTypeDecl({
            .module = "",
            .name = "A",
            .definition =
                RecordDecl {
                    { { .name = "x", .type = t.i64 }, { .name = "", .type = t.str } },
                },
        });
        expect({ "type 'A' has a field without a name" });
    }
    SECTION("a type in uses without a module")
    {
        t.tree.useType({ .module = "", .name = "A", .definition = OpaqueDecl {} });
        expect({ "type 'A' is listed in uses without a module" });
    }
}

TEST_CASE("Validator.a_module_names_its_types_after_its_file")
{
    auto t = TestTree { FileKind::Module, "lib/geo.endo" };
    t.tree.addTypeDecl({ .module = "geo", .name = "A", .definition = OpaqueDecl {} });
    CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    t.tree.addTypeDecl({ .module = "", .name = "B", .definition = OpaqueDecl {} });
    CHECK(t.messages() == Messages { "type 'B' has module '', expected 'geo'" });
}

TEST_CASE("Validator.closing_functions")
{
    auto t = TestTree {};
    auto const type = t.named("", "File");
    auto const expect = [&](TypeId closing, std::vector<Generic> const& generics, Messages const& messages) {
        auto const close = t.builtin("close", closing, 1, generics);
        t.tree.addTypeDecl({ .module = "", .name = "File", .closedBy = close, .definition = OpaqueDecl {} });
        CHECK(t.messages() == messages);
    };
    auto const wrong = Messages {
        "the closing function of 'File' must take a File and return unit or "
        "(result unit Error)",
    };

    SECTION("returning unit")
    {
        expect(t.fun({ type }, t.unit), {}, {});
    }
    SECTION("returning a result")
    {
        expect(t.fun({ type }, t.result(t.unit, t.error())), {}, {});
    }
    SECTION("returning a number")
    {
        expect(t.fun({ type }, t.i64), {}, wrong);
    }
    SECTION("returning a result with another error")
    {
        expect(t.fun({ type }, t.result(t.unit, t.str)), {}, wrong);
    }
    SECTION("returning a result with a value")
    {
        expect(t.fun({ type }, t.result(t.str, t.error())), {}, wrong);
    }
    SECTION("returning a result with an Error of another module")
    {
        t.tree.useType({ .module = "m", .name = "Error", .definition = OpaqueDecl {} });
        expect(t.fun({ type }, t.result(t.unit, t.named("m", "Error"))), {}, wrong);
    }
    SECTION("returning a result with another built-in type")
    {
        expect(t.fun({ type }, t.result(t.unit, t.size())), {}, wrong);
    }
    SECTION("a value that is a function")
    {
        auto const close = t.builtin("close", t.fun({ type }, t.unit), 0);
        t.tree.addTypeDecl({ .module = "", .name = "File", .closedBy = close, .definition = OpaqueDecl {} });
        CHECK(t.messages() == wrong);
    }
    SECTION("taking nothing")
    {
        expect(t.unit, {}, { wrong.front(), "'close' has type unit, which does not take 1 argument" });
    }
    SECTION("taking something else")
    {
        expect(t.fun({ t.i64 }, t.unit), {}, wrong);
    }
    SECTION("with a generic")
    {
        expect(t.fun({ type }, t.unit),
               { {} },
               { "the closing function of 'File' has other generics than the type" });
    }
    SECTION("not listed")
    {
        t.tree.addTypeDecl({
            .module = "",
            .name = "File",
            .closedBy = BuiltinRef { "close" },
            .definition = OpaqueDecl {},
        });
        CHECK(t.messages() == Messages { "'close' is not listed in uses" });
    }
    SECTION("with marks")
    {
        auto const close = t.builtin("close", t.fun({ type }, t.unit), 1, {}, { MarkKind::Overflow });
        t.tree.addTypeDecl({ .module = "", .name = "File", .closedBy = close, .definition = OpaqueDecl {} });
        CHECK(t.messages() == Messages { "the closing function of 'File' has marks" });
    }
    SECTION("of the file that does not exist")
    {
        t.tree.addTypeDecl({
            .module = "",
            .name = "File",
            .closedBy = TopLevelRef { BindingId { 7 } },
            .definition = OpaqueDecl {},
        });
        CHECK(t.messages() == Messages { "unknown binding 7" });
    }
    SECTION("of a type with parameters, for one kind of content only")
    {
        auto const close = t.builtin("close", t.fun({ t.named("", "File", { t.i64 }) }, t.unit), 1);
        t.tree.addTypeDecl({
            .module = "",
            .name = "File",
            .parameters = 1,
            .closedBy = close,
            .definition = OpaqueDecl {},
        });
        CHECK(t.messages() == Messages { "the closing function of 'File' has other generics than the type" });
    }
    SECTION("of the file, for a type of another module")
    {
        auto const close = t.function("close", { TestTree::param(0, t.named("m", "Lock")) }, t.nothing());
        t.tree.useType({
            .module = "m",
            .name = "Lock",
            .closedBy = TopLevelRef { close },
            .definition = OpaqueDecl {},
        });
        CHECK(t.messages() == Messages { "type 'm.Lock' is closed by a function of this file" });
    }
}

TEST_CASE("Validator.closing_functions_of_other_modules")
{
    auto t = TestTree {};
    auto const type = t.named("m", "Lock");
    auto const close = ImportRef { .module = "m", .name = "unlock" };
    auto const open = t.builtin("open", t.fun({ t.unit }, type), 1);
    auto const listClose = [&](TypeId result) {
        t.tree.useFunction({ .target = close, .type = t.fun({ type }, result), .arity = 1 });
    };
    t.tree.useType({ .module = "m", .name = "Lock", .closedBy = close, .definition = OpaqueDecl {} });

    SECTION("not listed, for a value that is only passed around")
    {
        t.function("same", { TestTree::param(0, type) }, t.local(0, type));
        CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    }
    SECTION("not listed, but named by the cleanup of a block")
    {
        t.inFunction(t.block({ t.let(1, t.call(open, type, { t.nothing() })), t.integer() },
                             { { .local = LocalId { 1 }, .close = close } }));
        CHECK(t.messages() == Messages { "'m.unlock' is not listed in uses" });
    }
    SECTION("not listed, but named by the cleanup of main")
    {
        auto const a = t.value("a", type);
        t.main({ t.init(a, t.call(open, type, { t.nothing() })) }, { { .binding = a, .close = close } });
        CHECK(t.messages() == Messages { "'m.unlock' is not listed in uses" });
    }
    SECTION("listed")
    {
        listClose(t.unit);
        CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    }
    SECTION("listed with a type that cannot close it")
    {
        listClose(t.i64);
        CHECK(t.messages()
              == Messages { "the closing function of 'm.Lock' must take a Lock and return unit or "
                            "(result unit Error)" });
    }
}

TEST_CASE("Validator.used_functions")
{
    auto t = TestTree {};
    auto const number = t.fun({ t.i64 }, t.i64);
    auto const expect = [&](UsedFunction function, Messages const& messages) {
        t.tree.useFunction(std::move(function));
        CHECK(t.messages() == messages);
    };
    SECTION("listed twice")
    {
        t.builtin("b", number, 1);
        expect({ .target = BuiltinRef { "b" }, .type = number, .arity = 1 },
               { "'b' is listed twice in uses" });
    }
    SECTION("an import and a built-in with one name")
    {
        t.builtin("b", number, 1);
        expect({ .target = ImportRef { .module = "m", .name = "b" }, .type = number, .arity = 1 }, {});
    }
    SECTION("more parameters than the type has")
    {
        expect({ .target = BuiltinRef { "b" }, .type = number, .arity = 2 },
               { "'b' has type (fun i64 i64), which does not take 2 arguments" });
    }
    SECTION("a type variable that is not declared")
    {
        expect({ .target = BuiltinRef { "b" }, .type = t.variable(0) },
               { "'b' uses type variable 0, but has 0 type parameters" });
    }
    SECTION("a type variable with the highest number")
    {
        expect({ .target = BuiltinRef { "b" }, .type = t.list(t.variable(4294967295)) },
               { "'b' uses type variable 4294967295, but has 0 type parameters" });
    }
    SECTION("restrictions in another order")
    {
        expect(
            {
                .target = BuiltinRef { "b" },
                .type = t.variable(0),
                .generics = { { Constraint::FunctionFree, Constraint::Comparable } },
            },
            { "the restrictions of generic 0 of 'b' are not in order" });
    }
    SECTION("a repeated restriction")
    {
        expect(
            {
                .target = BuiltinRef { "b" },
                .type = t.variable(0),
                .generics = { { Constraint::Ordered, Constraint::Ordered } },
            },
            { "the restrictions of generic 0 of 'b' are not in order" });
    }
    SECTION("marks in another order")
    {
        expect(
            {
                .target = BuiltinRef { "b" },
                .type = number,
                .arity = 1,
                .marks = { MarkKind::ShiftAmount, MarkKind::Overflow },
            },
            { "the marks of 'b' are not in order" });
    }
    SECTION("a mark that no call has")
    {
        expect({ .target = BuiltinRef { "b" }, .type = number, .arity = 1, .marks = { MarkKind::Index } },
               { "a call of 'b' cannot have the mark index" });
    }
    SECTION("an import with marks")
    {
        expect(
            {
                .target = ImportRef { .module = "m", .name = "f" },
                .type = number,
                .arity = 1,
                .marks = { MarkKind::Overflow },
            },
            { "'m.f' has marks but is not a built-in function" });
    }
    SECTION("a value with marks")
    {
        expect({ .target = BuiltinRef { "b" }, .type = t.i64, .marks = { MarkKind::Overflow } },
               { "'b' has marks but is not a built-in function" });
    }
}

TEST_CASE("Validator.functions")
{
    auto t = TestTree {};
    auto const define = [&](std::vector<Param> params, ExprId body, TypeId type) {
        return Binding {
            .name = "f",
            .type = type,
            .generics = {},
            .definition =
                Function {
                    .params = std::move(params),
                    .body = body,
                    .captures = {},
                    .notChecked = {},
                    .group = {},
                },
        };
    };
    auto const number = t.fun({ t.i64 }, t.i64);
    auto valid = define({ TestTree::param(0, t.i64) }, t.integer(), number);
    auto const expect = [&](Binding binding, Messages const& messages) {
        t.tree.addBinding(std::move(binding));
        CHECK(t.messages() == messages);
    };

    SECTION("valid")
    {
        expect(valid, {});
    }
    SECTION("no parameters")
    {
        expect(define({}, t.integer(), t.i64), { "function 'f' has no parameters" });
    }
    SECTION("a type without parameters")
    {
        expect(define({ TestTree::param(0, t.i64) }, t.integer(), t.i64),
               { "'f' has type i64, which does not take 1 argument" });
    }
    SECTION("a parameter of another type")
    {
        expect(define({ TestTree::param(0, t.str) }, t.integer(), number),
               { "parameter 1 of 'f' has type str, expected i64" });
    }
    SECTION("a body of another type")
    {
        expect(define({ TestTree::param(0, t.i64) }, t.text(), number),
               { "the body of 'f' has type str, expected i64" });
    }
    SECTION("mutable")
    {
        valid.isMutable = true;
        expect(valid, { "function 'f' is mutable" });
    }
    SECTION("captures")
    {
        std::get<Function>(valid.definition).captures = { LocalId { 0 } };
        expect(valid, { "function 'f' has captures" });
    }
    SECTION("outlivesCommand in a file")
    {
        valid.outlivesCommand = true;
        expect(valid, { "'f' outlives its command, which only a session can ask for" });
    }
    SECTION("a type variable that is not declared")
    {
        expect(define({ TestTree::param(0, t.variable(0)) }, t.integer(), t.fun({ t.variable(0) }, t.i64)),
               { "'f' uses type variable 0, but has 0 type parameters" });
    }
    SECTION("a type variable that only the body uses")
    {
        auto const body = t.block({ t.let(1, t.add(ListExpr {}, t.list(t.variable(0)))), t.integer() });
        expect(define({ TestTree::param(0, t.i64) }, body, number),
               { "list uses type variable 0, but there are 0 here" });
    }
}

TEST_CASE("Validator.restrictions_of_a_function_are_in_order")
{
    auto t = TestTree {};
    t.function("f",
               { TestTree::param(0, t.variable(0)) },
               t.integer(),
               { { Constraint::Ordered, Constraint::Comparable } });
    CHECK(t.messages() == Messages { "the restrictions of generic 0 of 'f' are not in order" });
}

TEST_CASE("Validator.a_session_can_keep_a_value")
{
    auto t = TestTree { FileKind::Session, "", "session:1" };
    auto const kept = t.tree.addBinding(
        { .name = "a", .type = t.i64, .generics = {}, .outlivesCommand = true, .definition = Value {} });
    t.main({ t.init(kept, t.integer()) });
    CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
}

TEST_CASE("Validator.recursive_groups")
{
    auto t = TestTree {};
    auto const define = [&](std::string name, std::optional<uint32_t> group) {
        t.function(
            std::move(name), { TestTree::param(0, t.i64) }, t.integer(), {}, group.transform([](auto number) {
                return BindingId { number };
            }));
    };
    SECTION("valid")
    {
        define("a", {});
        define("b", 1);
        define("c", 1);
        define("d", 3);
        define("e", 3);
        CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    }
    SECTION("a group of one")
    {
        define("a", 0);
        define("b", {});
        CHECK(t.messages() == Messages { "the group of 'a' has no other function" });
    }
    SECTION("a gap in a group")
    {
        define("a", 0);
        define("b", 0);
        define("c", {});
        define("d", 0);
        CHECK(t.messages() == Messages { "'d' does not follow the other functions of group 0" });
    }
    SECTION("a group that starts later")
    {
        define("a", 1);
        define("b", 1);
        CHECK(t.messages()
              == Messages { "'a' does not follow the other functions of group 1",
                            "the group of 'b' has no other function" });
    }
}

TEST_CASE("Validator.main")
{
    auto t = TestTree {};
    SECTION("a statement that is not unit")
    {
        t.main({ t.nothing(), t.integer() });
        CHECK(t.messages() == Messages { "statement 2 of main has type i64, expected unit" });
    }
    SECTION("a value without a value")
    {
        t.value("a", t.i64);
        CHECK(t.messages() == Messages { "'a' is never initialised" });
    }
    SECTION("a value with two values")
    {
        auto const a = t.value("a", t.i64);
        t.main({ t.init(a, t.integer()), t.init(a, t.integer()) });
        CHECK(t.messages() == Messages { "'a' is initialised twice" });
    }
    SECTION("a value of another type")
    {
        auto const a = t.value("a", t.i64);
        t.main({ t.init(a, t.text()) });
        CHECK(t.messages() == Messages { "child 1 of initTopLevel has type str, expected i64" });
    }
    SECTION("initialising a function")
    {
        auto const f = t.inFunction(t.integer());
        t.main({ t.init(f, t.integer()) });
        CHECK(t.messages() == Messages { "'f' is a function and cannot be initialised" });
    }
    SECTION("initialising a function twice")
    {
        auto const f = t.inFunction(t.integer());
        auto const g = [&] {
            return t.init(f, t.integer());
        };
        t.main({ g(), g() });
        const auto* const message = "'f' is a function and cannot be initialised";
        CHECK(t.messages() == Messages { message, message });
    }
    SECTION("initialising a binding that does not exist")
    {
        t.main({ t.init(BindingId { 3 }, t.integer()) });
        CHECK(t.messages() == Messages { "unknown binding 3" });
    }
    SECTION("a generic value")
    {
        auto const type = t.list(t.variable(0));
        auto const empty =
            t.tree.addBinding({ .name = "empty", .type = type, .generics = { {} }, .definition = Value {} });
        auto const print = t.builtin("print", t.fun({ t.list(t.i64) }, t.unit), 1);
        t.main({
            t.init(empty, t.add(ListExpr {}, type)),
            t.call(print,
                   t.unit,
                   {
                       t.add(TopLevelExpr { .target = { empty }, .typeArguments = { t.i64 } }, t.list(t.i64)),
                   }),
        });
        CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    }
    SECTION("a type variable outside a generic value")
    {
        t.main({ t.block({ t.let(0, t.add(ListExpr {}, t.list(t.variable(0)))), t.nothing() }) });
        CHECK(t.messages() == Messages { "list uses type variable 0, but there are 0 here" });
    }
}

TEST_CASE("Validator.cleanup_of_main")
{
    auto t = TestTree {};
    auto const file = t.file();
    auto const a = t.value("a", file);
    auto const b = t.value("b", file);
    auto const close = BuiltinRef { "close" };
    auto const expect = [&](std::vector<BindingCleanup> cleanup, Messages const& messages) {
        t.main({ t.init(a, t.open()), t.init(b, t.open()) }, std::move(cleanup));
        CHECK(t.messages() == messages);
    };
    SECTION("valid")
    {
        expect({ { .binding = a, .close = close }, { .binding = b, .close = close } }, {});
    }
    SECTION("only some")
    {
        expect({ { .binding = b, .close = close } }, {});
    }
    SECTION("another order")
    {
        expect({ { .binding = b, .close = close }, { .binding = a, .close = close } },
               { "the cleanup of main is not in the order of binding" });
    }
    SECTION("twice the same")
    {
        expect({ { .binding = a, .close = close }, { .binding = a, .close = close } },
               { "the cleanup of main is not in the order of binding" });
    }
    SECTION("another function than the type names")
    {
        expect({ { .binding = a, .close = BuiltinRef { "open" } } },
               { "'open' is not the closing function of File" });
    }
    SECTION("a binding that does not exist")
    {
        expect({ { .binding = BindingId { 9 }, .close = close } }, { "unknown binding 9" });
    }
    SECTION("a value that cannot be closed")
    {
        auto const number = t.value("n", t.i64);
        t.main({ t.init(a, t.open()), t.init(b, t.open()), t.init(number, t.integer()) },
               { { .binding = number, .close = close } });
        CHECK(t.messages() == Messages { "'close' is not the closing function of i64" });
    }
    SECTION("a function")
    {
        auto const f = t.inFunction(t.integer());
        expect({ { .binding = f, .close = close } }, { "main closes the function 'f'" });
    }
}

TEST_CASE("Validator.a_module_has_no_cleanup")
{
    auto t = TestTree { FileKind::Module, "m.endo" };
    auto const type = t.named("m", "File");
    auto const close = t.builtin("close", t.fun({ type }, t.unit), 1);
    auto const open = t.builtin("open", t.fun({ t.unit }, type), 1);
    t.tree.addTypeDecl({ .module = "m", .name = "File", .closedBy = close, .definition = OpaqueDecl {} });
    auto const a = t.value("a", type);
    t.main({ t.init(a, t.call(open, type, { t.nothing() })) }, { { .binding = a, .close = close } });
    CHECK(t.messages() == Messages { "a module cannot have cleanup" });
}

TEST_CASE("ValidatorDeclarations.a_kind_of_unchecked_clause_is_listed_once")
{
    auto t = TestTree {};
    auto const repeated = std::vector { ClauseKind::Assert, ClauseKind::Assume, ClauseKind::Assert };
    SECTION("by a function")
    {
        t.tree.addBinding({ .name = "f",
                            .type = t.fun({ t.i64 }, t.i64),
                            .generics = {},
                            .definition = Function { .params = { TestTree::param(0, t.i64) },
                                                     .body = t.integer(),
                                                     .captures = {},
                                                     .notChecked = repeated,
                                                     .group = {} } });
        CHECK(t.messages() == Messages { "function 'f' lists a clause twice in notChecked" });
    }
    SECTION("by main")
    {
        t.tree.setMain({ .statements = {}, .notChecked = repeated, .cleanup = {} });
        CHECK(t.messages() == Messages { "main lists a clause twice in notChecked" });
    }
    SECTION("by a lambda")
    {
        t.inFunction(t.add(
            LambdaExpr { .params = { TestTree::param(1, t.i64) }, .captures = {}, .notChecked = repeated },
            t.fun({ t.i64 }, t.i64),
            { t.integer() }));
        CHECK(t.messages() == Messages { "lambda lists a clause twice in notChecked" });
    }
}

TEST_CASE("Validator.built_in_records_have_known_fields")
{
    struct Known
    {
        std::string name;
        std::vector<std::string> fields;
        Primitive type {};    ///< The type of all fields.
        std::string expected; ///< The record as the message shows it.
    };

    auto const known = std::vector<Known> {
        {
            .name = "DateTime",
            .fields = { "year", "month", "day", "hour", "minute", "second", "epoch" },
            .type = Primitive::I64,
            .expected =
                "{ year: i64; month: i64; day: i64; hour: i64; minute: i64; second: i64; epoch: i64 }",
        },
        { .name = "FileMode", .fields = { "bits" }, .type = Primitive::I64, .expected = "{ bits: i64 }" },
        { .name = "Markdown",
          .fields = { "content" },
          .type = Primitive::Str,
          .expected = "{ content: str }" },
        { .name = "Size", .fields = { "bytes" }, .type = Primitive::I64, .expected = "{ bytes: i64 }" },
        {
            .name = "TimeSpan",
            .fields = { "milliseconds" },
            .type = Primitive::I64,
            .expected = "{ milliseconds: i64 }",
        },
    };
    for (auto const& record: known)
    {
        INFO(record.name);
        auto const messagesWith = [&](std::function<void(TestTree&, TypeDecl&)> const& change) {
            auto t = TestTree {};
            auto fields = std::vector<Field> {};
            for (auto const& name: record.fields)
                fields.push_back({ .name = name, .type = t.primitive(record.type) });
            auto decl =
                TypeDecl { .module = "builtin", .name = record.name, .definition = RecordDecl { fields } };
            change(t, decl);
            t.tree.useType(std::move(decl));
            return t.messages();
        };
        auto const wrong =
            Messages { std::format("type '{}' must be the record {}", record.name, record.expected) };

        CHECK(messagesWith([](TestTree&, TypeDecl&) {}).empty());
        CHECK(messagesWith([](TestTree&, TypeDecl& decl) { decl.definition = OpaqueDecl {}; }) == wrong);
        CHECK(messagesWith([](TestTree&, TypeDecl& decl) { decl.definition = UnionDecl {}; }) == wrong);
        CHECK(messagesWith([](TestTree&, TypeDecl& decl) { decl.parameters = 1; }) == wrong);
        CHECK(messagesWith(
                  [](TestTree&, TypeDecl& decl) { std::get<RecordDecl>(decl.definition).fields.pop_back(); })
              == wrong);
        CHECK(messagesWith([](TestTree& t, TypeDecl& decl) {
                  std::get<RecordDecl>(decl.definition).fields.back().type = t.boolean;
              })
              == wrong);
        CHECK(messagesWith([](TestTree&, TypeDecl& decl) {
                  std::get<RecordDecl>(decl.definition).fields.front().name = "other";
              })
              == wrong);
        CHECK(messagesWith([](TestTree&, TypeDecl& decl) { decl.closedBy = BuiltinRef { "close" }; })
              == wrong);
        CHECK(messagesWith([](TestTree&, TypeDecl& decl) {
                  decl.module = "m";
                  decl.definition = OpaqueDecl {};
              }).empty());
    }
}

TEST_CASE("Validator.the_only_opaque_built_in_type_is_FileHandle")
{
    auto t = TestTree {};
    t.tree.useType({ .module = "builtin", .name = "FileHandle", .definition = OpaqueDecl {} });
    t.tree.useType({ .module = "m", .name = "Error", .definition = OpaqueDecl {} });
    CHECK(t.messages().empty());
    t.tree.useType({ .module = "builtin", .name = "Instant", .definition = OpaqueDecl {} });
    CHECK(t.messages() == Messages { "the built-in type 'Instant' cannot be opaque" });
}

TEST_CASE("Validator.force_and_args_have_known_signatures")
{
    auto t = TestTree {};
    auto const content = t.variable(0);
    auto const force = t.fun({ t.lazy(content) }, content);
    auto const args = t.list(t.str);
    auto const wrongForce = Messages {
        "'force' must have type (fun (lazy (var 0)) (var 0)), arity 1, generics (()) and no marks"
    };
    auto const wrongArgs = Messages { "'args' must have type (list str), arity 0, no generics and no marks" };

    SECTION("as the document says")
    {
        t.builtin("force", force, 1, { {} });
        t.builtin("args", args, 0);
        CHECK(t.messages().empty());
    }
    SECTION("force of numbers only")
    {
        t.builtin("force", t.fun({ t.lazy(t.i64) }, t.i64), 1, { {} });
        CHECK(t.messages() == wrongForce);
    }
    SECTION("force with another result")
    {
        t.builtin("force", t.fun({ t.lazy(content) }, t.i64), 1, { {} });
        CHECK(t.messages() == wrongForce);
    }
    SECTION("force as a value")
    {
        t.builtin("force", force, 0, { {} });
        CHECK(t.messages() == wrongForce);
    }
    SECTION("force with a restriction")
    {
        t.builtin("force", force, 1, { { Constraint::Comparable } });
        CHECK(t.messages() == wrongForce);
    }
    SECTION("force with a second generic")
    {
        t.builtin("force", force, 1, { {}, {} });
        CHECK(t.messages() == wrongForce);
    }
    SECTION("force with marks")
    {
        t.builtin("force", force, 1, { {} }, { MarkKind::Overflow });
        CHECK(t.messages() == wrongForce);
    }
    SECTION("args with other elements")
    {
        t.builtin("args", t.list(t.i64), 0);
        CHECK(t.messages() == wrongArgs);
    }
    SECTION("args with a generic")
    {
        t.builtin("args", args, 0, { {} });
        CHECK(t.messages() == wrongArgs);
    }
    SECTION("an import may have the same name")
    {
        t.tree.useModule("m");
        t.tree.useFunction({ .target = ImportRef { .module = "m", .name = "args" },
                             .type = t.i64,
                             .generics = {},
                             .marks = {} });
        CHECK(t.messages().empty());
    }
}

TEST_CASE("Validator.sessions")
{
    using Kept = std::vector<std::optional<std::string>>;

    auto t = TestTree { FileKind::Session, "", "session:2" };
    auto const use = [&](std::string module, bool isMutable, uint32_t arity = 0) {
        auto const type = arity == 0 ? t.i64 : t.fun({ t.i64 }, t.i64);
        t.tree.useFunction({ .target = ImportRef { .module = std::move(module), .name = "x" },
                             .type = type,
                             .arity = arity,
                             .generics = {},
                             .marks = {},
                             .isMutable = isMutable });
    };
    auto const assign = [&](std::string module) {
        auto const target = ImportRef { .module = std::move(module), .name = "x" };
        t.main({ t.add(AssignExpr { target }, t.unit, { t.integer() }) });
    };
    SECTION("a mutable value of an earlier session is assigned to")
    {
        use("session:1", true);
        assign("session:1");
        CHECK(t.messages().empty());
    }
    SECTION("a value that is not mutable is not")
    {
        use("session:1", false);
        assign("session:1");
        CHECK(t.messages() == Messages { "'session:1.x' is not mutable" });
    }
    SECTION("the value has the type of the import")
    {
        use("session:1", true);
        auto const target = ImportRef { .module = "session:1", .name = "x" };
        t.main({ t.add(AssignExpr { target }, t.unit, { t.text() }) });
        CHECK(t.messages() == Messages { "child 1 of assign has type str, expected i64" });
    }
    SECTION("only values of sessions are mutable")
    {
        use("M", true);
        use("session:1", true, 1);
        CHECK(t.messages()
              == Messages { "'M.x' is mutable but not a value of a session",
                            "'session:1.x' is mutable but not a value of a session" });
    }
    SECTION("nothing is imported from the session itself, and no session by an import line")
    {
        use("session:2", false);
        t.tree.useModule("session:1");
        CHECK(t.messages()
              == Messages { "'session:1' cannot be the name of a module",
                            "'session:2.x' is not of an earlier session" });
    }
    SECTION("what is exported")
    {
        for (auto const& [name, outlives, isPrivate]: std::vector<std::tuple<std::string, bool, bool>> {
                 { "x", true, false },
                 { "x", false, false },
                 { "x", true, true },
                 { "x", true, false },
                 { "y", true, false },
                 { "x", true, false },
             })
            t.tree.addBinding({ .name = name,
                                .type = t.i64,
                                .generics = {},
                                .outlivesCommand = outlives,
                                .isPrivate = isPrivate,
                                .definition = Value {} });
        CHECK(exportNamesOf(t.tree) == Kept { "x", std::nullopt, std::nullopt, "x:2", "y", "x:3" });
    }
}

TEST_CASE("Validator.names_of_sessions")
{
    SECTION("a session has one")
    {
        auto const name = GENERATE(as<std::string> {}, "", "session:", "Geometry");
        auto t = TestTree { FileKind::Session, "", name };
        CHECK(t.messages() == Messages { std::format("'{}' is not the name of a session", name) });
        CHECK(!isSessionName(name));
    }
    SECTION("nothing else has one")
    {
        auto t = TestTree { FileKind::Script, "a.endo", "session:1" };
        CHECK(t.messages() == Messages { "'session:1' is not the name of a session" });
    }
    SECTION("no module and no binding has such a name")
    {
        auto t = TestTree { FileKind::Module, "session:1.endo" };
        t.function("x:2", { TestTree::param(0, t.i64) }, t.integer());
        CHECK(t.messages()
              == Messages { "'session:1' cannot be the name of a module",
                            "'x:2' cannot be the name of a binding" });
    }
}

TEST_CASE("Validator.what_only_sessions_use")
{
    auto const fill = [](TestTree& t) {
        t.tree.useFunction({ .target = ImportRef { .module = "session:1", .name = "x" },
                             .type = t.i64,
                             .generics = {},
                             .marks = {} });
        t.tree.useType({ .module = "session:1", .name = "T", .definition = OpaqueDecl {} });
        t.builtin("Prompt.lastExitCode", t.i64, 0);
        t.tree.useCommand("jobs");
        t.tree.useCommand("grep");
    };
    auto session = TestTree { FileKind::Session, "", "session:2" };
    fill(session);
    CHECK(session.messages().empty());

    auto itself = TestTree { FileKind::Session, "", "session:1" };
    fill(itself);
    CHECK(itself.messages()
          == Messages { "'session:1.T' is not of an earlier session",
                        "'session:1.x' is not of an earlier session" });

    auto other = TestTree { GENERATE(FileKind::Script, FileKind::Module), "M.endo" };
    fill(other);
    CHECK(other.messages()
          == Messages { "'session:1.T' is not of an earlier session",
                        "'session:1.x' is not of an earlier session",
                        "'Prompt.lastExitCode' is used outside a session",
                        "the command 'jobs' is used outside a session" });
}

TEST_CASE("Validator.a_mutable_built_in")
{
    auto t = TestTree { FileKind::Session, "", "session:1" };
    t.tree.useFunction(
        { .target = BuiltinRef { "b" }, .type = t.i64, .generics = {}, .marks = {}, .isMutable = true });
    CHECK(t.messages() == Messages { "'b' is mutable but not a value of a session" });
}

TEST_CASE("Validator.what_outlives_a_command_uses_only_what_does_so_too")
{
    auto t = TestTree { FileKind::Session, "", "session:1" };
    auto const value = [&](std::string name, bool outlives, bool isPrivate = false) {
        return t.tree.addBinding({ .name = std::move(name),
                                   .type = t.i64,
                                   .generics = {},
                                   .outlivesCommand = outlives,
                                   .isPrivate = isPrivate,
                                   .definition = Value {} });
    };
    auto const function = [&](bool outlives, BindingId used) {
        t.tree.addBinding({ .name = "f",
                            .type = t.fun({ t.i64 }, t.i64),
                            .generics = {},
                            .outlivesCommand = outlives,
                            .definition = Function { .params = { TestTree::param(0, t.i64) },
                                                     .body = t.topLevel(used, t.i64),
                                                     .captures = {},
                                                     .notChecked = {},
                                                     .group = {} } });
    };
    SECTION("a function")
    {
        auto const brief = value("brief", false);
        function(true, brief);
        t.main({ t.init(brief, t.integer()) });
        CHECK(t.messages() == Messages { "'f' outlives its command, but uses 'brief', which does not" });
    }
    SECTION("a function that ends with the command can use everything")
    {
        auto const brief = value("brief", false);
        function(false, brief);
        t.main({ t.init(brief, t.integer()) });
        CHECK(t.messages().empty());
    }
    SECTION("a private binding is kept, but not exported")
    {
        auto const hidden = value("hidden", true, true);
        function(true, hidden);
        t.main({ t.init(hidden, t.integer()) });
        CHECK(t.messages().empty());
        CHECK(exportNamesOf(t.tree) == std::vector<std::optional<std::string>> { std::nullopt, "f" });
    }
    SECTION("a direct call")
    {
        t.function("brief", { TestTree::param(0, t.i64) }, t.integer());
        auto const kept = value("kept", true);
        t.main({ t.init(kept, t.call(TopLevelRef { BindingId { 0 } }, t.i64, { t.integer() })) });
        CHECK(t.messages() == Messages { "'kept' outlives its command, but uses 'brief', which does not" });
    }
    SECTION("what is assigned to a variable")
    {
        auto const brief = value("brief", false);
        auto const kept = t.tree.addBinding({ .name = "kept",
                                              .type = t.i64,
                                              .generics = {},
                                              .isMutable = true,
                                              .outlivesCommand = true,
                                              .definition = Value {} });
        auto const earlier = ImportRef { .module = "session:0", .name = "x" };
        t.tree.useFunction(
            { .target = earlier, .type = t.i64, .generics = {}, .marks = {}, .isMutable = true });
        t.main({ t.init(brief, t.integer()),
                 t.init(kept, t.integer()),
                 t.add(AssignExpr { TopLevelRef { kept } }, t.unit, { t.topLevel(brief, t.i64) }),
                 t.add(AssignExpr { earlier }, t.unit, { t.topLevel(brief, t.i64) }) });
        CHECK(t.messages()
              == Messages { "'kept' outlives its command, but uses 'brief', which does not",
                            "'session:0.x' outlives its command, but uses 'brief', which does not" });
    }
    SECTION("a function given to the shell")
    {
        auto const brief =
            t.tree.addBinding({ .name = "brief", .type = t.str, .generics = {}, .definition = Value {} });
        auto const text = t.fun({ t.unit }, t.str);
        auto const set = t.builtin("Prompt.setFunction", t.fun({ t.str, text }, t.unit), 2);
        t.main({ t.init(brief, t.text()),
                 t.call(set,
                        t.unit,
                        { t.text(), t.lambda({ TestTree::param(0, t.unit) }, t.topLevel(brief, t.str)) }) });
        CHECK(
            t.messages()
            == Messages { "a function of the shell outlives its command, but uses 'brief', which does not" });
    }
    SECTION("a value")
    {
        auto const brief = value("brief", false);
        auto const kept = value("kept", true);
        t.main({ t.init(brief, t.integer()), t.init(kept, t.topLevel(brief, t.i64)) });
        CHECK(t.messages() == Messages { "'kept' outlives its command, but uses 'brief', which does not" });
    }
    SECTION("the function that closes a resource")
    {
        auto const door = t.named("session:1", "Door");
        t.tree.addTypeDecl({ .module = "session:1",
                             .name = "Door",
                             .closedBy = TopLevelRef { BindingId { 0 } },
                             .definition = RecordDecl {} });
        t.function("close", { TestTree::param(0, door) }, t.nothing());
        auto const kept = t.tree.addBinding({ .name = "kept",
                                              .type = door,
                                              .generics = {},
                                              .outlivesCommand = true,
                                              .definition = Value {} });
        t.tree.setMain({ .statements = { t.init(kept, t.add(RecordExpr {}, door)) },
                         .notChecked = {},
                         .cleanup = { { .binding = kept, .close = TopLevelRef { BindingId { 0 } } } } });
        CHECK(t.messages()
              == Messages { "the closing function of 'session:1.Door' is not exported",
                            "'kept' outlives its command, but 'close', which closes it, does not" });
    }
}

TEST_CASE("Validator.the_closing_function_of_a_session_is_exported")
{
    auto t = TestTree { FileKind::Session, "", "session:1" };
    auto const door = t.named("session:1", "Door");
    t.tree.addTypeDecl({ .module = "session:1",
                         .name = "Door",
                         .closedBy = TopLevelRef { BindingId { 0 } },
                         .definition = RecordDecl {} });
    auto const isPrivate = GENERATE(true, false);
    t.tree.addBinding({ .name = "close",
                        .type = t.fun({ door }, t.unit),
                        .generics = {},
                        .outlivesCommand = true,
                        .isPrivate = isPrivate,
                        .definition = Function { .params = { TestTree::param(0, door) },
                                                 .body = t.nothing(),
                                                 .captures = {},
                                                 .notChecked = {},
                                                 .group = {} } });
    CHECK(t.messages()
          == (isPrivate ? Messages { "the closing function of 'session:1.Door' is not exported" }
                        : Messages {}));
}

TEST_CASE("Tree.what_a_module_exports")
{
    auto t = TestTree { FileKind::Module, "M.endo" };
    for (auto const isPrivate: { false, true, false })
        t.tree.addBinding(
            { .name = "x", .type = t.i64, .generics = {}, .isPrivate = isPrivate, .definition = Value {} });
    CHECK(exportNamesOf(t.tree) == std::vector<std::optional<std::string>> { "x", std::nullopt, "x" });
}
