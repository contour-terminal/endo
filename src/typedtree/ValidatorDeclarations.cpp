// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <functional>
#include <ranges>
#include <set>
#include <span>
#include <string_view>
#include <unordered_set>
#include <utility>

#include "ValidatorParts.hpp"

namespace endo::typedtree::validation
{

namespace
{
    /// The marks that a built-in can declare. The others belong to nodes that are no calls.
    constexpr auto CallMarks = std::to_array<MarkKind>({
        MarkKind::Overflow,
        MarkKind::DivisionByZero,
        MarkKind::ShiftAmount,
        MarkKind::NegativeExponent,
        MarkKind::NotANumber,
    });

    /// The built-in types without visible parts.
    constexpr auto OpaqueBuiltins =
        std::to_array<std::string_view>({ "Buffer", "Connection", "FileHandle", "Lock", "Server" });

    /// @return Whether a type is `lazy<'a> -> 'a`, with `'a` the first generic.
    bool isTypeOfForce(Facts const& facts, TypeId type)
    {
        auto const* const function = facts.as<FunctionType>(type);
        auto const* const lazy = function ? facts.as<LazyType>(function->parameter) : nullptr;
        auto const* const variable = lazy ? facts.as<TypeVariable>(lazy->value) : nullptr;
        return variable && variable->index == 0 && function->result == lazy->value;
    }

    /// @return Whether a type is `list<str>`.
    bool isTypeOfArgs(Facts const& facts, TypeId type)
    {
        auto const* const list = facts.as<ListType>(type);
        return list && facts.primitive(list->element) == Primitive::Str;
    }

    /// A built-in that belongs to the language, so that its signature is known without the catalogue. It has
    /// no marks, and its generics have no restrictions.
    struct LanguageBuiltin
    {
        std::string_view name;                           ///< Its name.
        bool (*isType)(Facts const& facts, TypeId type); ///< Tells whether a type is the one it has.
        uint32_t arity = 0;                              ///< The number of parameters; 0 for a value.
        std::size_t generics = 0;                        ///< The number of generics.
        std::string_view signature;                      ///< All of this in words, for the message.
    };

    constexpr auto LanguageBuiltins = std::to_array<LanguageBuiltin>({
        {
            .name = "force",
            .isType = isTypeOfForce,
            .arity = 1,
            .generics = 1,
            .signature = "type (fun (lazy (var 0)) (var 0)), arity 1, generics (()) and no marks",
        },
        {
            .name = "args",
            .isType = isTypeOfArgs,
            .arity = 0,
            .generics = 0,
            .signature = "type (list str), arity 0, no generics and no marks",
        },
    });

    /// @return The built-in of the language that an entry of `uses` stands for, or null if it is another one.
    LanguageBuiltin const* findLanguageBuiltin(UsedFunction const& used)
    {
        auto const* const builtin = std::get_if<BuiltinRef>(&used.target);
        if (!builtin)
            return nullptr;
        auto const rows = std::span { LanguageBuiltins };
        auto const row = std::ranges::find(rows, builtin->name, &LanguageBuiltin::name);
        return row == rows.end() ? nullptr : &*row;
    }

    /// @return Whether the items are in the order of their enumerators, without repetition.
    template <typename Enum>
    bool isInOrder(std::vector<Enum> const& items)
    {
        return std::ranges::adjacent_find(items, std::greater_equal {}) == items.end();
    }

    /// @return The first name that occurs twice; empty names do not count.
    template <typename Item>
    std::optional<std::string_view> repeatedName(std::vector<Item> const& items)
    {
        auto seen = std::set<std::string_view> {};
        for (Item const& item: items)
            if (!item.name.empty() && !seen.insert(item.name).second)
                return item.name;
        return std::nullopt;
    }

