// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

#include <typedtree/Tree.hpp>
#include <typedtree/Validator.hpp>

/// @file TestTree.hpp
/// Shortcuts to build typed trees by hand in tests.

namespace endo::typedtree::test
{

using Messages = std::vector<std::string>;

/// @return The messages of all errors that validate() finds.
inline Messages messagesOf(Tree const& tree)
{
    auto messages = Messages {};
    std::ranges::transform(validate(tree), std::back_inserter(messages), &ValidationError::message);
    return messages;
}

/// A tree under construction, with names for common types and nodes.
struct TestTree
{
    static constexpr auto Range = SourceRange { .line = 1, .column = 1, .endLine = 1, .endColumn = 2 };

    explicit TestTree(FileKind kind = FileKind::Script,
                      std::string fileName = "test.endo",
                      std::string sessionName = {}):
        tree { std::move(fileName), kind, std::move(sessionName) }
    {
    }

    Tree tree;
    TypeId unit = primitive(Primitive::Unit);
    TypeId i64 = primitive(Primitive::I64);
    TypeId u8 = primitive(Primitive::U8);
    TypeId f64 = primitive(Primitive::F64);
    TypeId f32 = primitive(Primitive::F32);
    TypeId bigint = primitive(Primitive::BigInt);
    TypeId boolean = primitive(Primitive::Bool);
    TypeId str = primitive(Primitive::Str);

    TypeId primitive(Primitive which) { return tree.types().intern(PrimitiveType { which }); }

    TypeId variable(uint32_t index) { return tree.types().intern(TypeVariable { index }); }

    TypeId list(TypeId element) { return tree.types().intern(ListType { element }); }

    TypeId option(TypeId value) { return tree.types().intern(OptionType { value }); }

    TypeId result(TypeId ok, TypeId error)
    {
        return tree.types().intern(ResultType { .ok = ok, .error = error });
    }

    TypeId tuple(std::vector<TypeId> elements)
    {
        return tree.types().intern(TupleType { std::move(elements) });
    }

    TypeId ref(TypeId value) { return tree.types().intern(RefType { value }); }

    TypeId lazy(TypeId value) { return tree.types().intern(LazyType { value }); }

    TypeId seq(TypeId element) { return tree.types().intern(SeqType { element }); }

    TypeId named(std::string module, std::string name, std::vector<TypeId> arguments = {})
    {
        return tree.types().intern(NamedType {
            .module = std::move(module), .name = std::move(name), .arguments = std::move(arguments) });
    }

    /// @return The curried type of a function.
    TypeId fun(std::vector<TypeId> const& parameters, TypeId result)
    {
        for (auto const parameter: parameters | std::views::reverse)
            result = tree.types().intern(FunctionType { .parameter = parameter, .result = result });
        return result;
    }

    /// Adds an expression, with a new mark for each kind given.
    ExprId add(ExprKind kind,
               TypeId type,
               std::vector<ExprId> children = {},
               std::vector<MarkKind> const& marks = {})
    {
        auto ids = std::vector<MarkId> {};
        for (auto const mark: marks)
            ids.push_back(tree.addMark({ .kind = mark, .range = Range }));
        return tree.addExpr({ .kind = std::move(kind),
                              .type = type,
                              .range = Range,
                              .children = std::move(children),
                              .marks = std::move(ids) });
    }

    PatternId pattern(PatternKind kind, TypeId type, std::vector<PatternId> children = {})
    {
        return tree.addPattern(
            { .kind = std::move(kind), .type = type, .range = Range, .children = std::move(children) });
    }

    PatternId any(TypeId type) { return pattern(WildcardPattern {}, type); }

    PatternId bind(uint32_t local, TypeId type)
    {
        return pattern(BindPattern { .local = LocalId { local }, .name = "p" }, type);
    }

    ExprId integer(std::string value = "1") { return add(IntExpr { std::move(value) }, i64); }

    ExprId text(std::string value = "a") { return add(StringExpr { std::move(value) }, str); }

    ExprId flag() { return add(BoolExpr { true }, boolean); }

    ExprId nothing() { return add(UnitExpr {}, unit); }

    ExprId local(uint32_t number, TypeId type) { return add(LocalExpr { LocalId { number } }, type); }

    ExprId topLevel(BindingId binding, TypeId type)
    {
        return add(TopLevelExpr { .target = { binding }, .typeArguments = {} }, type);
    }

    ExprId let(uint32_t number, ExprId value)
    {
        return add(LetExpr { .local = LocalId { number }, .name = "v" }, unit, { value });
    }

    ExprId init(BindingId binding, ExprId value)
    {
        return add(InitTopLevelExpr { binding }, unit, { value });
    }

    ExprId call(Target target, TypeId type, std::vector<ExprId> arguments = {})
    {
        return add(
            CallDirectExpr { .target = std::move(target), .typeArguments = {} }, type, std::move(arguments));
    }

