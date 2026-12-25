// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/EmbeddedCatalogue.hpp>
#include <frontend/catalogue/ShellProperties.hpp>
#include <frontend/check/Target.hpp>
#include <frontend/syntax/Natives.hpp>
#include <frontend/syntax/Parser.hpp>

namespace endo::frontend
{

using typedtree::MarkKind;
using typedtree::Type;
using typedtree::TypeId;

static_assert(TypeLimitCount <= 8, "a mask has a bit for each limit");

namespace
{
    /// @return The entries of a table that a range names.
    template <typename Entry>
    [[nodiscard]] std::span<Entry const> entriesOf(std::span<Entry const> table, EmbeddedRange range)
    {
        return table.subspan(range.first, range.count);
    }

    /// Makes a type of its name and the numbers of EmbeddedType::parts.
    using TypeMaker = Type (*)(std::string_view, std::span<std::uint32_t const>);

    /// Makes a type that has only parts, a fixed number of them.
    template <typename Made, std::size_t... Index>
    [[nodiscard]] Type madeOfParts(std::span<std::uint32_t const> parts, std::index_sequence<Index...>)
    {
        return Made { TypeId { parts[Index] }... };
    }

    template <typename Made, std::size_t Count>
    constexpr auto OfParts = TypeMaker { [](std::string_view, std::span<std::uint32_t const> parts) {
        return madeOfParts<Made>(parts, std::make_index_sequence<Count> {});
    } };

    [[nodiscard]] std::vector<TypeId> idsOf(std::span<std::uint32_t const> parts)
    {
        return parts | std::views::transform([](std::uint32_t part) { return TypeId { part }; })
               | std::ranges::to<std::vector>();
    }

    /// One for each alternative of Type, in their order.
    constexpr auto TypeMakers = std::to_array<TypeMaker>({
        [](std::string_view, std::span<std::uint32_t const> parts) -> Type {
            return typedtree::PrimitiveType { static_cast<typedtree::Primitive>(parts.front()) };
        },
        [](std::string_view, std::span<std::uint32_t const> parts) -> Type {
            return typedtree::TypeVariable { parts.front() };
        },
        [](std::string_view, std::span<std::uint32_t const> parts) -> Type {
            return typedtree::FunctionType { .parameter = TypeId { parts[0] },
                                             .result = TypeId { parts[1] },
                                             .passing = static_cast<typedtree::Passing>(parts[2]) };
        },
        OfParts<typedtree::ListType, 1>,
        OfParts<typedtree::OptionType, 1>,
        OfParts<typedtree::ResultType, 2>,
        [](std::string_view, std::span<std::uint32_t const> parts) -> Type {
            return typedtree::TupleType { idsOf(parts) };
        },
        OfParts<typedtree::RefType, 1>,
        OfParts<typedtree::LazyType, 1>,
        OfParts<typedtree::SeqType, 1>,
        [](std::string_view name, std::span<std::uint32_t const> parts) -> Type {
            return typedtree::NamedType { .module = std::string { BuiltinModule },
                                          .name = std::string { name },
                                          .arguments = idsOf(parts) };
        },
    });
    static_assert(TypeMakers.size() == std::variant_size_v<Type>, "each kind of type has a row");

    /// What an EmbeddedType says beside its kind.
    struct TypeContents
    {
        std::string_view name;              ///< See EmbeddedType::name.
        std::vector<std::uint32_t> numbers; ///< Those of EmbeddedType::parts.
    };

    /// @return Types as numbers.
    template <typename... Ids>
    [[nodiscard]] TypeContents contentsOf(Ids... ids)
    {
        return { .name = {}, .numbers = { std::to_underlying(ids)... } };
    }

    [[nodiscard]] std::vector<std::uint32_t> numbersOf(std::vector<TypeId> const& ids)
    {
        return ids | std::views::transform([](TypeId id) { return std::to_underlying(id); })
               | std::ranges::to<std::vector>();
    }