    /// @return The name of a type as a message shows it.
    std::string quoted(TypeDecl const& decl)
    {
        auto const module =
            decl.module == BuiltinModule ? std::string_view {} : std::string_view { decl.module };
        return std::format("'{}{}{}'", module, module.empty() ? "" : ".", decl.name);
    }

    /// @return A built-in record as a message shows it, such as `{ bytes: i64 }`.
    std::string describe(BuiltinRecord const& record)
    {
        auto text = std::string { "{" };
        for (auto const& field: record.fields)
            text += std::format(
                "{} {}: {}", text.size() == 1 ? "" : ";", field.name, primitiveInfo(field.type).name);
        return text + " }";
    }

    /// Where a type declaration stands.
    enum class Origin : uint8_t
    {
        ThisFile,
        Uses,
    };

    class DeclarationChecker
    {
      public:
        explicit DeclarationChecker(Facts& facts): _facts { facts }, _tree { facts.tree() } {}

        void check()
        {
            checkSessionNames();
            for (auto const& decl: _tree.typeDecls())
            {
                if (decl.module != _tree.moduleName())
                    report(std::format("type {} has module '{}', expected '{}'",
                                       quoted(decl),
                                       decl.module,
                                       _tree.moduleName()));
                checkTypeDecl(decl, Origin::ThisFile);
            }
            for (auto const& decl: _tree.usedTypes())
            {
                if (decl.module.empty())
                    report(std::format("type {} is listed in uses without a module", quoted(decl)));
                if (decl.closedBy && std::holds_alternative<TopLevelRef>(*decl.closedBy))
                    report(std::format("type {} is closed by a function of this file", quoted(decl)));
                checkTypeDecl(decl, Origin::Uses);
            }
            for (auto const& used: _tree.usedFunctions())
                checkUsedFunction(used);
            checkUsedCommands();
            for (auto const index: std::views::iota(std::size_t { 0 }, _tree.bindings().size()))
                checkBinding(BindingId { static_cast<uint32_t>(index) });
            checkMain();
        }

      private:
        void report(std::string message) { _facts.report(std::nullopt, std::move(message)); }

        /// Checks the name of the tree, and where names of sessions stand.
        void checkSessionNames()
        {
            auto const isSession = _tree.kind() == FileKind::Session;
            auto const& own = _tree.sessionName();
            if (isSession != isSessionName(own) || (!isSession && !own.empty()))
                report(std::format("'{}' is not the name of a session", own));
            if (_tree.kind() == FileKind::Module && isReserved(_tree.moduleName()))
                report(std::format("'{}' cannot be the name of a module", _tree.moduleName()));
            for (auto const& module: _tree.usedModules())
                if (isReserved(module))
                    report(std::format("'{}' cannot be the name of a module", module));
            auto const requireSession = [&](std::string const& module, std::string const& name) {
                if (isReserved(module) && (!isSession || !isSessionName(module) || module == own))
                    report(std::format("'{}.{}' is not of an earlier session", module, name));
            };
            for (auto const& type: _tree.usedTypes())
                requireSession(type.module, type.name);
            for (auto const& used: _tree.usedFunctions())
                if (auto const* const import = std::get_if<ImportRef>(&used.target))
                    requireSession(import->module, import->name);
            if (isSession)
                return;
            for (auto const& used: _tree.usedFunctions())
                if (auto const* const builtin = std::get_if<BuiltinRef>(&used.target);
                    builtin && isPromptBuiltin(builtin->name))
                    report(std::format("'{}' is used outside a session", builtin->name));
            for (auto const& command: _tree.usedCommands())
                if (isPromptCommand(command))
                    report(std::format("the command '{}' is used outside a session", command));
        }

        /// @return Whether a name has the character that only names of sessions and of what they export have.
        [[nodiscard]] static bool isReserved(std::string_view name) { return name.contains(':'); }

