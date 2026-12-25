// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/ClosestName.hpp>
#include <frontend/check/Inferrer.hpp>
#include <frontend/syntax/Table.hpp>

/// Records, and what stands behind a dot.
namespace endo::frontend
{

namespace
{
    using typedtree::Primitive;

    /// A name behind a `.` that is a part of a value of the language, and no field of a record.
    struct PartProperty
    {
        std::string_view name; ///< The name.
        TermKind of;           ///< The type that has it.
        std::size_t part;      ///< Which part of that type it has.
    };

    constexpr auto PartProperties = std::to_array<PartProperty>({
        { .name = "value", .of = TermKind::Ref, .part = 0 },
        { .name = "fst", .of = TermKind::Tuple, .part = 0 },
        { .name = "snd", .of = TermKind::Tuple, .part = 1 },
        { .name = "trd", .of = TermKind::Tuple, .part = 2 },
    });

    /// A name behind a `.` that tells which case a value of the language is.
    struct CaseProperty
    {
        std::string_view name; ///< The name.
        TermKind of;           ///< The type that has it.
    };

    constexpr auto CaseProperties = std::to_array<CaseProperty>({
        { .name = "isSome", .of = TermKind::Option },
        { .name = "isNone", .of = TermKind::Option },
        { .name = "isOk", .of = TermKind::Result },
        { .name = "isError", .of = TermKind::Result },
    });

    /// A module whose functions take the value of a type as their last argument.
    struct MemberModule
    {
        TermKind of;             ///< The type.
        std::string_view name;   ///< The name of the type in the catalogue; empty if `of` tells enough.
        std::string_view module; ///< The module.
    };

    constexpr auto MemberModules = std::to_array<MemberModule>({
        { .of = TermKind::Option, .name = {}, .module = "Option" },
        { .of = TermKind::Named, .name = "FileMode", .module = "FileMode" },
    });

    /// A record whose fields depend on each other, so that a program must not choose them.
    struct SealedRecord
    {
        std::string_view name;  ///< The type in the catalogue.
        std::string_view maker; ///< The function that makes a value.
    };

    constexpr auto SealedRecords = std::to_array<SealedRecord>({
        { .name = "DateTime", .maker = "DateTime.fromEpoch" },
    });

    /// @return Some names for a message, `, ` in between.
    [[nodiscard]] std::string joined(std::span<std::string_view const> names)
    {
        constexpr auto MaxNames = std::size_t { 5 };
        auto text = std::string {};
        for (auto const name: names | std::views::take(MaxNames))
            text += std::format("{}{}", text.empty() ? "" : ", ", name);
        return names.size() > MaxNames ? text + ", …" : text;
    }

