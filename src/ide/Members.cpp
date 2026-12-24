// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
#include <map>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>
#include <variant>

#include <frontend/check/NameTable.hpp>
#include <ide/Members.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
    using typedtree::TypeId;
    using typedtree::TypeTable;

    /// Compares a type with variables with another one.
    class TypeMatcher
    {
      public:
        TypeMatcher(TypeTable const& pattern, TypeTable const& types): _pattern { pattern }, _types { types }
        {
        }

        [[nodiscard]] bool operator()(TypeId pattern, TypeId type)
        {
            if (auto const* const variable = std::get_if<typedtree::TypeVariable>(&_pattern[pattern]))
                return _known.try_emplace(variable->index, type).first->second == type;
            auto const patternParts = typedtree::partsOf(_pattern[pattern]);
            auto const parts = typedtree::partsOf(_types[type]);
            if (!isSameKind(_pattern[pattern], _types[type]) || patternParts.size() != parts.size())
                return false;
            return std::ranges::all_of(std::views::zip(patternParts, parts), [this](auto const& pair) {
                return (*this)(std::get<0>(pair), std::get<1>(pair));
            });
        }

      private:
        /// @return Whether two types differ at most in their parts.
        [[nodiscard]] static bool isSameKind(typedtree::Type const& left, typedtree::Type const& right)
        {
            if (left.index() != right.index())
                return false;
            if (auto const* const named = std::get_if<typedtree::NamedType>(&left))
            {
                auto const& other = std::get<typedtree::NamedType>(right);
                return named->module == other.module && named->name == other.name;
            }
            return typedtree::partsOf(left).empty() ? left == right : true;
        }

        TypeTable const& _pattern;
        TypeTable const& _types;
        std::map<uint32_t, TypeId> _known; ///< What each variable of the pattern stands for.
    };

    [[nodiscard]] Scheme partOf(Scheme const& scheme, TypeId part)
    {
        return { .types = scheme.types, .type = part, .variables = {} };
    }

    /// The parts of the values of the language that are read like fields. The type checker has the rules; a
    /// test checks that it takes each of these.
    enum class PartOwner : uint8_t
    {
        Tuple,
        Ref,
        Option,
        Result,
    };

    struct PartName
    {
        PartOwner owner {};    ///< What has it.
        std::string_view name; ///< Its name.
        std::size_t least = 0; ///< The least number of elements of a tuple that has it.
    };

    constexpr auto PartNames = std::to_array<PartName>({
        { .owner = PartOwner::Tuple, .name = "fst", .least = 1 },
        { .owner = PartOwner::Tuple, .name = "snd", .least = 2 },
        { .owner = PartOwner::Tuple, .name = "trd", .least = 3 },
        { .owner = PartOwner::Ref, .name = "value" },
        { .owner = PartOwner::Option, .name = "isSome" },
        { .owner = PartOwner::Option, .name = "isNone" },
        { .owner = PartOwner::Result, .name = "isOk" },
        { .owner = PartOwner::Result, .name = "isError" },
    });

    [[nodiscard]] std::optional<PartOwner> ownerOf(typedtree::Type const& type)
    {
        if (std::holds_alternative<typedtree::TupleType>(type))
            return PartOwner::Tuple;
        if (std::holds_alternative<typedtree::RefType>(type))
            return PartOwner::Ref;
        if (std::holds_alternative<typedtree::OptionType>(type))
            return PartOwner::Option;
        if (std::holds_alternative<typedtree::ResultType>(type))
            return PartOwner::Result;
        return std::nullopt;
    }

    /// @return What a type is made of; null if it is not known.
    [[nodiscard]] TypeParts const* partsOfType(Analysis const& analysis, typedtree::NamedType const& type)
    {
        if (type.module.empty())
        {
            auto const own = analysis.typed().declared.find(type.name);
            return own == analysis.typed().declared.end() ? nullptr : &own->second;
        }
        auto const* const module = analysis.moduleNamed(type.module);
        if (module == nullptr)
            return nullptr;
        auto const found = module->types.find(type.name);
        return found == module->types.end() || !found->second.parts ? nullptr : &*found->second.parts;
    }

    /// Gathers members, each name once.
    class MemberList
    {
      public:
        void add(Member member)
        {
            if (std::ranges::contains(_members, member.name, &Member::name))
                return;
            _members.push_back(std::move(member));
        }

        [[nodiscard]] bool empty() const noexcept { return _members.empty(); }

        [[nodiscard]] std::vector<Member> take() && { return std::move(_members); }

      private:
        std::vector<Member> _members;
    };

    [[nodiscard]] MemberKind kindOf(std::optional<Scheme> const& type)
    {
        return type && std::holds_alternative<typedtree::FunctionType>(type->types[type->type])
                   ? MemberKind::Function
                   : MemberKind::Value;
    }

    /// @return What a function, value or property is as a member.
    [[nodiscard]] MemberKind kindOf(SymbolKind kind) noexcept
    {
        if (kind == SymbolKind::Property)
            return MemberKind::Property;
        return kind == SymbolKind::Function ? MemberKind::Function : MemberKind::Value;
    }

    /// Adds what a name with modules in front of it gives in one of them: itself, or the module behind that.
    /// @param path The module, with a dot behind it; empty for the names at the top.
    /// @return Whether the name itself was asked for.
    [[nodiscard]] std::optional<std::string_view> nameIn(MemberList& list,
                                                         std::string_view path,
                                                         std::string_view name)
    {
        if (!name.starts_with(path))
            return std::nullopt;
        name.remove_prefix(path.size());
        auto const dot = name.find('.');
        if (dot == std::string_view::npos)
            return name;
        list.add({ .name = std::string { name.substr(0, dot) },
                   .kind = MemberKind::Module,
                   .type = {},
                   .builtin = {} });
        return std::nullopt;
    }

    void addInterface(MemberList& list, ModuleInterface const& interface, std::string const& inner)
    {
        auto const path = inner.empty() ? std::string {} : inner + ".";
        for (auto const& [whole, value]: interface.values)
            if (value.visibility != syntax::Visibility::Private && !typedtree::isConditionName(whole))
                if (auto const name = nameIn(list, path, whole))
                    list.add(
                        { .name = std::string { *name },
                          .kind = value.kind == ValueKind::Value ? kindOf(value.type) : MemberKind::Property,
                          .type = value.type,
                          .builtin = {} });
        for (auto const& [whole, type]: interface.types)
        {
            auto const name = nameIn(list, path, whole);
            auto const* const cases =
                type.parts ? std::get_if<std::vector<CaseParts>>(&type.parts->definition) : nullptr;
            auto const isAsked = whole == inner;
            if (name)
                list.add(
                    { .name = std::string { *name }, .kind = MemberKind::Type, .type = {}, .builtin = {} });
            if (cases != nullptr && (name || isAsked))
                for (auto const& each: *cases)
                    list.add(
                        { .name = each.name, .kind = MemberKind::Case, .type = each.make, .builtin = {} });
        }
    }

    /// Adds what the file itself defines in an inline module or union.
    void addOwn(MemberList& list, Analysis const& analysis, std::string const& module)
    {
        auto const path = module + ".";
        for (auto const& symbol: analysis.symbols())
        {
            if (!symbol.definition || symbol.definition->file != analysis.path() || !symbol.target)
                continue;
            if (auto const* const value = std::get_if<TopLevelRef>(&*symbol.target))
            {
                auto const& binding =
                    analysis.typed().resolved.bindings[static_cast<std::size_t>(value->binding)];
                if (auto const name = nameIn(list, path, binding.name))
                    list.add({ .name = std::string { *name },
                               .kind = kindOf(symbol.kind),
                               .type = analysis.typeOf(symbol),
                               .builtin = {} });
            }
            else if (auto const* const type = std::get_if<TypeRef>(&*symbol.target))
            {
                if (auto const name = nameIn(list, path, type->name))
                    list.add({ .name = std::string { *name },
                               .kind = MemberKind::Type,
                               .type = {},
                               .builtin = {} });
            }
            else if (auto const* const each = std::get_if<CaseRef>(&*symbol.target))
            {
                if (each->type.name == module || nameIn(list, path, each->type.name))
                    list.add({ .name = each->name,
                               .kind = MemberKind::Case,
                               .type = analysis.typeOf(symbol),
                               .builtin = {} });
            }
        }
    }

    /// Finds an imported module in front of a name.
    /// @return What it offers, and the rest of the path; nothing if there is none.
    [[nodiscard]] std::optional<std::pair<ModuleInterface const*, std::string>> importedAt(
        Analysis const& analysis, std::string_view path)
    {
        auto length = path.size();
        while (length != std::string_view::npos && length > 0)
        {
            if (auto const found = analysis.imported().find(path.substr(0, length));
                found != analysis.imported().end())
                return std::pair { found->second.get(),
                                   std::string { path.substr(std::min(length + 1, path.size())) } };
            length = path.rfind('.', length - 1);
        }
        return std::nullopt;
    }
} // namespace