        void checkFields(TypeDecl const& decl, std::vector<Field> const& fields)
        {
            if (auto const name = repeatedName(fields))
                report(std::format("type {} has two fields named '{}'", quoted(decl), *name));
            for (auto const& field: fields)
                _facts.checkDeclaredType(field.type, std::format("type {}", quoted(decl)), decl.parameters);
        }

        /// @return Whether a type is declared as the built-in record that has its name.
        [[nodiscard]] bool isDeclaredAs(TypeDecl const& decl, BuiltinRecord const& expected) const
        {
            auto const* const record = std::get_if<RecordDecl>(&decl.definition);
            return record && decl.parameters == 0 && !decl.closedBy
                   && std::ranges::equal(
                       record->fields, expected.fields, [&](Field const& field, BuiltinField const& known) {
                           return field.name == known.name && _facts.primitive(field.type) == known.type;
                       });
        }

        void checkTypeDecl(TypeDecl const& decl, Origin origin)
        {
            if (_tree.findTypeDecl(decl.module, decl.name) != &decl)
                report(std::format("type {} is declared twice", quoted(decl)));
            if (auto const* const known = findBuiltinRecord(decl.module, decl.name);
                known && !isDeclaredAs(decl, *known))
            {
                report(std::format("type {} must be the record {}", quoted(decl), describe(*known)));
                return;
            }
            if (decl.module == BuiltinModule && !std::ranges::contains(OpaqueBuiltins, decl.name)
                && std::holds_alternative<OpaqueDecl>(decl.definition))
                report(std::format("the built-in type {} cannot be opaque", quoted(decl)));
            if (auto const* record = std::get_if<RecordDecl>(&decl.definition))
            {
                if (std::ranges::any_of(record->fields, &std::string::empty, &Field::name))
                    report(std::format("type {} has a field without a name", quoted(decl)));
                checkFields(decl, record->fields);
            }
            else if (auto const* alternatives = std::get_if<UnionDecl>(&decl.definition))
            {
                if (auto const name = repeatedName(alternatives->cases))
                    report(std::format("type {} has two cases named '{}'", quoted(decl), *name));
                for (auto const& alternative: alternatives->cases)
                    checkFields(decl, alternative.fields);
            }
            // A file that never closes values of a type from elsewhere does not use the function, so it need
            // not list it. Where a cleanup names it, that is checked there.
            if (decl.closedBy && (origin == Origin::ThisFile || _tree.findUsedFunction(*decl.closedBy)))
                checkClosing(decl, *decl.closedBy);
            // Later sessions close values of the type too.
            if (origin == Origin::ThisFile && _tree.kind() == FileKind::Session && decl.closedBy)
                if (auto const* const own = std::get_if<TopLevelRef>(&*decl.closedBy);
                    own && _tree.contains(own->binding)
                    && (_tree.binding(own->binding).isPrivate
                        || !_tree.binding(own->binding).outlivesCommand))
                    report(std::format("the closing function of {} is not exported", quoted(decl)));
        }

        void checkClosing(TypeDecl const& decl, Target const& close)
        {
            if (decl.parameters != 0)
            {
                report(std::format("the disposable type {} has type parameters", quoted(decl)));
                return;
            }
            auto const definition = _facts.resolve(close, std::nullopt);
            if (!definition)
                return;
            if (!definition->generics.empty())
            {
                report(std::format("the closing function of {} has generics", quoted(decl)));
                return;
            }
            // Cleanup is no `callDirect`, the only place where a built-in with marks can occur.
            if (!definition->callMarks.empty())
                report(std::format("the closing function of {} has marks", quoted(decl)));
            auto const signature = _facts.signatureOf(definition->type, 1);
            if (definition->arity != 1 || !signature
                || _facts.declarationOf(signature->parameters[0]) != &decl
                || !isClosingResult(signature->result))
                report(std::format("the closing function of {} must take a {} and return unit or "
                                   "(result unit Error)",
                                   quoted(decl),
                                   decl.name));
        }

