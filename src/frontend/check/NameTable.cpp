// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/NameTable.hpp>
#include <frontend/syntax/TokenCursor.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

namespace
{
    /// The functions and values of the language that are not in the catalogue.
    constexpr auto LanguageValues = std::to_array<std::string_view>({ "args", "force", "ref" });

    /// A union that is part of the language.
    struct LanguageUnion
    {
        std::string_view type;                 ///< Its name.
        std::array<std::string_view, 2> cases; ///< Its cases.
    };

    /// The types of the language that convert a number when they are used as functions.
    constexpr auto NumberTypes = std::to_array<std::string_view>(
        { "bigint", "f32", "f64", "i16", "i32", "i64", "i8", "u16", "u32", "u64", "u8" });

    constexpr auto LanguageUnions = std::to_array<LanguageUnion>({
        { .type = "option", .cases = { "None", "Some" } },
        { .type = "result", .cases = { "Error", "Ok" } },
    });

    /// @return The cases of a type of the language; none if it is no union.
    [[nodiscard]] std::vector<std::string> languageCases(std::string_view type)
    {
        auto const rows = std::span { LanguageUnions };
        auto const row = std::ranges::find(rows, type, &LanguageUnion::type);
        return row == rows.end() ? std::vector<std::string> {}
                                 : row->cases | std::ranges::to<std::vector<std::string>>();
    }
} // namespace

bool isTryFunction(NameEntry const& entry)
{
    return entry.kind == NameKind::Value && entry.target && std::holds_alternative<TryRef>(*entry.target);
}

std::string tryNameOf(std::string_view type)
{
    return syntax::isCapitalized(type) ? std::format("try{}", type) : std::string {};
}

NamePlace placeOf(NameTable& root, std::string_view path, ModuleReason reason)
{
    auto* table = &root;
    for (auto dot = path.find('.'); dot != std::string_view::npos; dot = path.find('.'))
    {
        table = &table->module(path.substr(0, dot), reason);
        path.remove_prefix(dot + 1);
    }
    return { .table = *table, .name = path };
}

ModuleType describe(syntax::TypeDecl const& declaration)
{
    // In the order of the alternatives of TypeDecl::definition.
    constexpr auto Forms = std::array { TypeForm::Record, TypeForm::Union, TypeForm::Named };
    static_assert(Forms.size() == std::variant_size_v<decltype(syntax::TypeDecl::definition)>);
    auto type = ModuleType { .form = std::span { Forms }[declaration.definition.index()] };
    for (auto const& parameter: declaration.parameters)
        type.parameters.push_back(parameter.type == nullptr ? ParameterKind::Type : ParameterKind::Value);
    if (auto const* const choice = std::get_if<syntax::UnionDecl>(&declaration.definition))
        for (auto const& each: choice->cases)
            type.cases.push_back(each.name.name);
    type.conditions = conditionsOf(declaration);
    return type;
}

std::string definitionKey(NameEntry const& entry)
{
    if (entry.kind == NameKind::Module)
        return std::format("module {}", entry.inside->origin());
    auto const& type = std::get<TypeRef>(*entry.target);
    return std::format("type {} {}", type.module, type.name);
}

bool isSameDefinition(NameEntry const& left, NameEntry const& right)
{
    if (left.kind != right.kind || left.target != right.target || left.setter != right.setter)
        return false;
    return left.kind != NameKind::Module || left.inside->origin() == right.inside->origin();
}

std::string NameTable::pathOf(std::string_view name) const
{
    return _path.empty() ? std::string { name } : std::format("{}.{}", _path, name);
}

void NameTable::add(std::string_view name, NameEntry entry)
{
    auto found = _entries.find(name);
    if (found == _entries.end())
        found = _entries.emplace(name, std::vector<NameEntry> {}).first;
    auto& entries = found->second;
    if (entry.path.empty())
        entry.path = pathOf(name);
    if (entry.home.empty())
        entry.home = _origin;
    // All modules and types are needed, since only those with the right member count.
    if (entry.kind == NameKind::Module || entry.kind == NameKind::Type)
    {
        if (_containers.emplace(name, definitionKey(entry)).second)
            entries.push_back(std::move(entry));
        return;
    }
    // Two others are enough to know that the name is ambiguous, so one that thousands have costs no time.
    auto others = std::size_t { 0 };
    for (auto const& other: entries)
    {
        if (other.kind != entry.kind || other.visibility != entry.visibility)
            continue;
        if (isSameDefinition(other, entry) || ++others == 2)
            return;
    }
    entries.push_back(std::move(entry));
}