bool fits(Scheme const& parameter, Scheme const& value)
{
    return TypeMatcher { parameter.types, value.types }(parameter.type, value.type);
}

std::vector<Scheme> parametersOf(Scheme const& function)
{
    auto parameters = std::vector<Scheme> {};
    auto type = function.type;
    while (auto const* const arrow = std::get_if<typedtree::FunctionType>(&function.types[type]))
    {
        parameters.push_back(partOf(function, arrow->parameter));
        type = arrow->result;
    }
    return parameters;
}

std::vector<Member> membersOfValue(Analysis const& analysis, Catalogue const& catalogue, Scheme const& type)
{
    auto list = MemberList {};
    auto plain = type;
    // A type with a condition has the members of its base type too.
    constexpr auto MaxBases = 32;
    for ([[maybe_unused]] auto const depth: std::views::iota(0, MaxBases))
    {
        auto const* const named = std::get_if<typedtree::NamedType>(&plain.types[plain.type]);
        auto const* const parts = named == nullptr ? nullptr : partsOfType(analysis, *named);
        auto const* const conversion =
            parts == nullptr ? nullptr : std::get_if<ConversionParts>(&parts->definition);
        if (parts != nullptr)
        {
            if (auto const* const fields = std::get_if<std::vector<TypePart>>(&parts->definition))
                for (auto const& field: *fields)
                    list.add({ .name = field.name,
                               .kind = MemberKind::Field,
                               .type = field.type.transform([](Scheme const& scheme) {
                                   auto const* const arrow =
                                       std::get_if<typedtree::FunctionType>(&scheme.types[scheme.type]);
                                   return arrow == nullptr ? scheme : partOf(scheme, arrow->result);
                               }),
                               .builtin = {} });
        }
        if (conversion == nullptr || !conversion->base)
            break;
        auto const* const arrow =
            std::get_if<typedtree::FunctionType>(&conversion->base->types[conversion->base->type]);
        if (arrow == nullptr)
            break;
        plain = partOf(*conversion->base, arrow->result);
    }

    if (auto const* const named = std::get_if<typedtree::NamedType>(&plain.types[plain.type]);
        named != nullptr && named->module == BuiltinModule)
        if (auto const* const builtin = catalogue.findType(named->name); builtin && builtin->declaration)
            if (auto const* const record = std::get_if<syntax::RecordDecl>(&builtin->declaration->definition))
                for (auto const& [field, fieldType]: std::views::zip(record->fields, builtin->fields))
                    list.add({ .name = field.name,
                               .kind = MemberKind::Field,
                               .type = Scheme { .types = builtin->types, .type = fieldType, .variables = {} },
                               .builtin = {} });

    auto const& plainType = plain.types[plain.type];
    auto const owner = ownerOf(plainType);
    auto const size = typedtree::partsOf(plainType).size();
    for (auto const& part: PartNames)
        if (owner == part.owner && size >= part.least)
            list.add(
                { .name = std::string { part.name }, .kind = MemberKind::Field, .type = {}, .builtin = {} });

    // The type of a function decides, as in the checker: the first parameter, or for the functions of a
    // module such as `Option` the last one.
    auto const addFunction = [&](std::string name, Scheme const& function, std::string builtin) {
        list.add({ .name = std::move(name),
                   .kind = MemberKind::Function,
                   .type = function,
                   .builtin = std::move(builtin) });
    };
    for (auto const& symbol: analysis.symbols())
    {
        auto const* const target = symbol.target ? std::get_if<TopLevelRef>(&*symbol.target) : nullptr;
        if (target == nullptr || symbol.kind != SymbolKind::Function
            || analysis.typed().resolved.bindings[static_cast<std::size_t>(target->binding)].name.contains(
                '.'))
            continue;
        auto const function = analysis.typeOf(symbol);
        auto const parameters = function ? parametersOf(*function) : std::vector<Scheme> {};
        if (!parameters.empty() && fits(parameters.front(), type))
            addFunction(symbol.name, *function, {});
    }
    constexpr auto OptionPath = std::string_view { "Option." };
    for (auto const& function: catalogue.functions() | std::views::filter(isForPrograms))
    {
        auto const isOfOption = owner == PartOwner::Option && function.name.starts_with(OptionPath);
        if (function.arity == 0 || (function.name.contains('.') && !isOfOption))
            continue;
        auto const& scheme = function.type;
        auto const parameters = parametersOf(scheme);
        if (parameters.empty())
            continue;
        auto const& receiver = isOfOption ? parameters[function.arity - 1] : parameters.front();
        // A function for any value, as `println`, is not worth showing here.
        auto const isForAny = std::holds_alternative<typedtree::TypeVariable>(receiver.types[receiver.type]);
        if (!isForAny && fits(receiver, type))
            addFunction(function.name.substr(isOfOption ? OptionPath.size() : 0), scheme, function.name);
    }
    return std::move(list).take();
}