        /// @return Whether a type is `unit` or `result<unit, Error>`.
        [[nodiscard]] bool isClosingResult(TypeId type) const
        {
            if (auto const* result = _facts.as<ResultType>(type))
                return _facts.primitive(result->ok) == Primitive::Unit
                       && _facts.isBuiltinError(result->error);
            return _facts.primitive(type) == Primitive::Unit;
        }

        void checkGenerics(std::vector<Generic> const& generics, std::string_view name)
        {
            for (auto const index: std::views::iota(std::size_t { 0 }, generics.size()))
                if (!isInOrder(generics[index]))
                    report(std::format("the restrictions of generic {} of {} are not in order", index, name));
        }

        /// @return Whether an entry of `uses` says what the language fixes for this built-in.
        [[nodiscard]] bool hasSignatureOf(UsedFunction const& used, LanguageBuiltin const& known) const
        {
            return known.isType(_facts, used.type) && used.arity == known.arity
                   && used.generics.size() == known.generics
                   && std::ranges::all_of(used.generics, &Generic::empty) && used.marks.empty();
        }

        void checkUsedCommands()
        {
            auto seen = std::unordered_set<std::string_view> {};
            for (auto const& name: _tree.usedCommands())
                if (!seen.insert(name).second)
                    report(std::format("command '{}' is listed twice in uses", name));
        }

        void checkUsedFunction(UsedFunction const& used)
        {
            auto const target = toTarget(used.target);
            auto const name = std::format("'{}'", _facts.describe(target));
            if (_tree.findUsedFunction(target) != &used)
                report(std::format("{} is listed twice in uses", name));
            if (auto const* const known = findLanguageBuiltin(used); known && !hasSignatureOf(used, *known))
            {
                report(std::format("{} must have {}", name, known->signature));
                return;
            }
            _facts.checkDeclaredType(used.type, name, used.generics.size());
            _facts.requireSignature(used.type, used.arity, name, std::nullopt);
            checkGenerics(used.generics, name);
            if (!used.marks.empty() && (used.arity == 0 || !std::holds_alternative<BuiltinRef>(used.target)))
                report(std::format("{} has marks but is not a built-in function", name));
            auto const* const import = std::get_if<ImportRef>(&used.target);
            if (used.isMutable && (used.arity != 0 || !import || !isSessionName(import->module)))
                report(std::format("{} is mutable but not a value of a session", name));
            if (!isInOrder(used.marks))
                report(std::format("the marks of {} are not in order", name));
            for (auto const mark: used.marks)
                if (std::ranges::find(CallMarks, mark) == CallMarks.end())
                    report(std::format("a call of {} cannot have the mark {}", name, toString(mark)));
        }

        void checkBinding(BindingId id)
        {
            auto const& binding = _tree.binding(id);
            auto const name = std::format("'{}'", binding.name);
            _facts.checkDeclaredType(binding.type, name, binding.generics.size());
            checkGenerics(binding.generics, name);
            if (isReserved(binding.name))
                report(std::format("{} cannot be the name of a binding", name));
            if (binding.outlivesCommand && _tree.kind() != FileKind::Session)
                report(std::format("{} outlives its command, which only a session can ask for", name));
            if (auto const* function = std::get_if<Function>(&binding.definition))
                checkFunction(id, binding, *function);
        }

        void checkFunction(BindingId id, Binding const& binding, Function const& function)
        {
            if (function.params.empty())
            {
                report(std::format("function '{}' has no parameters", binding.name));
                return;
            }
            if (binding.isMutable)
                report(std::format("function '{}' is mutable", binding.name));
            if (!function.captures.empty())
                report(std::format("function '{}' has captures", binding.name));
            if (repeatsAClause(function.notChecked))
                report(std::format("function '{}' lists a clause twice in notChecked", binding.name));
            if (function.group)
                checkGroup(id, binding.name, *function.group);

            auto const name = std::format("'{}'", binding.name);
            auto const signature =
                _facts.requireSignature(binding.type, function.params.size(), name, std::nullopt);
            if (!signature)
                return;
            for (auto const index: std::views::iota(std::size_t { 0 }, function.params.size()))
                _facts.expectType(function.params[index].type,
                                  { .type = signature->parameters[index], .arguments = {} },
                                  std::format("parameter {} of {}", index + 1, name),
                                  std::nullopt);
            _facts.expectType(_tree.expr(function.body).type,
                              { .type = signature->result, .arguments = {} },
                              std::format("the body of {}", name),
                              function.body);
        }

