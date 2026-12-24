// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/AnalysisNames.hpp>
#include <frontend/Utf8.hpp>
#include <frontend/check/FileNames.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

namespace
{
    /// @return A name behind the modules in front of it.
    [[nodiscard]] std::string joined(std::string_view modules, std::string_view name)
    {
        return modules.empty() ? std::string { name } : std::format("{}.{}", modules, name);
    }

    /// @return The part of a name behind its last dot.
    [[nodiscard]] std::string_view lastPartOf(std::string_view name) noexcept
    {
        return name.substr(name.rfind('.') + 1);
    }

    /// @return The number of columns that a text takes.
    [[nodiscard]] uint32_t columnsOf(std::string_view text) noexcept
    {
        auto count = uint32_t { 0 };
        while (!text.empty())
        {
            text.remove_prefix(firstCharacterOf(text).length);
            ++count;
        }
        return count;
    }

    [[nodiscard]] SourceRange rangeBetween(SourcePosition start, SourcePosition end) noexcept
    {
        end = std::max(start, end);
        return { .line = start.line, .column = start.column, .endLine = end.line, .endColumn = end.column };
    }

    /// @return Where a name stands that a part of the tree starts with.
    [[nodiscard]] SourceRange nameAtStart(SourceRange const& range, std::string_view name) noexcept
    {
        return { .line = range.line,
                 .column = range.column,
                 .endLine = range.line,
                 .endColumn = range.column + columnsOf(name) };
    }

    /// @return Where a name stands that a part of the tree ends with.
    [[nodiscard]] SourceRange nameAtEnd(SourceRange const& range, std::string_view name) noexcept
    {
        return { .line = range.endLine,
                 .column = range.endColumn - std::min(columnsOf(name), range.endColumn - 1),
                 .endLine = range.endLine,
                 .endColumn = range.endColumn };
    }

    /// The things that a file defines at its top level and in inline modules, apart from locals.
    enum class DefinedKind : uint8_t
    {
        Value,  ///< A function, value or property.
        Type,   ///< A type.
        Case,   ///< A case, as `Type.Case`.
        Field,  ///< A field, as `Type.field`.
        Module, ///< An inline module.
    };

    /// Where the names of a file are, by their kinds and the names with their modules.
    using Definitions = std::map<std::pair<DefinedKind, std::string>, SourceRange>;

    void addDefinitions(std::span<syntax::StmtPtr const> statements,
                        std::string const& module,
                        Definitions& definitions);

    /// Adds what a statement defines.
    struct DefinitionCollector
    {
        std::string const& module; ///< The inline modules around it.
        Definitions& definitions;  ///< Receives the places.

        void add(DefinedKind kind, std::string_view name, SourceRange const& range) const
        {
            // Where a file defines a name twice, others see the last one.
            definitions.insert_or_assign(std::pair { kind, joined(module, name) }, range);
        }

        void operator()(syntax::Let const& let) const
        {
            for (auto const& binding: let.bindings)
                if (binding.purpose == syntax::BindingPurpose::Program)
                    syntax::forEachName(*binding.target, [this](syntax::Pattern const& pattern) {
                        add(DefinedKind::Value,
                            std::get<syntax::NamePattern>(pattern.node).name,
                            pattern.range);
                    });
        }

        void operator()(syntax::PropertyDecl const& property) const
        {
            add(DefinedKind::Value, property.name.name, property.name.range);
        }

        void operator()(syntax::TypeDecl const& type) const
        {
            add(DefinedKind::Type, type.name.name, type.name.range);
            if (auto const* const record = std::get_if<syntax::RecordDecl>(&type.definition))
                for (auto const& field: record->fields)
                    add(DefinedKind::Field,
                        joined(type.name.name, field.name),
                        nameAtStart(field.range, field.name));
            if (auto const* const choice = std::get_if<syntax::UnionDecl>(&type.definition))
                for (auto const& each: choice->cases)
                    add(DefinedKind::Case, joined(type.name.name, each.name.name), each.name.range);
        }

        void operator()(syntax::ModuleDecl const& inner) const
        {
            add(DefinedKind::Module, inner.name.name, inner.name.range);
            addDefinitions(statementsOf(inner), joined(module, inner.name.name), definitions);
        }

        /// All others define nothing.
        template <typename Statement>
        void operator()(Statement const& /*statement*/) const
        {
        }
    };

    void addDefinitions(std::span<syntax::StmtPtr const> statements,
                        std::string const& module,
                        Definitions& definitions)
    {
        for (auto const& statement: statements)
            std::visit(DefinitionCollector { .module = module, .definitions = definitions }, statement->node);
    }