std::string modulesAround(Analysis const& analysis, SourcePosition position)
{
    auto path = std::string {};
    for (auto const& node: analysis.nodesAt(position))
        if (auto const* const statement = std::get_if<syntax::Stmt const*>(&node))
            if (auto const* const module = std::get_if<syntax::ModuleDecl>(&(*statement)->node))
                path.append(path.empty() ? "" : ".").append(module->name.name);
    return path;
}

std::vector<Member> membersOfModule(Analysis const& analysis,
                                    Catalogue const& catalogue,
                                    std::string_view path,
                                    std::string_view around)
{
    auto list = MemberList {};
    // The innermost module that has it counts.
    while (!around.empty() && list.empty())
    {
        addOwn(list, analysis, std::format("{}.{}", around, path));
        around = around.substr(0, around.contains('.') ? around.rfind('.') : 0);
    }
    if (list.empty())
        addOwn(list, analysis, std::string { path });
    if (auto const imported = importedAt(analysis, path))
        addInterface(list, *imported->first, imported->second);
    auto const prefix = std::string { path } + ".";
    for (auto const& [name, interface]: analysis.imported())
        if (name.starts_with(prefix))
            if (auto const direct = nameIn(list, prefix, name))
                list.add({ .name = std::string { *direct },
                           .kind = MemberKind::Module,
                           .type = {},
                           .builtin = {} });
    for (auto const& function: catalogue.functions() | std::views::filter(isForPrograms))
        if (function.name.starts_with(prefix))
            if (auto const name = nameIn(list, prefix, function.name))
                list.add({ .name = std::string { *name },
                           .kind = function.arity > 0 ? MemberKind::Function : MemberKind::Value,
                           .type = function.type,
                           .builtin = function.name });
    return std::move(list).take();
}

} // namespace endo::ide