    /// Takes a type apart. Each function names all members of its type: a new member that the tables do not
    /// have would be lost in silence, but here it does not compile. Whoever adds one also changes TypeMakers.
    struct TypeReader
    {
        TypeContents operator()(typedtree::PrimitiveType const& type) const
        {
            auto const& [primitive] = type;
            return contentsOf(primitive);
        }

        TypeContents operator()(typedtree::TypeVariable const& type) const
        {
            auto const& [index] = type;
            return { .name = {}, .numbers = { index } };
        }

        TypeContents operator()(typedtree::FunctionType const& type) const
        {
            auto const& [parameter, result, passing] = type;
            return contentsOf(parameter, result, passing);
        }

        TypeContents operator()(typedtree::ListType const& type) const
        {
            auto const& [element] = type;
            return contentsOf(element);
        }

        TypeContents operator()(typedtree::OptionType const& type) const
        {
            auto const& [value] = type;
            return contentsOf(value);
        }

        TypeContents operator()(typedtree::ResultType const& type) const
        {
            auto const& [ok, error] = type;
            return contentsOf(ok, error);
        }

        TypeContents operator()(typedtree::TupleType const& type) const
        {
            auto const& [elements] = type;
            return { .name = {}, .numbers = numbersOf(elements) };
        }

        TypeContents operator()(typedtree::RefType const& type) const
        {
            auto const& [value] = type;
            return contentsOf(value);
        }

        TypeContents operator()(typedtree::LazyType const& type) const
        {
            auto const& [value] = type;
            return contentsOf(value);
        }

        TypeContents operator()(typedtree::SeqType const& type) const
        {
            auto const& [element] = type;
            return contentsOf(element);
        }

        TypeContents operator()(typedtree::NamedType const& type) const
        {
            // CatalogueWriter refuses all modules but BuiltinModule.
            [[maybe_unused]] auto const& [module, name, arguments] = type;
            return { .name = name, .numbers = numbersOf(arguments) };
        }
    };

    [[nodiscard]] std::vector<TypeLimit> limitsIn(std::uint8_t mask)
    {
        return std::views::iota(std::size_t { 0 }, TypeLimitCount)
               | std::views::filter([&](std::size_t bit) { return ((mask >> bit) & 0b1) != 0; })
               | std::views::transform([](std::size_t bit) { return static_cast<TypeLimit>(bit); })
               | std::ranges::to<std::vector>();
    }

    /// @return A text as a string literal, with a line of the source for each of its lines that is not empty.
    [[nodiscard]] std::string literalOf(std::string_view text)
    {
        auto literal = std::string { "\"" };
        auto isAtLineStart = false;
        for (auto const character: text)
        {
            if (std::exchange(isAtLineStart, character == '\n') && character != '\n')
                literal += "\"\n        \"";
            if (character == '\n')
                literal += "\\n";
            else if (character == '"' || character == '\\')
                literal += { '\\', character };
            else
                literal += character;
        }
        return literal + '"';
    }

    /// @return See EmbeddedDeclarations::text.
    [[nodiscard]] std::string declarationsIn(LibraryFile const& file)
    {
        auto diagnostics = Diagnostics { file.name };
        auto ranges = std::vector<SourceRange> {};
        auto const addTypes = [&](std::span<syntax::StmtPtr const> statements) {
            for (auto const& statement: statements)
                if (std::holds_alternative<syntax::TypeDecl>(statement->node))
                    ranges.push_back(statement->range);
        };
        if (file.name.ends_with(NativesExtension))
        {
            auto const natives = syntax::parseNatives(file.content, file.name, diagnostics);
            // The values are in the other tables. A new kind of declaration does not compile here.
            [[maybe_unused]] auto const& [values, closedTypes, hiddenTypes, types] = natives;
            addTypes(types);
            std::ranges::transform(closedTypes, std::back_inserter(ranges), &syntax::ClosedType::range);
            std::ranges::transform(hiddenTypes, std::back_inserter(ranges), &syntax::HiddenType::range);
        }
        else
        {
            addTypes(syntax::parse(file.content, file.name, diagnostics).statements);
        }

        auto text = std::string {};
        auto lastEnd = std::size_t { 0 };
        for (auto const& [index, line]: file.content | std::views::split('\n') | std::views::enumerate)
        {
            if (std::ranges::any_of(ranges, [&](SourceRange const& range) {
                    return std::cmp_less_equal(range.line, index + 1)
                           && std::cmp_greater_equal(range.endLine, index + 1);
                }))
            {
                text.append_range(line);
                lastEnd = text.size() + 1;
            }
            text += '\n';
        }
        return text.substr(0, lastEnd);
    }