    /// Goes through the tree of a file and notes each name.
    ///
    /// The functions get the place up to which the names count that are defined in a part of the tree. It is
    /// where the next part starts, not where this one ends, since a part that is being typed ends too early.
    class NameFinder
    {
      public:
        NameFinder(AnalysedFile const& file, Catalogue const& catalogue):
            _file { file }, _catalogue { catalogue }
        {
            auto const& resolved = file.examined.typed.resolved;
            addDefinitions(resolved.file.statements, {}, _own);
            noteHalves(resolved.file.statements);
            for (auto const index:
                 std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(resolved.bindings.size())))
                _bindings.insert_or_assign(resolved.bindings[index].name, index);
            for (auto const index: std::views::iota(std::size_t { 0 }, file.examined.modules.modules.size()))
                _modules.emplace(file.examined.modules.modules[index].name, index);
        }

        [[nodiscard]] AnalysedNames run() &&
        {
            constexpr auto End = SourcePosition { .line = UINT32_MAX, .column = 1 };
            walkAll(_file.examined.typed.resolved.file.statements, End);
            return sorted();
        }

      private:
        /// A name with the index of its symbol in `_symbols`.
        struct Found
        {
            SourceRange range;
            NameRole role {};
            std::size_t symbol = 0;
            std::optional<syntax::NodeId> node;
        };

        // {{{ Symbols

        /// @param key Is the same for the same thing only.
        /// @param make Makes the symbol if it is new.
        /// @return Its index.
        template <typename Make>
        [[nodiscard]] std::size_t symbolFor(std::string key, Make const& make)
        {
            auto const [found, isNew] = _keys.try_emplace(std::move(key), _symbols.size());
            if (isNew)
                _symbols.push_back(make());
            return found->second;
        }

        /// @param file The name of the module in the whole program; empty for this file.
        /// @return Where something is defined; nothing if it is not known or built in.
        [[nodiscard]] std::optional<DefinitionPlace> placeOf(std::string_view file,
                                                             DefinedKind kind,
                                                             std::string name)
        {
            auto const isOwn = file.empty();
            auto const module = _modules.find(file);
            if (!isOwn && module == _modules.end())
                return std::nullopt;
            auto const& definitions = isOwn ? _own : definitionsOf(module->second);
            auto const found = definitions.find(std::pair { kind, std::move(name) });
            if (found == definitions.end())
                return std::nullopt;
            return DefinitionPlace { .file = isOwn ? _file.path
                                                   : _file.examined.modules.modules[module->second].path,
                                     .range = found->second };
        }

        [[nodiscard]] Definitions const& definitionsOf(std::size_t module)
        {
            auto const [found, isNew] = _definitions.try_emplace(module);
            if (isNew)
                addDefinitions(_file.examined.modules.modules[module].file.statements, {}, found->second);
            return found->second;
        }

        [[nodiscard]] std::size_t symbolOf(LocalRef const& ref, std::string_view name)
        {
            return symbolFor(std::format("local {} {}", _function, std::to_underlying(ref.local)), [&] {
                return Symbol { .name = std::string { name },
                                .kind = SymbolKind::Local,
                                .target = ref,
                                .owner = {},
                                .definition = {},
                                .visibleIn = {},
                                .uses = {} };
            });
        }

        /// Notes which half of each property is its second one.
        void noteHalves(std::span<syntax::StmtPtr const> statements)
        {
            for (auto const& statement: statements)
            {
                if (auto const* const property = std::get_if<syntax::PropertyDecl>(&statement->node))
                {
                    for (auto const& accessor: property->accessors | std::views::drop(1))
                        _secondHalves.insert(accessor.function.target->id);
                }
                else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                {
                    if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                        noteHalves(block->statements);
                }
            }
        }

        [[nodiscard]] std::size_t symbolOf(TopLevelRef const& ref, std::string_view /*name*/)
        {
            auto const index = static_cast<std::size_t>(ref.binding);
            auto const& bindings = _file.examined.typed.resolved.bindings;
            auto const& binding = bindings[index];
            auto const isProperty =
                binding.kind == BindingKind::Getter || binding.kind == BindingKind::Setter;
            // The `get` and the `set` of a property are two bindings, one behind the other. Another property
            // of that name can stand there too.
            auto const first = _secondHalves.contains(binding.node) ? index - 1 : index;
            return symbolFor(std::format("top {}", first), [&] {
                auto kind = binding.kind == BindingKind::Function ? SymbolKind::Function : SymbolKind::Value;
                return Symbol { .name = std::string { lastPartOf(binding.name) },
                                .kind = isProperty ? SymbolKind::Property : kind,
                                .target = TopLevelRef { static_cast<typedtree::BindingId>(first) },
                                .owner = {},
                                .definition = {},
                                .visibleIn = {},
                                .uses = {} };
            });
        }