    template <typename Field>
    [[nodiscard]] std::vector<std::string_view> namesOf(std::vector<Field> const& fields)
    {
        return fields
               | std::views::transform([](Field const& field) { return std::string_view { field.name }; })
               | std::ranges::to<std::vector>();
    }
} // namespace

// {{{ Which record it is

DeclaredRecord const* Inferrer::recordFor(
    SourceRange range, std::span<std::string_view const> fields, TermId known, FieldMatch match, FieldUse use)
{
    known = _aliases.plain(known);
    auto const kind = _unifier.kind(known);
    if (kind == TermKind::Any)
        return nullptr;
    if (kind == TermKind::Named)
        if (auto const* const record = _declared.findRecord(_unifier.nameOf(known)))
            return record;
    // A literal of another type than the expected one is reported when its own type is known.
    auto const isOpen = kind == TermKind::Variable && !_unifier.isNumber(known);
    if (isOpen || use == FieldUse::Literal)
        return recordWith(range, fields, match, use);
    auto write = TermWriter { _unifier };
    _errors.report(range,
                   use == FieldUse::Pattern
                       ? std::format("this pattern is for a record, and the value is {}", write(known))
                       : std::format("this is no record; its type is {}", write(known)));
    return nullptr;
}

DeclaredRecord const* Inferrer::recordWith(SourceRange range,
                                           std::span<std::string_view const> fields,
                                           FieldMatch match,
                                           FieldUse use)
{
    if (fields.empty())
    {
        _errors.report(range, "the type of this is not known", "add a type annotation, as in (x: list<i64>)");
        return nullptr;
    }
    auto const plural = fields.size() == 1 ? std::string_view { "" } : std::string_view { "s" };
    for (auto const origin: { TypeOrigin::Program, TypeOrigin::BuiltIn })
    {
        auto const found = _declared.findRecords(fields, match, origin);
        if (found.size() == 1)
            return found.front();
        if (!found.empty())
        {
            severalRecords(range, found, plural.empty() ? "this field" : "these fields");
            return nullptr;
        }
    }
    auto const larger = _declared.findRecords(fields, FieldMatch::Some, TypeOrigin::Program);
    if (larger.size() == 1)
        return larger.front(); // What is missing is reported with the names of the fields.
    _errors.report(
        range,
        std::format(
            "no record type has {}the field{} {}", larger.empty() ? "" : "only ", plural, joined(fields)),
        use == FieldUse::Literal ? "declare the type before it is used" : "");
    return nullptr;
}

void Inferrer::severalRecords(SourceRange range,
                              std::span<DeclaredRecord const* const> records,
                              std::string_view which)
{
    auto const names = records
                       | std::views::transform([](auto const* record) { return toString(record->name); })
                       | std::ranges::to<std::vector>();
    auto const texts = names | std::ranges::to<std::vector<std::string_view>>();
    auto write = TermWriter { _unifier };
    auto const first = write(_unifier.part(records.front()->fields.front().type.type, 0));
    _errors.report(range,
                   std::format("several record types have {}: {}", which, joined(texts)),
                   std::format("add a type annotation, as in (x: {})", first));
}

bool Inferrer::canBeBuilt(SourceRange range, DeclaredRecord const& record)
{
    if (record.origin != TypeOrigin::BuiltIn)
        return true;
    auto const* const sealed =
        syntax::findRow(SealedRecords, std::string_view { record.name.name }, &SealedRecord::name);
    if (sealed == nullptr)
        return true;
    _errors.report(range,
                   std::format("a {} cannot be put together by hand", sealed->name),
                   std::format("use {}", sealed->maker));
    return false;
}

bool Inferrer::checkFieldNames(SourceRange range,
                               DeclaredRecord const& record,
                               std::span<std::string_view const> fields,
                               FieldMatch match,
                               FieldUse use)
{
    auto sorted = std::vector<std::string_view> { fields.begin(), fields.end() };
    std::ranges::sort(sorted);
    if (auto const twice = std::ranges::adjacent_find(sorted); twice != sorted.end())
    {
        _errors.report(range, std::format("the field '{}' is here twice", *twice), "remove one of them");
        return false;
    }
    if (match == FieldMatch::Some || fields.size() >= record.fields.size())
        return true;
    auto missing = namesOf(record.fields);
    std::erase_if(missing, [&](auto const name) { return std::ranges::binary_search(sorted, name); });
    if (missing.empty())
        return true; // The declaration has a field twice, which has been reported.
    _errors.report(range,
                   missing.size() == 1 ? std::format("the field '{}' is missing", missing.front())
                                       : std::format("some fields are missing: {}", joined(missing)),
                   use == FieldUse::Pattern ? "write it, or '_' for all others" : "");
    return false;
}

// }}}
// {{{ Literals, copies and patterns

TermId Inferrer::fieldOf(DeclaredField const& field, TermId record)
{
    auto const type = _unifier.instantiate(field.type, _level).type;
    expect(_unifier.part(type, 0), _aliases.plain(record));
    return _unifier.part(type, 1);
}

void Inferrer::checkFields(std::span<syntax::FieldInit const> fields,
                           DeclaredRecord const& record,
                           TermId type)
{
    for (auto const& field: fields)
    {
        if (auto const* const declared = record.find(field.name))
        {
            check(*field.value, fieldOf(*declared, type));
        }
        else
        {
            noField(field.range, type, field.name);
            std::ignore = infer(*field.value);
        }
    }
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Record const& node, TermId expected)
{
    auto const names = namesOf(node.fields);
    auto const* const record = recordFor(expr.range, names, expected, FieldMatch::All, FieldUse::Literal);
    if (record == nullptr || !canBeBuilt(expr.range, *record))
    {
        for (auto const& field: node.fields)
            _unifier.giveUp(infer(*field.value));
        giveUp(expr, expected);
        return;
    }
    auto arguments = std::vector<TermId> {};
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, record->parameters))
        arguments.push_back(fresh());
    auto const type = _unifier.named(record->name, std::move(arguments));
    expect(expected, type);
    checkFields(node.fields, *record, type);
    // A field with a wrong name is the reason why another one is missing.
    auto const areKnown =
        std::ranges::all_of(names, [&](auto const name) { return record->find(name) != nullptr; });
    if (!areKnown || !checkFieldNames(expr.range, *record, names, FieldMatch::All, FieldUse::Literal))
        _unifier.giveUp(type); // Nothing tells what the other fields are.
    give(expr, expected, type);
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Update const& node, TermId expected)
{
    auto const base = inferPlain(*node.base);
    if (_unifier.kind(base) == TermKind::Variable)
        expect(expected, base);
    auto const names = namesOf(node.fields);
    auto const* const record = recordFor(node.base->range, names, base, FieldMatch::Some, FieldUse::Copy);
    if (record == nullptr || !canBeBuilt(expr.range, *record))
    {
        for (auto const& field: node.fields)
            _unifier.giveUp(infer(*field.value));
        giveUp(expr, expected);
        return;
    }
    checkFields(node.fields, *record, base);
    std::ignore = checkFieldNames(expr.range, *record, names, FieldMatch::Some, FieldUse::Copy);
    give(expr, expected, base);
}