    /// Writes the entries of a table one after another.
    class TableWriter
    {
      public:
        /// @param type The type of the entries.
        /// @param name The name of the table.
        TableWriter(std::string_view type, std::string_view name): _type { type }, _name { name } {}

        /// @param entry An expression of the type of the entries.
        void add(std::string_view entry)
        {
            std::format_to(std::back_inserter(_rows), "    {},\n", entry);
            ++_count;
        }

        /// Adds an entry for each element of a range.
        /// @param write Returns the expression for an element.
        /// @return Where they are, as an expression.
        template <std::ranges::input_range Range, typename Write>
        [[nodiscard]] std::string addAll(Range&& elements, Write const& write)
        {
            auto const first = _count;
            for (auto const& element: std::forward<Range>(elements))
                add(write(element));
            return std::format("{{ .first = {}, .count = {} }}", first, _count - first);
        }

        /// @return The definition of the table.
        [[nodiscard]] std::string definition() const
        {
            return std::format(
                "constexpr auto {} = std::array<{}, {}> {{\n{}}};\n\n", _name, _type, _count, _rows);
        }

      private:
        std::string_view _type;
        std::string_view _name;
        std::string _rows;
        std::size_t _count = 0;
    };

    /// @return A value of an enum as an expression.
    template <typename Enum>
    [[nodiscard]] std::string valueOf(std::string_view type, Enum value)
    {
        return std::format("static_cast<{}>({})", type, std::to_underlying(value));
    }

    /// Writes the tables of a catalogue. It takes everything apart by naming all members, as TypeReader does.
    class CatalogueWriter
    {
      public:
        void add(LibraryFile const& file)
        {
            _declarations.add(std::format("EmbeddedDeclarations {{ .file = {}, .text =\n        {} }}",
                                          literalOf(file.name),
                                          literalOf(declarationsIn(file))));
        }

        /// @return What the tables have no place for, if there is something.
        [[nodiscard]] std::optional<std::string> add(CatalogueFunction const& function)
        {
            auto const& [name, type, effects, arity, isNative, sources, marks, visibility, runsOn] = function;
            auto const& [arrows, shown, kept, hasUnknownName] = effects;
            auto const& [hasNew, isUnsure, owner, parameters, stored] = sources;
            if (shown || kept || hasUnknownName
                || std::ranges::any_of(arrows, &LatentEffects::hasUnknownName))
                return std::format("the effects of '{}' have something that no head can state", name);
            if (!owner.empty())
                return std::format("'{}' gives the value of '{}'", name, owner);
            if (isForeign(type))
                return foreignTypeOf(name);
            _functions.add(std::format(
                "EmbeddedFunction {{ .name = {}, .type = {}, .arrows = {}, .arity = {}, .isNative = {}, "
                ".hasNew = {}, .isUnsure = {}, .kept = {}, .stored = {}, .marks = {}, .visibility = {}, "
                ".runsOn = {} }}",
                literalOf(name),
                scheme(type),
                _arrows.addAll(arrows, [&](LatentEffects const& arrow) { return arrowOf(arrow); }),
                arity,
                isNative,
                hasNew,
                isUnsure,
                _kept.addAll(parameters, [](Kept each) { return valueOf("Kept", each); }),
                _stored.addAll(stored,
                               [](StoredArgument const& each) {
                                   auto const& [canBeStored, lentTo] = each;
                                   return std::format(
                                       "StoredArgument {{ .canBeStored = {}, .lentTo = {:#b} }}",
                                       canBeStored,
                                       lentTo);
                               }),
                _marks.addAll(marks, [](MarkKind each) { return valueOf("MarkKind", each); }),
                valueOf("Visibility", visibility),
                valueOf("RunsOn", runsOn)));
            return std::nullopt;
        }