        [[nodiscard]] std::size_t symbolOf(ImportRef const& ref, std::string_view /*name*/)
        {
            return symbolFor(std::format("import {} {}", ref.module, ref.name), [&] {
                auto kind = SymbolKind::Value;
                if (auto const module = _modules.find(ref.module);
                    module != _modules.end() && _file.interfaces[module->second])
                {
                    auto const& values = _file.interfaces[module->second]->values;
                    if (auto const value = values.find(ref.name); value != values.end())
                    {
                        if (value->second.kind != ValueKind::Value)
                            kind = SymbolKind::Property;
                        else if (value->second.arity > 0)
                            kind = SymbolKind::Function;
                    }
                }
                return Symbol { .name = std::string { lastPartOf(ref.name) },
                                .kind = kind,
                                .target = ref,
                                .owner = {},
                                .definition = placeOf(ref.module, DefinedKind::Value, ref.name),
                                .visibleIn = {},
                                .uses = {} };
            });
        }

        [[nodiscard]] std::size_t symbolOf(BuiltinRef const& ref, std::string_view /*name*/)
        {
            return symbolFor("builtin " + ref.name, [&] {
                auto const* const function = _catalogue.findFunction(ref.name);
                auto const kind =
                    function != nullptr && function->arity > 0 ? SymbolKind::Function : SymbolKind::Value;
                auto const isProperty = _catalogue.findProperty(ref.name) != nullptr;
                return Symbol { .name = std::string { lastPartOf(ref.name) },
                                .kind = isProperty ? SymbolKind::Property : kind,
                                .target = ref,
                                .owner = {},
                                .definition = {},
                                .visibleIn = {},
                                .uses = {} };
            });
        }

        [[nodiscard]] std::size_t symbolOf(TypeRef const& ref, std::string_view /*name*/)
        {
            return symbolFor(std::format("type {} {}", ref.module, ref.name), [&] {
                return Symbol { .name = std::string { lastPartOf(ref.name) },
                                .kind = SymbolKind::Type,
                                .target = ref,
                                .owner = {},
                                .definition = placeOf(ref.module, DefinedKind::Type, ref.name),
                                .visibleIn = {},
                                .uses = {} };
            });
        }

        [[nodiscard]] std::size_t symbolOf(CaseRef const& ref, std::string_view /*name*/)
        {
            return symbolFor(std::format("case {} {} {}", ref.type.module, ref.type.name, ref.name), [&] {
                return Symbol { .name = ref.name,
                                .kind = SymbolKind::Case,
                                .target = ref,
                                .owner = ref.type,
                                .definition = placeOf(
                                    ref.type.module, DefinedKind::Case, joined(ref.type.name, ref.name)),
                                .visibleIn = {},
                                .uses = {} };
            });
        }

        /// `tryPort` is another name for the type `Port`.
        [[nodiscard]] std::size_t symbolOf(TryRef const& ref, std::string_view name)
        {
            return symbolOf(ref.type, name);
        }

        [[nodiscard]] std::size_t symbolOf(ConditionRef const& ref, std::string_view /*name*/)
        {
            return symbolFor(std::format("condition {} {}", _statement, ref.name), [&] {
                return Symbol { .name = ref.name,
                                .kind = SymbolKind::Condition,
                                .target = ref,
                                .owner = {},
                                .definition = {},
                                .visibleIn = {},
                                .uses = {} };
            });
        }

        [[nodiscard]] std::size_t symbolOf(Target const& target, std::string_view name)
        {
            return std::visit([&](auto const& ref) { return symbolOf(ref, name); }, target);
        }

        [[nodiscard]] std::size_t symbolOfField(TypeRef const& type, std::string_view name)
        {
            return symbolFor(std::format("field {} {} {}", type.module, type.name, name), [&] {
                return Symbol { .name = std::string { name },
                                .kind = SymbolKind::Field,
                                .target = {},
                                .owner = type,
                                .definition =
                                    placeOf(type.module, DefinedKind::Field, joined(type.name, name)),
                                .visibleIn = {},
                                .uses = {} };
            });
        }

        /// @param key What tells the module apart.
        [[nodiscard]] std::size_t symbolOfModule(std::string const& key,
                                                 std::string_view name,
                                                 std::optional<DefinitionPlace> definition)
        {
            return symbolFor("module " + key, [&] {
                return Symbol { .name = std::string { lastPartOf(name) },
                                .kind = SymbolKind::Module,
                                .target = {},
                                .owner = {},
                                .definition = std::move(definition),
                                .visibleIn = {},
                                .uses = {} };
            });
        }