void NameTable::replaceValue(std::string_view name, NameEntry entry)
{
    if (auto const found = _entries.find(name); found != _entries.end())
        std::erase_if(found->second, [](NameEntry const& other) { return other.kind == NameKind::Value; });
    add(name, std::move(entry));
}

void NameTable::assign(std::string_view name, std::vector<NameEntry> entries)
{
    if (auto const found = _entries.find(name); found != _entries.end())
        _entries.erase(found);
    std::erase_if(_containers, [&](auto const& container) { return container.first == name; });
    for (auto& entry: entries)
        add(name, std::move(entry));
}

/// @return The module with a name, or null.
NameTable* NameTable::findModule(std::string_view name, bool isByPath) const
{
    auto const found = _entries.find(name);
    if (found == _entries.end())
        return nullptr;
    auto const module = std::ranges::find_if(found->second, [&](NameEntry const& entry) {
        return entry.kind == NameKind::Module && entry.isByPath == isByPath;
    });
    return module == found->second.end() ? nullptr : module->inside.get();
}

NameTable& NameTable::module(std::string_view name, ModuleReason reason)
{
    auto const isPath = reason == ModuleReason::Path;
    auto const isByPath = isPath && !_path.empty();
    auto* known = findModule(name, isByPath);
    if (known == nullptr && isByPath)
        known = findModule(name, false);
    if (known != nullptr)
    {
        known->_isOnlyPath = known->_isOnlyPath && isPath;
        return *known;
    }
    // A later definition of the same name is not the same module, so the origins must differ.
    auto table =
        std::make_shared<NameTable>(pathOf(name), std::format("{}.{}{}", _origin, name, isByPath ? "/" : ""));
    auto& result = *table;
    result._isOnlyPath = isPath;
    add(name, { .kind = NameKind::Module, .inside = std::move(table), .isByPath = isByPath });
    return result;
}

void NameTable::addModule(std::string_view name, std::shared_ptr<NameTable> const& table)
{
    auto const isByPath = !_path.empty();
    auto* const known = findModule(name, isByPath);
    if (known == nullptr)
    {
        add(name, { .kind = NameKind::Module, .inside = table, .isByPath = isByPath });
        return;
    }
    known->addAll(*table);
    known->_isOnlyPath = false;
    if (table->isUnknown())
        known->setUnknown();
}

void NameTable::replaceModule(std::string_view name)
{
    if (auto const found = _entries.find(name); found != _entries.end())
        std::erase_if(found->second, [&](NameEntry const& entry) {
            if (entry.kind != NameKind::Module)
                return false;
            _containers.erase({ std::string { name }, definitionKey(entry) });
            return true;
        });
    module(name).setUnknown();
}

void NameTable::addType(std::string_view name,
                        TypeRef const& type,
                        ModuleType const& description,
                        CaseScope caseScope)
{
    auto inside = std::make_shared<NameTable>(pathOf(name));
    for (auto const& item: description.cases)
    {
        auto const target = CaseRef { .type = type, .name = item };
        auto const entry = NameEntry {
            .kind = NameKind::Case, .path = inside->pathOf(item), .target = target, .home = _origin
        };
        inside->add(item, entry);
        if (caseScope == CaseScope::Beside)
            add(item, entry);
    }
    constexpr auto Values = std::array { NameKind::Value };
    auto const tryName = isCallable(description.form) ? tryNameOf(name) : std::string {};
    if (!tryName.empty() && find(tryName, Values, Audience::Module).entry == nullptr)
        add(tryName, { .kind = NameKind::Value, .target = TryRef { type } });
    add(name,
        { .kind = NameKind::Type,
          .target = type,
          .inside = std::move(inside),
          .form = description.form,
          .parameters = description.parameters,
          .caseScope = caseScope });
}

std::shared_ptr<NameTable> NameTable::copy() const
{
    auto table = std::make_shared<NameTable>(*this);
    for (auto& entries: table->_entries | std::views::values)
        for (auto& entry: entries)
            if (entry.kind == NameKind::Module)
                entry.inside = entry.inside->copy();
    return table;
}

void NameTable::addAll(NameTable const& other)
{
    for (auto const& [name, entries]: other._entries)
        for (auto const& entry: entries)
            add(name, entry);
}

