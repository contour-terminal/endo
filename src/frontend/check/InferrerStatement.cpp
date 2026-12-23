// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <functional>
#include <span>
#include <string>
#include <utility>
#include <variant>

#include <frontend/check/Inferrer.hpp>
#include <frontend/check/NumberText.hpp>

/// Statements, and the walk over a file.
namespace endo::frontend
{

namespace
{
    using typedtree::Primitive;
}

InferredTypes Inferrer::run() &&
{
    _exits.push_back(
        _file.kind == typedtree::FileKind::Script
            ? Exit { .kind = ExitKind::Script, .type = _unifier.any() }
            : Exit { .kind = ExitKind::Nothing, .name = "a file that is no script, outside of functions" });
    declareTypes();
    visitAll(_file.file.statements);
    for (auto const& [literal, type]: _numbers)
    {
        auto const& number = std::get<syntax::NumberLit>(literal->node);
        if (_unifier.kind(type) != TermKind::Primitive || fits(number.text, _unifier.primitiveOf(type)))
            continue;
        auto const name = primitiveInfo(_unifier.primitiveOf(type)).name;
        _errors.report(literal->range,
                       std::format("{} does not fit in {}", number.text, name),
                       formOf(number.text) == NumberForm::Whole
                           ? "write a smaller number, or a type that is large enough, as in (x: bigint)"
                           : "write a smaller number");
    }

    // Values with a condition do not differ from others when the program runs.
    if (_declared.hasAliases())
    {
        for (auto& type: _result.typeOf)
            type = type.transform([&](TermId known) { return _aliases.erased(known); });
        for (auto& [node, arguments]: _result.typeArguments)
            for (auto& argument: arguments)
                argument = _aliases.erased(argument);
    }
    return std::move(_result);
}

void Inferrer::deeper(std::function<void()> const& body)
{
    auto const firstNumber = _unifier.numberCount();
    ++_level;
    body();
    --_level;
    _unifier.settleNumbers(firstNumber, _level);
}

void Inferrer::visitAll(std::span<syntax::StmtPtr const> statements)
{
    for (auto const& each: statements)
        statement(*each);
}

void Inferrer::statement(syntax::Stmt const& statement)
{
    std::visit([&](auto const& node) { visit(statement, node); }, statement.node);
}

void Inferrer::visit(syntax::Stmt const& /*statement*/, syntax::ExprStmt const& node)
{
    deeper([&] { checkUnused(*node.expr); });
}

void Inferrer::checkUnused(syntax::Expr const& expr)
{
    auto const type = infer(expr);
    auto const kind = _unifier.kind(type);
    if (kind == TermKind::Variable && !_unifier.isNumber(type))
    {
        // Such as `exit 1`, which has any type.
        give(expr, primitive(Primitive::Unit), type);
        return;
    }
    if (kind != TermKind::Function || !_unifier.is(_unifier.part(type, 0), Primitive::Unit))
        return;
    auto const* const name = std::get_if<syntax::Name>(&expr.node);
    _errors.report(expr.range,
                   "this function is not called",
                   name == nullptr ? std::string { "write () behind it to call it" }
                                   : std::format("write '{} ()' to call it", name->name));
}

void Inferrer::visit(syntax::Stmt const& /*statement*/, syntax::ModuleDecl const& module)
{
    auto const* const block = std::get_if<syntax::Block>(&module.body->node);
    if (block == nullptr)
        return;
    auto const outside = _modulePath.size();
    _modulePath += module.name.name + ".";
    visitAll(block->statements);
    _modulePath.resize(outside);
}

void Inferrer::visit(syntax::Stmt const& /*statement*/, syntax::While const& loop)
{
    deeper([&] {
        check(*loop.condition, primitive(Primitive::Bool));
        checkLoopBody(loop.clauses, *loop.body);
    });
}

void Inferrer::visit(syntax::Stmt const& /*statement*/, syntax::For const& loop)
{
    deeper([&] {
        auto const source = inferPlain(*loop.source);
        auto const element = fresh();
        auto const isSequence = _unifier.kind(source) == TermKind::Seq;
        auto const expected = _unifier.make(isSequence ? TermKind::Seq : TermKind::List, { element });
        give(*loop.source, expected, source);
        bind(*loop.pattern, element);
        checkLoopBody(loop.clauses, *loop.body);
    });
}

void Inferrer::checkLoopBody(syntax::Clauses const& clauses, syntax::Expr const& body)
{
    checkClauses(clauses, {});
    check(body, primitive(Primitive::Unit));
}

void Inferrer::visit(syntax::Stmt const& /*statement*/, syntax::Assert const& node)
{
    deeper([&] { checkClause(*node.condition); });
}

void Inferrer::visit(syntax::Stmt const& /*statement*/, syntax::Assume const& node)
{
    deeper([&] {
        checkClause(*node.condition);
        check(*node.reason, primitive(Primitive::Str));
    });
}

} // namespace endo::frontend
