// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <ranges>

#include <frontend/check/Lowerer.hpp>
#include <frontend/syntax/Table.hpp>
#include <typedtree/Validator.hpp>

/// The tree, types and locals.
namespace endo::frontend
{

using typedtree::Primitive;

namespace
{
    /// The clause of the tree for one of the source.
    struct ClauseRow
    {
        syntax::ClauseKind source;
        typedtree::ClauseKind tree;
    };

    constexpr auto ClauseRows = std::to_array<ClauseRow>({
        { .source = syntax::ClauseKind::Requires, .tree = typedtree::ClauseKind::Requires },
        { .source = syntax::ClauseKind::Ensures, .tree = typedtree::ClauseKind::Ensures },
        { .source = syntax::ClauseKind::Invariant, .tree = typedtree::ClauseKind::Invariant },
        { .source = syntax::ClauseKind::Decreases, .tree = typedtree::ClauseKind::Decreases },
    });

    /// @return The types of a file as they are in its tree: those that a module declares have its name.
    [[nodiscard]] typedtree::TypeTable withModule(typedtree::TypeTable const& types,
                                                  std::string const& module)
    {
        if (module.empty())
            return types;
        auto result = typedtree::TypeTable {};
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(types.size())))
        {
            auto type = types[TypeId { index }];
            if (auto* const named = std::get_if<typedtree::NamedType>(&type);
                named != nullptr && named->module.empty())
                named->module = module;
            // Each type keeps its number, since the parts stand in front of it in both tables.
            std::ignore = result.intern(std::move(type));
        }
        return result;
    }
} // namespace

Lowerer::Lowerer(TypedFile const& file,
                 Catalogue const& catalogue,
                 ModuleExports const& imported,
                 Diagnostics& diagnostics):
    _file { file },
    _diagnostics { diagnostics },
    _imported { imported },
    _tree { file.resolved.file.name, file.resolved.kind },
    _declarations { file, imported, _tree },
    _uses { catalogue, _declarations, _tree }
{
    _tree.types() = withModule(file.types, _declarations.ownModule());
    _unit = primitive(Primitive::Unit);
    _topLevel.resize(file.resolved.bindings.size());
    _body.frames.emplace_back();
}

std::optional<typedtree::Tree> Lowerer::run() &&
{
    collectTopLevel(_file.resolved.file.statements);
    lowerTop(_file.resolved.file.statements);
    if (!_reported.empty() || !_mixedPatterns.empty())
        return std::nullopt;
    _tree.setMain({ .statements = std::move(_main),
                    .notChecked = clausesOf(_body.frames.front()),
                    .cleanup = std::move(_cleanup) });
    return std::move(_tree);
}

ExprId Lowerer::add(typedtree::ExprKind kind, TypeId type, SourceRange range, std::vector<ExprId> children)
{
    ++_exprCount;
    if (!_uses.type(type))
        notSupported(range, not_lowered::BuiltinTypes);
    auto expr = typedtree::Expr {
        .kind = std::move(kind), .type = type, .range = range, .children = std::move(children), .marks = {}
    };
    for (auto const mark: typedtree::requiredMarks(_tree, expr))
        expr.marks.push_back(_tree.addMark({ .kind = mark, .range = range }));
    return _tree.addExpr(std::move(expr));
}

ExprId Lowerer::unitAt(SourceRange range)
{
    return add(typedtree::UnitExpr {}, _unit, range);
}

TypeId Lowerer::primitive(Primitive type)
{
    return _tree.types().intern(typedtree::PrimitiveType { type });
}

TypeId Lowerer::typeOf(syntax::NodeId node)
{
    auto const known = _file.typeOf.find(node);
    return known == _file.typeOf.end() ? _unit : replaced(known->second);
}

std::vector<TypeId> Lowerer::typeArgumentsOf(syntax::NodeId node)
{
    auto const known = _file.typeArguments.find(node);
    auto arguments = known == _file.typeArguments.end() ? std::vector<TypeId> {} : known->second;
    for (auto& argument: arguments)
        argument = replaced(argument);
    return arguments;
}