void Inferrer::visit(syntax::Pattern const& pattern,
                     syntax::RecordPattern const& node,
                     TermId type,
                     Mutability mutability)
{
    auto const names = namesOf(node.fields);
    auto const match = node.others == syntax::OtherFields::Ignored ? FieldMatch::Some : FieldMatch::All;
    auto const* const record = recordFor(pattern.range, names, type, match, FieldUse::Pattern);
    if (record == nullptr)
        _unifier.giveUp(type);
    auto areKnown = true;
    for (auto const& field: node.fields)
    {
        auto const* const declared = record == nullptr ? nullptr : record->find(field.name);
        if (record != nullptr && declared == nullptr)
        {
            noField(field.range, type, field.name);
            areKnown = false;
        }
        bind(*field.pattern, declared == nullptr ? _unifier.any() : fieldOf(*declared, type), mutability);
    }
    if (record != nullptr && areKnown)
        std::ignore = checkFieldNames(pattern.range, *record, names, match, FieldUse::Pattern);
}

// }}}
// {{{ Fields

void Inferrer::noField(SourceRange range, TermId type, std::string_view name)
{
    auto write = TermWriter { _unifier };
    auto closest = ClosestName { name };
    auto const plain = _aliases.plain(type);
    auto const* const record =
        _unifier.kind(plain) == TermKind::Named ? _declared.findRecord(_unifier.nameOf(plain)) : nullptr;
    if (record != nullptr)
        for (auto const& field: record->fields)
            closest.consider(field.name);
    _errors.report(range,
                   std::format("'{}' has no field '{}'", write(type), name),
                   closest.best().empty() ? std::string {}
                                          : std::format("did you mean '{}'?", closest.best()));
    // That a part of it is not known is no further error. It is not given up: while somebody types the name
    // of a field, completion needs the type.
    _result.reported.insert_range(_unifier.partsFirst(type));
}

std::optional<TermId> Inferrer::memberOf(syntax::Expr const& expr, syntax::Field const& node, TermId base)
{
    // A type with a condition has the fields of its base type.
    auto const plain = _aliases.plain(base);
    auto const kind = _unifier.kind(plain);
    if (kind == TermKind::Any)
        return std::nullopt;
    if (kind == TermKind::Variable && !_unifier.isNumber(base))
    {
        auto const name = std::string_view { node.name };
        auto const found =
            _declared.findRecords(std::span { &name, 1 }, FieldMatch::Some, TypeOrigin::Program);
        if (found.size() == 1)
            return fieldOf(*found.front()->find(name), base);
        if (found.empty())
            _errors.report(node.base->range,
                           "the type of this is not known",
                           "add a type annotation, as in (x: list<i64>)");
        else
            severalRecords(node.base->range, found, "this field");
        return std::nullopt;
    }

    auto const* const record =
        kind == TermKind::Named ? _declared.findRecord(_unifier.nameOf(plain)) : nullptr;
    if (auto const* const field = record == nullptr ? nullptr : record->find(node.name))
        return fieldOf(*field, plain);
    auto const* const type = kind == TermKind::Named ? _declared.findUnion(_unifier.nameOf(plain)) : nullptr;
    auto const casesWith =
        type == nullptr ? 0 : std::ranges::count_if(type->cases, [&](DeclaredCase const& each) {
            return syntax::findRow(each.parts, std::string_view { node.name }, &DeclaredField::name)
                   != nullptr;
        });
    if (casesWith > 0 && std::cmp_equal(casesWith, type->cases.size()))
        return unionField(expr, *type, node.name, plain);
    if (kind == TermKind::Tuple && node.name.front() >= '0' && node.name.front() <= '9')
        return tuplePart(expr, node, plain);
    auto const isRow = [&](auto const& row) {
        return row.of == kind && row.name == node.name;
    };
    if (auto const* const property = syntax::findRowIf(PartProperties, isRow);
        property != nullptr && property->part < _unifier.parts(plain).size())
        return _unifier.part(plain, property->part);
    if (syntax::findRowIf(CaseProperties, isRow) != nullptr)
        return primitive(Primitive::Bool);
    if (auto const called = functionMember(expr, node.name, base))
        return called;
    if (type != nullptr && casesWith > 0)
        return unionField(expr, *type, node.name, plain);
    noField(expr.range, base, node.name);
    return std::nullopt;
}