        /// @return What the tables have no place for, if there is something.
        [[nodiscard]] std::optional<std::string> add(CatalogueProperty const& property)
        {
            auto const& [row, type] = property;
            if (isForeign(type))
                return foreignTypeOf(row.name);
            _properties.add(std::format("EmbeddedScheme {}", scheme(type)));
            return std::nullopt;
        }

        /// @return The whole source.
        [[nodiscard]] std::string source() const
        {
            auto definitions = std::string {};
            for (auto const* const table: { &_declarations,
                                            &_functions,
                                            &_properties,
                                            &_types,
                                            &_arrows,
                                            &_limits,
                                            &_numbers,
                                            &_kept,
                                            &_stored,
                                            &_marks })
                definitions += table->definition();
            return std::format(
                "// Generated by endo-write-catalogue. Do not edit.\n"
                "#include <array>\n"
                "#include <cstdint>\n"
                "\n"
                "#include <frontend/catalogue/EmbeddedCatalogue.hpp>\n"
                "\n"
                "namespace\n"
                "{{\n"
                "using namespace endo::frontend;\n"
                "using endo::frontend::syntax::RunsOn;\n"
                "using endo::frontend::syntax::Visibility;\n"
                "using endo::typedtree::Effect;\n"
                "using endo::typedtree::MarkKind;\n"
                "\n"
                "{}"
                "}} // namespace\n"
                "\n"
                "endo::frontend::EmbeddedCatalogue endo::frontend::embeddedCatalogue() noexcept\n"
                "{{\n"
                "    return {{ .declarations = Declarations,\n"
                "             .functions = Functions,\n"
                "             .properties = Properties,\n"
                "             .types = Types,\n"
                "             .arrows = Arrows,\n"
                "             .limits = Limits,\n"
                "             .numbers = Numbers,\n"
                "             .kept = KeptParameters,\n"
                "             .stored = StoredParameters,\n"
                "             .marks = Marks }};\n"
                "}}\n",
                definitions);
        }

      private:
        [[nodiscard]] static auto typesIn(typedtree::TypeTable const& table)
        {
            return std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(table.size()))
                   | std::views::transform([&](uint32_t id) -> Type const& { return table[TypeId { id }]; });
        }

        /// @return Whether a type has a name that no library file gives it.
        [[nodiscard]] static bool isForeign(Scheme const& scheme)
        {
            return std::ranges::any_of(typesIn(scheme.types), [](Type const& type) {
                auto const* const named = std::get_if<typedtree::NamedType>(&type);
                return named != nullptr && named->module != BuiltinModule;
            });
        }

        [[nodiscard]] static std::string foreignTypeOf(std::string_view name)
        {
            return std::format("the type of '{}' names one of another module", name);
        }

        [[nodiscard]] std::string numbers(std::span<std::uint32_t const> values)
        {
            return _numbers.addAll(values, [](std::uint32_t value) { return std::format("{}", value); });
        }

        [[nodiscard]] std::string typeOf(Type const& type)
        {
            auto const [name, parts] = std::visit(TypeReader {}, type);
            return std::format("EmbeddedType {{ .kind = {}, .name = {}, .parts = {} }}",
                               type.index(),
                               literalOf(name),
                               numbers(parts));
        }

        [[nodiscard]] std::string scheme(Scheme const& scheme)
        {
            auto const& [table, type, variables] = scheme;
            return std::format("{{ .types = {}, .type = {}, .variables = {} }}",
                               _types.addAll(typesIn(table), [&](Type const& each) { return typeOf(each); }),
                               std::to_underlying(type),
                               _limits.addAll(variables, [](std::vector<TypeLimit> const& limits) {
                                   auto mask = 0U;
                                   for (auto const limit: limits)
                                       mask |= 1U << std::to_underlying(limit);
                                   return std::format("0b{:0{}b}", mask, TypeLimitCount);
                               }));
        }