        /// Finds an imported module, or an inline one in it.
        /// @param path Its name in this file.
        /// @return The module of the program, and the name inside of it; nothing if there is none.
        [[nodiscard]] std::optional<std::pair<std::size_t, std::string>> importedModule(
            std::string_view path) const
        {
            auto length = path.size();
            while (length != std::string_view::npos && length > 0)
            {
                if (auto const found = _file.examined.modules.imports.find(path.substr(0, length));
                    found != _file.examined.modules.imports.end())
                    return std::pair { found->second,
                                       std::string { path.substr(std::min(length + 1, path.size())) } };
                length = path.rfind('.', length - 1);
            }
            return std::nullopt;
        }

        /// @param path A module as a name in this file mentions it.
        /// @return Its symbol; nothing if it is not known.
        [[nodiscard]] std::optional<std::size_t> symbolOfModule(std::string const& path)
        {
            if (auto const own = ownModule(path))
                return symbolOfModule(
                    "own " + *own, *own, placeOf({}, DefinedKind::Module, std::string { *own }));
            if (auto const imported = importedModule(path))
            {
                auto const& [index, inner] = *imported;
                auto const& module = _file.examined.modules.modules[index];
                if (inner.empty())
                    return symbolOfModule(
                        "import " + module.name,
                        path,
                        DefinitionPlace {
                            .file = module.path,
                            .range = { .line = 1, .column = 1, .endLine = 1, .endColumn = 1 } });
                if (auto place = placeOf(module.name, DefinedKind::Module, inner))
                    return symbolOfModule(
                        std::format("import {} {}", module.name, inner), path, std::move(place));
            }
            if (_catalogue.hasModule(path))
                return symbolOfModule("builtin " + path, path, std::nullopt);
            return std::nullopt;
        }

        /// @param path A module as it can be written at the current place.
        /// @return The whole name of an inline module of this file, seen from the innermost one outwards.
        [[nodiscard]] std::optional<std::string> ownModule(std::string_view path) const
        {
            auto around = std::string_view { _module };
            while (true)
            {
                auto name = joined(around, path);
                if (_own.contains(std::pair { DefinedKind::Module, name }))
                    return name;
                if (around.empty())
                    return std::nullopt;
                around = around.substr(0, around.contains('.') ? around.rfind('.') : 0);
            }
        }

        /// Finds what a name in the list of an `open` is.
        [[nodiscard]] std::optional<Target> memberOf(std::string const& path, std::string const& name) const
        {
            if (auto const own = ownModule(path))
            {
                auto const whole = joined(*own, name);
                if (auto const binding = _bindings.find(whole); binding != _bindings.end())
                    return TopLevelRef { static_cast<typedtree::BindingId>(binding->second) };
                if (_own.contains(std::pair { DefinedKind::Type, whole }))
                    return TypeRef { .module = {}, .name = whole };
            }
            if (auto const imported = importedModule(path))
            {
                auto const* const known = _file.interfaces[imported->first].get();
                if (known == nullptr)
                    return std::nullopt;
                auto const& interface = *known;
                auto const whole = joined(imported->second, name);
                if (interface.values.contains(whole))
                    return ImportRef { .module = interface.name, .name = whole };
                if (interface.types.contains(whole))
                    return TypeRef { .module = interface.name, .name = whole };
                for (auto const& [type, description]: interface.types)
                    if (std::ranges::contains(description.cases, name)
                        && type.substr(0, type.contains('.') ? type.rfind('.') : 0) == imported->second)
                        return CaseRef { .type = { .module = interface.name, .name = type }, .name = name };
            }
            if (auto const whole = joined(path, name); _catalogue.findFunction(whole) != nullptr)
                return BuiltinRef { whole };
            return std::nullopt;
        }

        // }}}
        // {{{ Notes

        void note(SourceRange const& range,
                  NameRole role,
                  std::size_t symbol,
                  std::optional<syntax::NodeId> node = std::nullopt)
        {
            // After an error of the parser, a name can be empty.
            if (startOf(range) == endOf(range))
                return;
            _found.push_back({ .range = range, .role = role, .symbol = symbol, .node = node });
            if (role == NameRole::Definition && !_symbols[symbol].definition)
                _symbols[symbol].definition = DefinitionPlace { .file = _file.path, .range = range };
        }

        /// Notes the modules, or the type, in front of a name.
        /// @param parts Each one with its place.
        /// @param target What the name behind them refers to; null if it is a module.
        void noteQualifiers(std::span<std::pair<SourceRange, std::string_view> const> parts,
                            Target const* target)
        {
            auto path = std::string {};
            for (auto const& [range, name]: parts)
            {
                path = joined(path, name);
                auto const* const ofUnion = target == nullptr ? nullptr : std::get_if<CaseRef>(target);
                auto const isLast = &range == &parts.back().first;
                if (isLast && ofUnion != nullptr && lastPartOf(ofUnion->type.name) == name)
                    note(range, NameRole::Use, symbolOf(ofUnion->type, name));
                else if (auto const module = symbolOfModule(path))
                    note(range, NameRole::Use, *module);
            }
        }

