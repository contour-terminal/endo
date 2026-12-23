// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/Inferrer.hpp>
#include <frontend/syntax/Table.hpp>

/// Unions, and types with a condition.
namespace endo::frontend
{

InferredScheme const* Inferrer::caseScheme(CaseRef const& ref)
{
    if (ref.type.module == BuiltinModule && isLanguageType(ref.type.name))
        return _builtins.unionCase(ref.name);
    auto const* const type = _declared.findUnion({ .module = ref.type.module, .name = ref.type.name });
    auto const* const found = type == nullptr ? nullptr : type->find(ref.name);
    return found == nullptr ? nullptr : &found->make;
}

std::optional<TermId> Inferrer::unionField(syntax::Expr const& expr,
                                           DeclaredUnion const& type,
                                           std::string_view name,
                                           TermId base)
{
    auto fields = std::vector<DeclaredField const*> {};
    for (auto const& each: type.cases)
        if (auto const* const part = syntax::findRow(each.parts, name, &DeclaredField::name))
            fields.push_back(part);
    if (fields.size() < type.cases.size())
    {
        _errors.report(expr.range,
                       std::format("not every case of '{}' has the field '{}'", type.name.name, name),
                       "use 'match'");
        return std::nullopt;
    }
    auto common = fieldOf(*fields.front(), base);
    for (auto const* const field: fields)
    {
        auto const next = fieldOf(*field, base);
        auto const both = _aliases.join(common, next);
        if (!both)
        {
            _errors.report(
                expr.range,
                std::format("the field '{}' has different types in the cases of '{}'", name, type.name.name),
                "use 'match'");
            return std::nullopt;
        }
        common = *both;
    }
    return common;
}

bool Inferrer::checkContent(SourceRange range, TermId content)
{
    if (_typeUse == TypeUse::Declare)
        return true; // It is looked at again.
    for (auto const part: _unifier.partsFirst(content))
        if (!_unifier.meetsItself(part, TypeLimit::FunctionFree))
        {
            _errors.mismatch(
                range,
                content,
                content,
                { .kind = UnifyError::Kind::Limit, .limit = TypeLimit::FunctionFree, .culprit = part });
            return false;
        }
    return true;
}

bool Inferrer::reportMissingConversion(syntax::Expr const& expr, TermId expected, TermId actual)
{
    auto const* const alias =
        _unifier.kind(expected) == TermKind::Named ? _declared.findAlias(_unifier.nameOf(expected)) : nullptr;
    if (alias == nullptr || !_aliases.fit(_aliases.plain(expected), actual))
        return false;
    auto write = TermWriter { _unifier };
    _errors.report(valueOf(expr).range,
                   std::format("expected {}, got {}", write(expected), write(actual)),
                   std::format("convert it with '{}'", toString(alias->name)));
    return true;
}

} // namespace endo::frontend