TypeId Lowerer::replaced(TypeId type)
{
    auto& [variables, types] = _body.replacement;
    if (variables.empty())
        return type;
    if (auto const known = types.find(type); known != types.end())
        return known->second;
    auto const old = _tree.types()[type];
    auto result = type;
    if (auto const* const variable = std::get_if<typedtree::TypeVariable>(&old))
    {
        if (auto const known = variables.find(variable->index); known != variables.end())
            result = known->second;
    }
    else if (auto parts = typedtree::partsOf(old); !parts.empty())
    {
        for (auto& part: parts)
            part = replaced(part);
        result = _tree.types().intern(withParts(old, parts));
    }
    types.emplace(type, result);
    return result;
}

TypeId Lowerer::resultOf(TypeId type, std::size_t parameters) const
{
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, parameters))
        if (auto const* const function = typeAs<typedtree::FunctionType>(type))
            type = function->result;
    return type;
}

bool Lowerer::isText(TypeId type) const
{
    auto const* const known = typeAs<typedtree::PrimitiveType>(type);
    return known != nullptr && known->primitive == Primitive::Str;
}

Target const* Lowerer::targetOf(syntax::NodeId node) const
{
    auto const target = _file.resolved.targets.find(node);
    return target == _file.resolved.targets.end() ? nullptr : &target->second;
}

TopLevelRef const* Lowerer::topLevelOf(syntax::NodeId node) const
{
    auto const* const target = targetOf(node);
    return target == nullptr ? nullptr : std::get_if<TopLevelRef>(target);
}

LocalId Lowerer::newLocal(TypeId type, bool isMutable)
{
    if (!_uses.type(type))
        notSupported({ .line = 1, .column = 1, .endLine = 1, .endColumn = 1 }, not_lowered::BuiltinTypes);
    auto const local = LocalId { static_cast<uint32_t>(_body.locals.size()) };
    _body.locals.push_back(
        { .type = type, .frame = _body.frames.size() - 1, .isMutable = isMutable, .fixedArguments = {} });
    return local;
}

LocalId Lowerer::bindName(syntax::Pattern const& name, bool isMutable)
{
    auto const local = newLocal(typeOf(name.id), isMutable);
    if (auto const* const target = targetOf(name.id))
        if (auto const* const source = std::get_if<LocalRef>(target))
            _body.names.insert_or_assign(source->local, local);
    return local;
}

void Lowerer::noteUse(LocalId local)
{
    auto const frame = _body.locals.at(std::to_underlying(local)).frame;
    for (auto& inside: _body.frames | std::views::drop(frame + 1))
        inside.captures.insert(local);
}

ExprId Lowerer::localAt(LocalId local, SourceRange range)
{
    noteUse(local);
    return add(typedtree::LocalExpr { local }, _body.locals.at(std::to_underlying(local)).type, range);
}

void Lowerer::notSupported(SourceRange range, std::string_view what)
{
    if (_reported.insert(what).second)
        _diagnostics.error(range, std::format("not supported yet: {}", what));
}

ExprId Lowerer::lost(SourceRange range, std::string_view what)
{
    notSupported(range, what);
    return unitAt(range);
}

void Lowerer::leaveOut(syntax::Clauses const& clauses)
{
    for (auto const& clause: clauses.conditions)
        leaveOut(syntax::findRow(ClauseRows, clause.kind, &ClauseRow::source)->tree);
}

void Lowerer::leaveOutConditionOf(TypeId type, std::string const& caseName)
{
    auto const* const named = typeAs<typedtree::NamedType>(type);
    auto const* const conditions = named == nullptr ? nullptr : findConditions(*named);
    if (conditions != nullptr && (conditions->contains("") || conditions->contains(caseName)))
        leaveOut(typedtree::ClauseKind::Where);
}

TypeConditions const* Lowerer::findConditions(typedtree::NamedType const& type) const
{
    if (type.module == _declarations.ownModule())
    {
        auto const known = _conditions.find(type.name);
        return known == _conditions.end() ? nullptr : &known->second;
    }
    auto const* const module = _declarations.findModule(type.module);
    if (module == nullptr)
        return nullptr; // A built-in type has none.
    auto const known = module->types.find(type.name);
    return known == module->types.end() ? nullptr : &known->second.conditions;
}

void Lowerer::leaveOutCondition(syntax::TypePtr const& type)
{
    if (type && hasCondition(*type))
        leaveOut(typedtree::ClauseKind::Where);
}

std::vector<typedtree::ClauseKind> Lowerer::clausesOf(Frame const& frame)
{
    return { frame.notChecked.begin(), frame.notChecked.end() };
}

} // namespace endo::frontend
