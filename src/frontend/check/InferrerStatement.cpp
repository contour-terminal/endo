// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <functional>
#include <span>
#include <string>
#include <string_view>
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

    /// @param text A number that does not fit.
    /// @param type Its type.
    /// @return What to write instead.
    [[nodiscard]] std::string fittingHint(std::string_view text, Primitive type)
    {
        auto const isUnsigned = primitiveInfo(type).numberClass == typedtree::NumberClass::Unsigned;
        if (isUnsigned && text.starts_with('-'))
            return "write a type that has negative numbers, as in (x: i64)";
        if (formOf(text) == NumberForm::Fraction)
            return "write a number closer to 0";
        return "write a number closer to 0, or a type that is large enough, as in (x: bigint)";
    }
} // namespace

InferredTypes Inferrer::run() &&
{
    _exits.push_back(_file.kind == typedtree::FileKind::Module
                         ? Exit { .kind = ExitKind::Nothing, .name = "a module, outside of functions" }
                         : Exit { .kind = ExitKind::File, .type = _unifier.any() });
    declareTypes();
    findClosedTypes();
    defineImports();
    visitAll(_file.file.statements);
    checkClosings();
    // Nobody can write the type of the elements of a list that a call leaves out, and it has none.
    for (auto const element: _emptyRests)
        if (_unifier.kind(element) == TermKind::Variable
            && _unifier.state(element).level != Unifier::GenericLevel)
            expect(element, primitive(Primitive::Unit));
    for (auto const& [literal, type]: _numbers)
    {
        auto const& number = std::get<syntax::NumberLit>(literal->node);
        if (_unifier.kind(type) != TermKind::Primitive || fits(number.text, _unifier.primitiveOf(type)))
            continue;
        auto const primitive = _unifier.primitiveOf(type);
        _errors.report(literal->range,
                       std::format("{} does not fit in {}", number.text, primitiveInfo(primitive).name),
                       fittingHint(number.text, primitive));
    }

    // Values with a condition do not differ from others when the program runs.
    if (_declared.hasAliases())
    {
        for (auto const& [index, type]: std::views::enumerate(_result.typeOf))
        {
            if (!type)
                continue;
            if (auto name = _aliases.nameIfAlias(*type))
                _result.conditions.emplace(static_cast<syntax::NodeId>(index), *std::move(name));
            type = _aliases.erased(*type);
        }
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
    auto const visitNode = [&](auto const& node) {
        visit(statement, node);
    };
    if (_level > 0)
    {
        std::visit(visitNode, statement.node);
        return;
    }
    // A type variable that a statement at the top level names is not known behind it.
    _tickNames.push_back({ .level = _level + 1, .types = {}, .values = {} });
    std::visit(visitNode, statement.node);
    _tickNames.pop_back();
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
    if (kind != TermKind::Function
        || (fixedArgumentsOf(expr) != 0U && !_unifier.is(_unifier.part(type, 0), Primitive::Unit)))
        return;
    auto const* const name = std::get_if<syntax::Name>(&expr.node);
    _errors.report(expr.range,
                   "this function is not called",
                   name == nullptr ? std::string { "write () behind it to call it" }
                                   : std::format("write '{} ()' to call it", name->name));
    giveUp(expr, type);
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
        checkClauses(loop.clauses, std::nullopt);
        check(*loop.body, primitive(Primitive::Unit));
    });
}

void Inferrer::visit(syntax::Stmt const& /*statement*/, syntax::For const& loop)
{
    deeper([&] {
        bind(*loop.pattern, checkSource(*loop.source));
        checkClauses(loop.clauses, std::nullopt);
        check(*loop.body, primitive(Primitive::Unit));
    });
}

} // namespace endo::frontend