        [[nodiscard]] std::string arrowOf(LatentEffects const& arrow)
        {
            // The last one is refused above.
            [[maybe_unused]] auto const& [effects, ofParameters, hasUnknownName] = arrow;
            auto own = std::string {};
            for (auto const& info: typedtree::EffectInfos)
                if (effects.contains(info.effect))
                    own += std::format("{}, ", valueOf("Effect", info.effect));
            return std::format(
                "EmbeddedArrow {{ .own = {{ {}}}, .ofParameters = {} }}", own, numbers(ofParameters));
        }

        TableWriter _declarations { "EmbeddedDeclarations", "Declarations" };
        TableWriter _functions { "EmbeddedFunction", "Functions" };
        TableWriter _properties { "EmbeddedScheme", "Properties" };
        TableWriter _types { "EmbeddedType", "Types" };
        TableWriter _arrows { "EmbeddedArrow", "Arrows" };
        TableWriter _limits { "std::uint8_t", "Limits" };
        TableWriter _numbers { "std::uint32_t", "Numbers" };
        TableWriter _kept { "Kept", "KeptParameters" };
        TableWriter _stored { "StoredArgument", "StoredParameters" };
        TableWriter _marks { "MarkKind", "Marks" };
    };
} // namespace

Scheme schemeFrom(EmbeddedCatalogue const& catalogue, EmbeddedScheme const& scheme)
{
    auto types = typedtree::TypeTable {};
    for (auto const& [kind, name, parts]: entriesOf(catalogue.types, scheme.types))
        std::ignore = types.intern(TypeMakers.at(kind)(name, entriesOf(catalogue.numbers, parts)));
    return { .types = std::move(types),
             .type = TypeId { scheme.type },
             .variables = entriesOf(catalogue.limits, scheme.variables) | std::views::transform(limitsIn)
                          | std::ranges::to<std::vector>() };
}

CatalogueFunction functionFrom(EmbeddedCatalogue const& catalogue, EmbeddedFunction const& function)
{
    auto const arrowFrom = [&](EmbeddedArrow const& arrow) {
        return LatentEffects { .own = arrow.own,
                               .ofParameters = entriesOf(catalogue.numbers, arrow.ofParameters)
                                               | std::ranges::to<std::vector>() };
    };
    return {
        .name = std::string { function.name },
        .type = schemeFrom(catalogue, function.type),
        .effects = { .arrows = entriesOf(catalogue.arrows, function.arrows) | std::views::transform(arrowFrom)
                               | std::ranges::to<std::vector>(),
                     .shown = {},
                     .kept = {} },
        .arity = function.arity,
        .isNative = function.isNative,
        .sources = { .hasNew = function.hasNew,
                     .isUnsure = function.isUnsure,
                     .owner = {}, // The library has no values that must be closed.
                     .parameters = entriesOf(catalogue.kept, function.kept) | std::ranges::to<std::vector>(),
                     .stored =
                         entriesOf(catalogue.stored, function.stored) | std::ranges::to<std::vector>() },
        .marks = entriesOf(catalogue.marks, function.marks) | std::ranges::to<std::vector>(),
        .visibility = function.visibility,
        .runsOn = function.runsOn,
    };
}

std::expected<std::string, std::string> sourceOf(Catalogue const& catalogue,
                                                 std::span<LibraryFile const> files)
{
    auto writer = CatalogueWriter {};
    for (auto const& file: files)
        writer.add(file);
    for (auto const& function: catalogue.functions())
        if (auto problem = writer.add(function))
            return std::unexpected { *std::move(problem) };
    for (auto const& property: ShellProperties)
    {
        auto const* const known = catalogue.findProperty(property.name);
        if (known == nullptr)
            return std::unexpected { std::format("the catalogue has no property '{}'", property.name) };
        if (auto problem = writer.add(*known))
            return std::unexpected { *std::move(problem) };
    }
    return writer.source();
}

} // namespace endo::frontend