        /// Splits a name that the tree has as one text.
        /// @param range Starts where the name does.
        [[nodiscard]] static std::vector<std::pair<SourceRange, std::string_view>> partsAt(
            SourceRange const& range, std::string_view name)
        {
            auto parts = std::vector<std::pair<SourceRange, std::string_view>> {};
            auto place = range;
            for (auto const piece: name | std::views::split('.'))
            {
                auto const part = std::string_view { piece };
                parts.emplace_back(nameAtStart(place, part), part);
                place.column = parts.back().first.endColumn + 1;
            }
            return parts;
        }

        /// Notes a name with modules in front of it that starts a node.
        void noteWhole(syntax::NodeId node, SourceRange const& range, std::string_view name)
        {
            auto const& targets = _file.examined.typed.resolved.targets;
            auto const target = targets.find(node);
            if (target == targets.end())
                return;
            auto const parts = partsAt(range, name);
            auto const symbol = symbolOf(target->second, parts.back().second);
            noteQualifiers(std::span { parts }.first(parts.size() - 1), &target->second);
            note(parts.back().first, NameRole::Use, symbol, node);
        }

        /// @param node An expression or pattern.
        /// @param access How a field of it is read: behind `?.` the type of the content of an option counts.
        /// @return The type of its value, if that is one with a name.
        [[nodiscard]] std::optional<TypeRef> namedTypeOf(
            syntax::NodeId node, syntax::FieldAccess access = syntax::FieldAccess::Direct) const
        {
            auto const found = _file.examined.typed.typeOf.find(node);
            if (found == _file.examined.typed.typeOf.end())
                return std::nullopt;
            auto const* type = &_file.examined.typed.types[found->second];
            if (auto const* const option = std::get_if<typedtree::OptionType>(type);
                option != nullptr && access == syntax::FieldAccess::Optional)
                type = &_file.examined.typed.types[option->value];
            auto const* const named = std::get_if<typedtree::NamedType>(type);
            return named == nullptr
                       ? std::nullopt
                       : std::optional { TypeRef { .module = named->module, .name = named->name } };
        }

        // }}}
        // {{{ Patterns

        /// @param visible Where the names count that it defines.
        void walkPattern(syntax::Pattern const& pattern, SourceRange const& visible)
        {
            std::visit([&](auto const& node) { visit(pattern, node, visible); }, pattern.node);
        }

        void visit(syntax::Pattern const& pattern,
                   syntax::NamePattern const& name,
                   SourceRange const& visible)
        {
            auto const& targets = _file.examined.typed.resolved.targets;
            auto const target = targets.find(pattern.id);
            if (target == targets.end())
                return;
            auto const symbol = symbolOf(target->second, name.name);
            note(pattern.range, NameRole::Definition, symbol, pattern.id);
            _symbols[symbol].visibleIn = visible;
        }

        void visit(syntax::Pattern const& pattern,
                   syntax::ConstructorPattern const& constructor,
                   SourceRange const& visible)
        {
            noteWhole(pattern.id, pattern.range, constructor.name);
            if (constructor.argument)
                walkPattern(*constructor.argument, visible);
        }

        void visit(syntax::Pattern const& pattern,
                   syntax::RecordPattern const& record,
                   SourceRange const& visible)
        {
            auto const type = namedTypeOf(pattern.id);
            for (auto const& field: record.fields)
            {
                noteField(type, field.range, field.name);
                walkPattern(*field.pattern, visible);
            }
        }

        template <typename Node>
        void visit(syntax::Pattern const& /*pattern*/, Node const& node, SourceRange const& visible)
        {
            syntax::forEachChild(node, [&](auto const& child) {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
                    walkPattern(child, visible);
                else
                    walk(child, endOf(child.range));
            });
        }

        /// Notes the name of a field at the start of a part of a record.
        void noteField(std::optional<TypeRef> const& type, SourceRange const& range, std::string_view name)
        {
            if (type)
                note(nameAtStart(range, name), NameRole::Use, symbolOfField(*type, name));
        }

        // }}}
        // {{{ Types

        void visit(syntax::TypeExpr const& type, syntax::NamedType const& named, SourcePosition limit)
        {
            noteWhole(type.id, type.range, named.name);
            walkChildren(named, limit);
        }

        // }}}
        // {{{ Expressions

        void visit(syntax::Expr const& expr, syntax::Name const& name, SourcePosition /*limit*/)
        {
            noteWhole(expr.id, expr.range, name.name);
        }