std::optional<TermId> Inferrer::tuplePart(syntax::Expr const& expr, syntax::Field const& node, TermId base)
{
    auto index = std::size_t { 0 };
    auto const count = _unifier.parts(base).size();
    auto const text = std::string_view { node.name };
    if (std::from_chars(text.data(), text.data() + text.size(), index).ec == std::errc {} && index < count)
        return _unifier.part(base, index);
    _errors.report(expr.range, std::format("this tuple has {} parts, and the first one is '.0'", count));
    return std::nullopt;
}

std::optional<TermId> Inferrer::functionMember(syntax::Expr const& expr, std::string_view name, TermId base)
{
    if (auto const own = _functionsByName.find(name); own != _functionsByName.end())
    {
        auto const target = Target { TopLevelRef { own->second } };
        if (auto const* const definition = definitionOf(target); definition != nullptr && !definition->open)
            if (auto const type =
                    useMember(expr, definition->scheme, { .function = target, .receiver = 0 }, base))
                return type;
    }
    if (auto const* const function = _catalogue.findFunction(name);
        function != nullptr && function->arity > 0)
        if (auto const type = useMember(expr,
                                        *_builtins.value(function->name),
                                        { .function = BuiltinRef { function->name }, .receiver = 0 },
                                        base))
            return type;
    auto const plain = _aliases.plain(base);
    auto const kind = _unifier.kind(plain);
    auto const isBuiltin = kind == TermKind::Named && _unifier.nameOf(plain).module == BuiltinModule;
    auto const typeName = isBuiltin ? std::string_view { _unifier.nameOf(plain).name } : std::string_view {};
    auto const* const module = syntax::findRowIf(
        MemberModules, [&](MemberModule const& row) { return row.of == kind && row.name == typeName; });
    if (module == nullptr)
        return std::nullopt;
    auto const* const function = _catalogue.findFunction(std::format("{}.{}", module->module, name));
    if (function == nullptr || function->arity == 0)
        return std::nullopt;
    return useMember(expr,
                     *_builtins.value(function->name),
                     { .function = BuiltinRef { function->name }, .receiver = function->arity - 1 },
                     base);
}

std::optional<TermId> Inferrer::useMember(syntax::Expr const& expr,
                                          InferredScheme const& scheme,
                                          MemberUse member,
                                          TermId base)
{
    auto instance = _unifier.instantiate(scheme, _level);
    auto type = instance.type;
    auto others = std::vector<std::pair<TermId, typedtree::Passing>> {};
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, member.receiver))
    {
        if (_unifier.kind(type) != TermKind::Function)
            return std::nullopt;
        others.emplace_back(_unifier.part(type, 0), _unifier.passingOf(type));
        type = _unifier.part(type, 1);
    }
    // `x.f` does not say that `f` changes or keeps `x`.
    if (_unifier.kind(type) != TermKind::Function || _unifier.passingOf(type) != typedtree::Passing::Look
        || !_aliases.tryFit(_unifier.part(type, 0), base))
        return std::nullopt;
    type = _unifier.part(type, 1);
    for (auto const& [parameter, passing]: others | std::views::reverse)
        type = _unifier.function(parameter, type, passing);
    if (!instance.variables.empty())
        _result.typeArguments.insert_or_assign(expr.id, std::move(instance.variables));
    _result.members.insert_or_assign(expr.id, std::move(member));
    return type;
}

// }}}

} // namespace endo::frontend