        /// @return The group of a binding; empty if it has none, is a value or does not exist.
        [[nodiscard]] std::optional<BindingId> groupOf(BindingId id) const
        {
            auto const* const function =
                _tree.contains(id) ? std::get_if<Function>(&_tree.binding(id).definition) : nullptr;
            return function ? function->group : std::nullopt;
        }

        void checkGroup(BindingId id, std::string_view name, BindingId group)
        {
            auto const number = std::to_underlying(id);
            if (id == group)
            {
                if (groupOf(BindingId { number + 1 }) != group)
                    report(std::format("the group of '{}' has no other function", name));
            }
            else if (number == 0 || groupOf(BindingId { number - 1 }) != group)
            {
                report(std::format(
                    "'{}' does not follow the other functions of group {}", name, std::to_underlying(group)));
            }
        }

        void checkMain()
        {
            auto const& main = _tree.main();
            if (repeatsAClause(main.notChecked))
                report("main lists a clause twice in notChecked");
            for (auto const index: std::views::iota(std::size_t { 0 }, main.statements.size()))
            {
                auto const statement = main.statements[index];
                _facts.expectType(_tree.expr(statement).type,
                                  Primitive::Unit,
                                  std::format("statement {} of main", index + 1),
                                  statement);
            }

            if (_tree.kind() == FileKind::Module && !main.cleanup.empty())
            {
                report("a module cannot have cleanup");
                return;
            }
            if (std::ranges::adjacent_find(main.cleanup, std::greater_equal {}, &BindingCleanup::binding)
                != main.cleanup.end())
                report("the cleanup of main is not in the order of binding");
            for (auto const& [closed, close, when]: main.cleanup)
            {
                auto const definition = _facts.resolve(TopLevelRef { closed }, std::nullopt);
                if (!definition || !_facts.resolve(close, std::nullopt))
                    continue;
                if (definition->arity != 0)
                    report(std::format("main closes the function '{}'", _tree.binding(closed).name));
                else
                    _facts.checkCloses(definition->type, close, std::nullopt);
                if (when)
                    if (auto const flag = _facts.resolve(TopLevelRef { *when }, std::nullopt);
                        flag
                        && (flag->arity != 0 || !_tree.binding(*when).isMutable
                            || _tree.types()[flag->type] != Type { PrimitiveType { Primitive::Bool } }))
                        report(std::format(
                            "main closes '{}' only if '{}' is true, but that is no 'bool' that can change",
                            _tree.binding(closed).name,
                            _tree.binding(*when).name));
                if (auto const* const own = std::get_if<TopLevelRef>(&close);
                    own && _tree.binding(closed).outlivesCommand
                    && !_tree.binding(own->binding).outlivesCommand)
                    report(std::format("'{}' outlives its command, but '{}', which closes it, does not",
                                       _tree.binding(closed).name,
                                       _tree.binding(own->binding).name));
            }
        }

        Facts& _facts;
        Tree const& _tree;
    };
} // namespace

bool repeatsAClause(std::span<ClauseKind const> kinds)
{
    auto ordered = std::vector(kinds.begin(), kinds.end());
    std::ranges::sort(ordered);
    return std::ranges::adjacent_find(ordered) != ordered.end();
}

void checkDeclarations(Facts& facts)
{
    DeclarationChecker { facts }.check();
}

} // namespace endo::typedtree::validation