        void visit(syntax::Expr const& expr, syntax::Field const& field, SourcePosition limit)
        {
            auto const& targets = _file.examined.typed.resolved.targets;
            auto const range = nameAtEnd(expr.range, field.name);
            if (auto const target = targets.find(expr.id); target != targets.end())
            {
                auto parts = std::vector<std::pair<SourceRange, std::string_view>> {};
                auto const* base = field.base.get();
                while (auto const* const inner = std::get_if<syntax::Field>(&base->node))
                {
                    parts.emplace_back(nameAtEnd(base->range, inner->name), inner->name);
                    base = inner->base.get();
                }
                if (auto const* const head = std::get_if<syntax::Name>(&base->node))
                    parts.emplace_back(base->range, head->name);
                std::ranges::reverse(parts);
                noteQualifiers(parts, &target->second);
                note(range, NameRole::Use, symbolOf(target->second, field.name), expr.id);
                return;
            }
            walk(*field.base, limit);
            if (auto const member = _file.examined.typed.members.find(expr.id);
                member != _file.examined.typed.members.end())
                note(range, NameRole::Use, symbolOf(member->second.function, field.name), expr.id);
            else if (auto const type = namedTypeOf(field.base->id, field.access))
                note(range, NameRole::Use, symbolOfField(*type, field.name), expr.id);
        }

        void visit(syntax::Expr const& expr, syntax::Record const& record, SourcePosition limit)
        {
            for (auto const& field: record.fields)
                noteField(namedTypeOf(expr.id), field.range, field.name);
            walkChildren(record, limit);
        }

        void visit(syntax::Expr const& expr, syntax::Update const& update, SourcePosition limit)
        {
            for (auto const& field: update.fields)
                noteField(namedTypeOf(expr.id), field.range, field.name);
            walkChildren(update, limit);
        }

        void visit(syntax::Expr const& /*expr*/, syntax::LetIn const& let, SourcePosition limit)
        {
            walkScope(let, limit);
        }

        void visit(syntax::Expr const& /*expr*/, syntax::Block const& block, SourcePosition limit)
        {
            walkScope(block, limit);
        }

        /// Visits an expression with statements. What they define counts up to its end.
        template <typename Part>
        void walkScope(Part const& part, SourcePosition limit)
        {
            auto const outside = std::exchange(_scopeEnd, limit);
            walkChildren(part, limit);
            _scopeEnd = outside;
        }

        void visit(syntax::Expr const& /*expr*/, syntax::Lambda const& lambda, SourcePosition limit)
        {
            walkParameters(lambda.parameters, limit);
            if (lambda.type)
                walk(*lambda.type, limit);
            walk(*lambda.body, limit);
        }

        void visit(syntax::Expr const& /*expr*/, syntax::Match const& match, SourcePosition limit)
        {
            walk(*match.subject, limit);
            walkArms(match.arms, limit);
        }

        void visit(syntax::Expr const& /*expr*/, syntax::TryWith const& attempt, SourcePosition limit)
        {
            walk(*attempt.body, limitBefore(attempt.arms, 0, limit));
            walkArms(attempt.arms, limit);
        }

        void walkArms(std::vector<syntax::Arm> const& arms, SourcePosition limit)
        {
            for (auto const index: std::views::iota(std::size_t { 0 }, arms.size()))
            {
                auto const& arm = arms[index];
                auto const end = limitBefore(arms, index + 1, limit);
                walkPattern(*arm.pattern, rangeBetween(endOf(arm.pattern->range), end));
                walkChildren(std::span { &arm.guard, 1 }, end);
                walk(*arm.body, end);
            }
        }

        void visit(syntax::Expr const& /*expr*/,
                   syntax::Comprehension const& comprehension,
                   SourcePosition limit)
        {
            for (auto const& generator: comprehension.generators)
            {
                walk(*generator.source, limit);
                walkPattern(*generator.pattern, rangeBetween(endOf(generator.source->range), limit));
                walkChildren(std::span { &generator.guard, 1 }, limit);
            }
            walk(*comprehension.body, limit);
        }

        // }}}
        // {{{ Statements

        void visit(syntax::Stmt const& statement, syntax::Let const& let, SourcePosition limit)
        {
            auto const isRecursive = let.recursion == syntax::Recursion::Recursive;
            auto const visible =
                rangeBetween(isRecursive ? startOf(statement.range) : endOf(statement.range), _scopeEnd);
            for (auto const index: std::views::iota(std::size_t { 0 }, let.bindings.size()))
            {
                auto const& binding = let.bindings[index];
                if (binding.purpose == syntax::BindingPurpose::Condition)
                {
                    walkCondition(binding, limit);
                    continue;
                }
                walkPattern(*binding.target, visible);
                walkRightSide(binding, limitBefore(let.bindings, index + 1, limit), isTopFunction(binding));
            }
        }