    ExprId tailCall(Target target, TypeId type, std::vector<ExprId> arguments = {})
    {
        return add(CallDirectExpr { .target = std::move(target),
                                    .typeArguments = {},
                                    .position = CallPosition::Tail },
                   type,
                   std::move(arguments));
    }

    /// @return A block with the type of its last child.
    ExprId block(std::vector<ExprId> children, std::vector<LocalCleanup> cleanup = {})
    {
        auto const type = tree.expr(children.back()).type;
        return add(BlockExpr { std::move(cleanup) }, type, std::move(children));
    }

    /// @return A lambda with the type that follows from its parameters and body.
    ExprId lambda(std::vector<Param> params, ExprId body, std::vector<LocalId> captures = {})
    {
        auto const type = functionType(params, body);
        return add(
            LambdaExpr { .params = std::move(params), .captures = std::move(captures), .notChecked = {} },
            type,
            { body });
    }

    /// @return A match on an i64 with one arm that matches anything.
    ExprId matchOf(ExprId value, std::vector<Arm> arms, TypeId type)
    {
        return add(MatchExpr { std::move(arms) }, type, { value });
    }

    static Param param(uint32_t number, TypeId type)
    {
        return { .local = LocalId { number }, .name = "x", .type = type };
    }

    TypeId functionType(std::vector<Param> const& params, ExprId body)
    {
        auto parameters = std::vector<TypeId> {};
        std::ranges::transform(params, std::back_inserter(parameters), &Param::type);
        return fun(parameters, tree.expr(body).type);
    }

    /// Declares a function with the type that follows from its parameters and body.
    BindingId function(std::string name,
                       std::vector<Param> params,
                       ExprId body,
                       std::vector<Generic> generics = {},
                       std::optional<BindingId> group = {})
    {
        auto const type = functionType(params, body);
        return tree.addBinding({ .name = std::move(name),
                                 .type = type,
                                 .generics = std::move(generics),
                                 .definition = Function { .params = std::move(params),
                                                          .body = body,
                                                          .captures = {},
                                                          .notChecked = {},
                                                          .group = group } });
    }

    /// Declares a function `f` whose parameter is local 0, an i64.
    BindingId inFunction(ExprId body) { return function("f", { param(0, i64) }, body); }

    BindingId value(std::string name, TypeId type)
    {
        return tree.addBinding(
            { .name = std::move(name), .type = type, .generics = {}, .definition = Value {} });
    }

    void main(std::vector<ExprId> statements, std::vector<BindingCleanup> cleanup = {})
    {
        tree.setMain(
            { .statements = std::move(statements), .notChecked = {}, .cleanup = std::move(cleanup) });
    }

    /// Lists a built-in.
    BuiltinRef builtin(std::string name,
                       TypeId type,
                       uint32_t arity,
                       std::vector<Generic> generics = {},
                       std::vector<MarkKind> marks = {})
    {
        tree.useFunction({ .target = BuiltinRef { name },
                           .type = type,
                           .arity = arity,
                           .generics = std::move(generics),
                           .marks = std::move(marks) });
        return { std::move(name) };
    }

    /// Lists the built-in type `Error` and returns it.
    TypeId error()
    {
        return builtinRecord("Error",
                             { { .name = "code", .type = i64 }, { .name = "message", .type = str } });
    }

    /// Lists a built-in record type.
    /// @return The type.
    TypeId builtinRecord(std::string name, std::vector<Field> fields)
    {
        auto const type = named("builtin", name);
        tree.useType(
            { .module = "builtin", .name = std::move(name), .definition = RecordDecl { std::move(fields) } });
        return type;
    }

    /// Lists the built-in type `Size` and returns it.
    TypeId size() { return builtinRecord("Size", { { .name = "bytes", .type = i64 } }); }

    /// Lists the built-in type `DateTime` and returns it.
    TypeId dateTime()
    {
        auto fields = std::vector<Field> {};
        for (auto const* const name: { "year", "month", "day", "hour", "minute", "second", "epoch" })
            fields.push_back({ .name = name, .type = i64 });
        return builtinRecord("DateTime", std::move(fields));
    }

    /// Declares a disposable type `File` and its closing function, the built-in `close`.
    /// @return The type.
    TypeId file()
    {
        auto const type = named("", "File");
        builtin("close", fun({ type }, unit), 1);
        tree.addTypeDecl({ .module = "",
                           .name = "File",
                           .closedBy = BuiltinRef { "close" },
                           .definition = OpaqueDecl {} });
        builtin("open", fun({ unit }, type), 1);
        return type;
    }

    /// @return A call that opens a `File`. Needs file() before.
    ExprId open() { return call(BuiltinRef { "open" }, named("", "File"), { nothing() }); }

    [[nodiscard]] Messages messages() const { return messagesOf(tree); }
};

/// An expression that breaks one rule, built as the body of a function `f` whose parameter is local 0, an
/// i64.
struct BrokenBody
{
    std::string rule;                       ///< What is broken; the name of the test section.
    std::function<ExprId(TestTree&)> build; ///< Builds the body.
    std::string message;                    ///< The only error expected.
};

} // namespace endo::typedtree::test