void NameTable::addFrom(NameTable const& other, std::string_view name)
{
    auto const found = other._entries.find(name);
    if (found == other._entries.end())
        return;
    for (auto const& entry: found->second)
    {
        add(name, entry);
        if (entry.kind != NameKind::Type)
            continue;
        if (entry.inside && entry.caseScope == CaseScope::Beside)
            for (auto const& [caseName, cases]: entry.inside->_entries)
                for (auto const& item: cases)
                    add(caseName, item);
        auto const tryName = tryNameOf(name);
        if (auto const functions = other._entries.find(tryName); functions != other._entries.end())
            for (auto const& function: functions->second)
                if (function.target == Target { TryRef { std::get<TypeRef>(*entry.target) } })
                    add(tryName, function);
    }
}

NameMatch NameTable::find(std::string_view name, std::span<NameKind const> kinds, Audience audience) const
{
    auto const found = _entries.find(name);
    if (found == _entries.end())
        return {};
    for (auto const kind: kinds)
    {
        auto matches = found->second | std::views::filter([&](NameEntry const& entry) {
                           return entry.kind == kind && isVisible(entry, audience);
                       });
        auto const first = matches.begin();
        if (first == matches.end())
            continue;
        auto const second = std::ranges::next(first);
        return { .entry = &*first, .other = second == matches.end() ? nullptr : &*second };
    }
    return {};
}

bool isForPrograms(CatalogueFunction const& function) noexcept
{
    return function.visibility != syntax::Visibility::Private && !typedtree::isPromptBuiltin(function.name);
}

NameTable namesOf(Catalogue const& catalogue)
{
    auto names = NameTable { {}, std::format("{}:", BuiltinModule) };
    auto const builtin = [](std::string_view name) {
        return NameEntry { .kind = NameKind::Value, .target = BuiltinRef { std::string { name } } };
    };
    for (auto const name: LanguageValues)
        names.add(name, builtin(name));
    auto const isNamed = [&](CatalogueFunction const& function) {
        return isForPrograms(function) || catalogue.privateFunctions() == PrivateFunctions::ForLibrary;
    };
    for (auto const& function: catalogue.functions() | std::views::filter(isNamed))
    {
        auto const place = placeOf(names, function.name);
        place.table.add(place.name, builtin(function.name));
    }
    for (auto const& [property, type]: catalogue.properties())
    {
        auto const place = placeOf(names, property.name);
        auto entry = builtin(property.name);
        entry.isProperty = true;
        if (property.form != PropertyForm::ReadOnly)
            entry.setter = entry.target;
        if (property.form == PropertyForm::Function)
            entry.target.reset();
        place.table.add(place.name, std::move(entry));
    }
    auto const addType = [&](std::string_view name, ModuleType const& description) {
        auto const place = placeOf(names, name);
        place.table.addType(place.name,
                            { .module = std::string { BuiltinModule }, .name = std::string { name } },
                            description,
                            place.name == name ? CaseScope::Beside : CaseScope::InType);
    };
    for (auto const name: languageTypes())
        addType(name,
                { .form = std::ranges::contains(NumberTypes, name) ? TypeForm::Number : TypeForm::Other,
                  .cases = languageCases(name) });
    for (auto const& type: catalogue.types())
        addType(type.name,
                type.declaration == nullptr
                    ? ModuleType { .parameters = std::vector(type.parameters, ParameterKind::Type),
                                   .isOwned = type.isOwned }
                    : describe(*type.declaration));
    return names;
}

std::shared_ptr<NameTable> namesOf(ModuleInterface const& interface, std::string path)
{
    auto names = std::make_shared<NameTable>(std::move(path), std::format("{}:", interface.name));
    for (auto const& [name, value]: interface.values)
    {
        if (typedtree::isConditionName(name))
            continue;
        auto const place = placeOf(*names, writtenName(name));
        auto const target = Target { ImportRef { .module = interface.name, .name = name } };
        auto const isRead = value.kind != ValueKind::WriteOnly;
        auto const isWritten = value.kind == ValueKind::WriteOnly || value.kind == ValueKind::ReadWrite;
        place.table.add(place.name,
                        { .kind = NameKind::Value,
                          .target = isRead ? std::optional { target } : std::nullopt,
                          .setter = isWritten ? std::optional { target } : std::nullopt,
                          .visibility = value.visibility,
                          .isProperty = value.kind != ValueKind::Value });
    }
    for (auto const& [name, type]: interface.types)
    {
        auto const place = placeOf(*names, name);
        place.table.addType(place.name, { .module = interface.name, .name = name }, type);
    }
    for (auto const& name: interface.lostNames)
    {
        auto const place = placeOf(*names, name);
        place.table.add(place.name, { .kind = NameKind::Lost });
    }
    return names;
}

} // namespace endo::frontend