        /// Visits the condition of a type, see liftConditions(). The rest of its function is nowhere in the
        /// source.
        void walkCondition(syntax::Binding const& binding, SourcePosition limit)
        {
            auto const outside = std::exchange(_function, ++_functionCount);
            walk(*binding.body, limit);
            _function = outside;
        }

        /// @return Whether the locals of a definition are numbered on their own, see
        ///         ResolvedFile::mainLocalCount.
        [[nodiscard]] bool isTopFunction(syntax::Binding const& binding) const
        {
            if (_depth > 0)
                return false;
            auto const& resolved = _file.examined.typed.resolved;
            auto const target = resolved.targets.find(binding.target->id);
            auto const* const top =
                target == resolved.targets.end() ? nullptr : std::get_if<TopLevelRef>(&target->second);
            return !binding.parameters.empty()
                   || (top != nullptr
                       && resolved.bindings[static_cast<std::size_t>(top->binding)].kind
                              == BindingKind::Function);
        }

        /// Visits all of a definition but its name.
        void walkRightSide(syntax::Binding const& binding, SourcePosition limit, bool hasOwnLocals)
        {
            auto const outside = _function;
            if (hasOwnLocals)
                _function = ++_functionCount;
            walkParameters(binding.parameters, limit);
            if (binding.type)
                walk(*binding.type, limit);
            walkChildren(binding.clauses, limit);
            walk(*binding.body, limit);
            _function = outside;
        }

        void walkParameters(std::vector<syntax::Parameter> const& parameters, SourcePosition limit)
        {
            for (auto const& parameter: parameters)
            {
                walkPattern(*parameter.pattern, rangeBetween(endOf(parameter.range), limit));
                if (parameter.type)
                    walk(*parameter.type, limit);
            }
        }

        void visit(syntax::Stmt const& /*statement*/,
                   syntax::PropertyDecl const& property,
                   SourcePosition limit)
        {
            for (auto const index: std::views::iota(std::size_t { 0 }, property.accessors.size()))
            {
                auto const& accessor = property.accessors[index];
                auto const& targets = _file.examined.typed.resolved.targets;
                auto const target = targets.find(accessor.function.target->id);
                if (index == 0 && target != targets.end())
                {
                    auto const symbol = symbolOf(target->second, property.name.name);
                    note(property.name.range, NameRole::Definition, symbol);
                    _symbols[symbol].visibleIn = rangeBetween(endOf(accessor.function.range), _scopeEnd);
                }
                auto const end = index + 1 < property.accessors.size()
                                     ? startOf(property.accessors[index + 1].function.range)
                                     : limit;
                walkRightSide(accessor.function, end, _depth == 0);
            }
        }

        void visit(syntax::Stmt const& /*statement*/, syntax::TypeDecl const& type, SourcePosition limit)
        {
            auto const ref = TypeRef { .module = {}, .name = joined(_module, type.name.name) };
            note(type.name.range, NameRole::Definition, symbolOf(ref, type.name.name));
            if (auto const* const record = std::get_if<syntax::RecordDecl>(&type.definition))
                for (auto const& field: record->fields)
                    note(nameAtStart(field.range, field.name),
                         NameRole::Definition,
                         symbolOfField(ref, field.name));
            if (auto const* const choice = std::get_if<syntax::UnionDecl>(&type.definition))
                for (auto const& each: choice->cases)
                    note(each.name.range,
                         NameRole::Definition,
                         symbolOf(CaseRef { .type = ref, .name = each.name.name }, each.name.name));
            walkChildren(type, limit);
        }

        void visit(syntax::Stmt const& /*statement*/, syntax::ModuleDecl const& module, SourcePosition limit)
        {
            auto name = joined(_module, module.name.name);
            note(module.name.range, NameRole::Definition, symbolOfModule("own " + name, name, std::nullopt));
            auto const outside = std::exchange(_module, std::move(name));
            walkAll(statementsOf(module), limit);
            _module = outside;
        }

        void visit(syntax::Stmt const& /*statement*/,
                   syntax::ImportStmt const& import,
                   SourcePosition /*limit*/)
        {
            noteQualifiers(partsAt(import.module.range, import.module.name), nullptr);
        }

        void visit(syntax::Stmt const& /*statement*/, syntax::OpenStmt const& open, SourcePosition /*limit*/)
        {
            noteQualifiers(partsAt(open.module.range, open.module.name), nullptr);
            for (auto const& name: open.names)
                if (auto const target = memberOf(open.module.name, name.name))
                    note(name.range, NameRole::Use, symbolOf(*target, name.name));
        }

        void visit(syntax::Stmt const& /*statement*/, syntax::For const& loop, SourcePosition limit)
        {
            walk(*loop.source, limit);
            walkPattern(*loop.pattern, rangeBetween(endOf(loop.source->range), limit));
            walkChildren(loop.clauses, limit);
            walk(*loop.body, limit);
        }

        /// Visits the statements of the file or of an inline module.
        void walkAll(std::span<syntax::StmtPtr const> statements, SourcePosition limit)
        {
            auto const outside = std::exchange(_scopeEnd, limit);
            for (auto const index: std::views::iota(std::size_t { 0 }, statements.size()))
            {
                ++_statement;
                auto const& statement = *statements[index];
                auto const end =
                    index + 1 < statements.size() ? startOf(statements[index + 1]->range) : limit;
                std::visit([&](auto const& node) { visit(statement, node, end); }, statement.node);
            }
            _scopeEnd = outside;
        }

        // }}}
        // {{{ Walking the tree

        /// @return Where one of several parts starts; the limit if there is no such part.
        template <typename Part>
        [[nodiscard]] static SourcePosition limitBefore(std::vector<Part> const& parts,
                                                        std::size_t index,
                                                        SourcePosition limit)
        {
            return index < parts.size() ? startOf(parts[index].range) : limit;
        }

        template <typename Node>
        void walk(Node const& node, SourcePosition limit)
        {
            ++_depth;
            std::visit([&](auto const& part) { visit(node, part, limit); }, node.node);
            --_depth;
        }

        /// For all nodes without a rule of their own.
        template <typename Node, typename Part>
        void visit(Node const& /*node*/, Part const& part, SourcePosition limit)
        {
            walkChildren(part, limit);
        }

        /// Visits the nodes below a part. What one of them defines counts up to the next one.
        template <typename Part>
        void walkChildren(Part const& part, SourcePosition limit)
        {
            auto children = std::vector<NodeRef> {};
            auto const add = [&](auto const& child) {
                children.emplace_back(&child);
            };
            if constexpr (requires { part.begin(); })
                std::ranges::for_each(part, [&](auto const& each) {
                    if (each)
                        add(*each);
                });
            else
                syntax::forEachChild(part, add);
            for (auto const index: std::views::iota(std::size_t { 0 }, children.size()))
            {
                auto const end = index + 1 < children.size()
                                     ? std::visit([](auto const* next) { return startOf(next->range); },
                                                  children[index + 1])
                                     : limit;
                std::visit([&](auto const* child) { walk(*child, end); }, children[index]);
            }
        }

        // }}}

        /// @return The names in the order of their places, and the symbols in that of their first names.
        [[nodiscard]] AnalysedNames sorted()
        {
            // A bare field in braces is a field and a variable at the same place.
            std::ranges::stable_sort(_found, {}, [this](Found const& each) {
                return std::tuple { each.range, _symbols[each.symbol].kind == SymbolKind::Field };
            });
            auto result = AnalysedNames { .symbols = {}, .names = {} };
            auto order = std::vector<std::optional<std::size_t>>(_symbols.size());
            result.symbols.reserve(_symbols.size());
            result.names.reserve(_found.size());
            for (auto const& each: _found)
            {
                auto& index = order[each.symbol];
                if (!index)
                {
                    index = result.symbols.size();
                    result.symbols.push_back(std::move(_symbols[each.symbol]));
                }
                auto& symbol = result.symbols[*index];
                if (each.role == NameRole::Use)
                    symbol.uses.push_back(each.range);
                result.names.push_back(
                    { .range = each.range, .role = each.role, .symbol = &symbol, .node = each.node });
            }
            return result;
        }

        AnalysedFile const& _file;
        Catalogue const& _catalogue;
        Definitions _own;                                 ///< What this file defines.
        std::unordered_set<syntax::NodeId> _secondHalves; ///< See noteHalves().
        std::map<std::size_t, Definitions> _definitions;  ///< What the modules define that were asked for.
        std::map<std::string, std::size_t, std::less<>>
            _modules; ///< The modules by their names in the program.
        std::map<std::string, uint32_t, std::less<>> _bindings; ///< The last binding of each name.
        std::vector<Symbol> _symbols;
        std::unordered_map<std::string, std::size_t> _keys; ///< The symbols, see symbolFor().
        std::vector<Found> _found;
        SourcePosition
            _scopeEnd;       ///< Up to where a definition counts that is a statement at the current place.
        std::string _module; ///< The inline modules around the current place.
        uint32_t _statement = 0;     ///< Counts the statements outside of functions.
        uint32_t _function = 0;      ///< The function whose locals are visited; 0 for what is outside of all.
        uint32_t _functionCount = 0; ///< The number of functions so far.
        uint32_t _depth = 0;         ///< The number of nodes around the current one, without inline modules.
    };
} // namespace

AnalysedNames namesIn(AnalysedFile const& file, Catalogue const& catalogue)
{
    return NameFinder { file, catalogue }.run();
}

} // namespace endo::frontend
