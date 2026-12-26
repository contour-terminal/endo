// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <deque>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/catalogue/ForeignCommands.hpp>
#include <frontend/check/ClauseFinder.hpp>
#include <frontend/check/FileNames.hpp>
#include <frontend/check/LocalNames.hpp>
#include <frontend/check/NameErrors.hpp>
#include <frontend/check/NameLookup.hpp>
#include <frontend/check/NameReporter.hpp>
#include <frontend/check/NameTable.hpp>
#include <frontend/check/PromptOnlyCommands.hpp>
#include <frontend/check/RepeatedNames.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/syntax/LostNames.hpp>
#include <frontend/syntax/TokenCursor.hpp>

namespace endo::frontend
{

namespace
{
    constexpr auto ValueKinds = std::array { NameKind::Value, NameKind::Case, NameKind::Type };
    constexpr auto OpenKinds = std::array { NameKind::Value, NameKind::Case, NameKind::Type };
    constexpr auto CaseKinds = std::array { NameKind::Case };
    constexpr auto TypeKinds = std::array { NameKind::Type };
    /// What a script was called with; a module has none.
    constexpr auto ScriptArguments = std::string_view { "args" };
    constexpr auto ModuleKinds = std::array { NameKind::Module };

    constexpr auto StartsLikeCommand = std::string_view { "commands in files start with '&'" };

    /// What a name is used for.
    enum class Access : uint8_t
    {
        Read,   ///< Its value.
        Assign, ///< It stands on the left of `<-`.
    };

    /// @return The `fun` that an expression is, maybe in parentheses; null for any other.
    [[nodiscard]] syntax::Lambda const* lambdaIn(syntax::Expr const& expr)
    {
        auto const* inner = &expr;
        while (auto const* const paren = std::get_if<syntax::Paren>(&inner->node))
            inner = paren->inner.get();
        return std::get_if<syntax::Lambda>(&inner->node);
    }

    /// @return What a binding defines.
    [[nodiscard]] DefinitionKind kindOf(syntax::Binding const& binding, syntax::LetKind let)
    {
        auto const isFunction =
            !binding.parameters.empty()
            || (let != syntax::LetKind::Mutable
                && (lambdaIn(*binding.body) != nullptr || wholePlaceholderLambda(binding) != nullptr)
                && std::holds_alternative<syntax::NamePattern>(binding.target->node));
        return isFunction ? DefinitionKind::Function : DefinitionKind::Value;
    }

    /// @return The number of parameters of a function.
    [[nodiscard]] uint32_t arityOf(syntax::Binding const& binding)
    {
        if (wholePlaceholderLambda(binding) != nullptr)
            return 1;
        auto const* const lambda = binding.parameters.empty() ? lambdaIn(*binding.body) : nullptr;
        return static_cast<uint32_t>(lambda == nullptr ? binding.parameters.size()
                                                       : lambda->parameters.size());
    }

    /// @return The number of parameters in front of `...rest`; nothing if there is no such parameter.
    [[nodiscard]] std::optional<uint32_t> fixedArgumentsOf(syntax::Binding const& binding)
    {
        auto const rest =
            std::ranges::find(binding.parameters, syntax::ParameterKind::Variadic, &syntax::Parameter::kind);
        if (rest == binding.parameters.end())
            return std::nullopt;
        return static_cast<uint32_t>(rest - binding.parameters.begin());
    }

    /// Finds the names of a file. The statements are visited in order, one after the other; only what is
    /// nested in the syntax tree leads to nested calls.
    class Resolver
    {
      public:
        /// @param result Receives the targets and bindings; its file must be there.
        /// @param catalogue The built-in functions and types.
        /// @param access What the file can do with the properties of the shell.
        /// @param builtins The built-in names.
        /// @param names The names of the file, see addFileNames().
        /// @param errors Receives the errors that can occur several times.
        /// @param diagnostics Receives the others.
        /// @param earlier The names of earlier commands, or null.
        Resolver(ResolvedFile& result,
                 Catalogue const& catalogue,
                 PropertyAccess access,
                 NameTable const& builtins,
                 NameTable& names,
                 NameErrors& errors,
                 Diagnostics& diagnostics,
                 NameTable const* earlier):
            _result { result },
            _lookup { builtins, names, _laterLocals, earlier },
            _errors { errors },
            _diagnostics { diagnostics },
            _reporter { _lookup, _locals, catalogue, access, errors }
        {
        }

        void run()
        {
            if (auto const& uses = _result.file.uses; uses && _result.kind == typedtree::FileKind::Module)
                _diagnostics.error(uses->range,
                                   "a module has no 'uses' line",
                                   "delete it; each function states its own effects");
            addLaterModules(_result.file.statements, _lookup.current());
            _locals.enter();
            visitAll(_result.file.statements);
            _locals.leave();
            _result.mainLocalCount = _localCount;
            findUnused();
            _result.lost.assign_range(_reporter.lostNames());
            if (_result.kind == typedtree::FileKind::Session)
                _result.opened = std::make_shared<NameTable const>(_lookup.openedNames());
        }

      private:
        // {{{ The top level

        /// Where a name of a module is defined.
        struct Definition
        {
            void const* statement; ///< The Let or PropertyDecl.
            uint32_t line;         ///< The line of the name.
        };

        /// Notes the definitions that nothing uses.
        void findUnused()
        {
            auto used = std::unordered_set<std::size_t> {};
            for (auto const& [node, target]: _result.targets)
                if (auto const* const ref = std::get_if<TopLevelRef>(&target))
                    if (auto const index = std::to_underlying(ref->binding);
                        _result.bindings[index].node != node)
                        used.insert(index);
            for (auto const& [index, name]: _topNames)
                if (!used.contains(index))
                    _result.unused.push_back(name);
            for (auto const& name: _unusedLocals | std::views::values)
                _result.unused.push_back(name);
            std::ranges::sort(_result.unused, {}, [](UnusedName const& name) {
                return std::pair { name.range.line, name.range.column };
            });
        }

        /// Notes the names of a definition, which have to be used.
        void noteDefinedNames(syntax::Let const& let, syntax::Binding const& binding)
        {
            syntax::forEachName(*binding.target, [&](syntax::Pattern const& pattern) {
                auto const& name = std::get<syntax::NamePattern>(pattern.node).name;
                auto const target = _result.targets.find(pattern.id);
                if (target == _result.targets.end() || !isOnlyForUse(let, name))
                    return;
                auto defined = UnusedName { .name = name, .range = pattern.range };
                if (auto const* const local = std::get_if<LocalRef>(&target->second))
                    _unusedLocals.try_emplace({ _function, local->local }, std::move(defined));
                else if (auto const* const top = std::get_if<TopLevelRef>(&target->second))
                    _topNames.emplace_back(std::to_underlying(top->binding), std::move(defined));
            });
        }

        /// @return Whether nobody misses a definition if nothing uses it.
        [[nodiscard]] static bool isOnlyForUse(syntax::Let const& let, std::string_view name)
        {
            return let.kind != syntax::LetKind::Use && let.visibility != syntax::Visibility::Exported
                   && !name.starts_with('_');
        }

        /// Notes that a name refers to a local.
        void referLocal(syntax::NodeId node, Target const& local)
        {
            _result.targets.emplace(node, local);
            if (auto const* const ref = std::get_if<LocalRef>(&local))
                _unusedLocals.erase({ _function, ref->local });
        }

        /// Notes the inline modules, since their functions cannot be used above them.
        void addLaterModules(std::span<syntax::StmtPtr const> statements, NameTable& names)
        {
            for (auto const& statement: statements)
                if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                {
                    auto& inner = names.module(module->name.name);
                    _laterModules.insert(&inner);
                    addLaterModules(statementsOf(*module), inner);
                }
        }

        /// @return Whether an expression can only be meant as a command: an unknown name with words behind
        ///         it that are unknown too.
        [[nodiscard]] bool isCommandWithWords(syntax::Expr const& expr) const
        {
            auto const unknownName = [this](syntax::Expr const& each) {
                auto const* const name = std::get_if<syntax::Name>(&each.node);
                return name != nullptr && isUnknown(name->name) ? name : nullptr;
            };
            auto const* const call = std::get_if<syntax::Call>(&expr.node);
            auto const* const name = call == nullptr ? nullptr : unknownName(*call->callee);
            return name != nullptr && findBuiltinCommand(name->name) == nullptr
                   && findForeignCommand(name->name) == nullptr && _reporter.canBeProgram(name->name)
                   && std::ranges::all_of(call->arguments, [&](syntax::ExprPtr const& argument) {
                          return unknownName(*argument) != nullptr;
                      });
        }

        /// Reports a statement that is a command without its `&`, or a chain of such commands. That is known
        /// for certain only here, where nobody uses a value.
        /// @return Whether it did. Then there is nothing else to say about the statement.
        bool reportCommandLine(syntax::Stmt const& statement)
        {
            auto const* const line = std::get_if<syntax::ExprStmt>(&statement.node);
            if (line == nullptr)
                return false;
            // The first part of the chain, and the operator behind it.
            auto const* first = line->expr.get();
            auto chain = std::optional<syntax::BinaryOp> {};
            while (auto const* const binary = std::get_if<syntax::Binary>(&first->node))
            {
                if (binary->op != syntax::BinaryOp::And && binary->op != syntax::BinaryOp::Or)
                    break;
                chain = binary->op;
                first = binary->left.get();
            }
            auto const* const alone = std::get_if<syntax::Name>(&first->node);
            auto const isUnknownAlone = alone != nullptr && isUnknown(alone->name);
            if (isUnknownAlone && !chain && reportBuiltinCommand(first->range, alone->name))
                return true;
            if (!isCommandWithWords(*first) && !(isUnknownAlone && _reporter.canBeProgram(alone->name)))
                return false;
            auto const* const call = std::get_if<syntax::Call>(&first->node);
            auto const* const name = call == nullptr ? alone : std::get_if<syntax::Name>(&call->callee->node);
            if (name == nullptr)
                return false;
            auto const& range = call == nullptr ? first->range : call->callee->range;
            // visit(Call) has more to say, unless a known name is close to this one.
            if (!chain && call != nullptr && _reporter.isLikelyProgram(name->name))
                return false;
            constexpr auto Alone = std::string_view { "to run a program, write & in front of it" };
            constexpr auto WithAnd = std::string_view { "to run programs, write each on a line of its own "
                                                        "with & in front; one that fails ends the rest" };
            constexpr auto WithOr = std::string_view {
                "to run a program, write & in front of it; for '||', handle the error with 'try … with'"
            };
            auto hint = Alone;
            if (chain)
                hint = *chain == syntax::BinaryOp::And ? WithAnd : WithOr;
            _errors.add(range, name->name, std::format("unknown name '{}'", name->name), hint);
            return true;
        }

        /// Reports an unknown name if it is that of a built-in command.
        /// @return Whether it is.
        bool reportBuiltinCommand(SourceRange const& range, std::string_view name)
        {
            // A sourced file has rules of its own.
            if (findBuiltinCommand(name) == nullptr || name == "source")
                return false;
            if (auto const text = promptOnlyText(name))
                _errors.add(range, name, text->message, text->hint);
            else
                _errors.add(range, name, std::string { StartsLikeCommand }, "write & in front of it");
            return true;
        }

        void visitAll(std::span<syntax::StmtPtr const> statements)
        {
            for (auto const& statement: statements)
            {
                forEachDefinedName(*statement,
                                   [&](std::string_view name) { _lookup.current().later().remove(name); });
                if (!reportCommandLine(*statement))
                    std::visit([&](auto const& node) { visitTop(*statement, node); }, statement->node);
                if (_errors.isMuted())
                    _result.misread.push_back(statement->range);
                _errors.unmute();
            }
            // The function takes a value of the type, so it stands behind it.
            for (auto const& statement: statements)
                if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
                    walk(type->closing);
        }

        template <typename Node>
        void visitTop(syntax::Stmt const& statement, Node const& /*node*/)
        {
            walk(statement);
        }

        void visitTop(syntax::Stmt const& /*statement*/, syntax::Let const& let)
        {
            if (syntax::isOfType(let.bindings.front().purpose))
            {
                visitConditionOfType(let.bindings.front());
                return;
            }
            checkNames(let);
            if (let.visibility == syntax::Visibility::Exported && _result.kind == typedtree::FileKind::Module)
                _diagnostics.error(let.bindings.front().target->range,
                                   "a module has no 'let export'",
                                   "only a script or a session file changes the environment; write 'let'");
            for (auto const& binding: let.bindings)
                syntax::forEachName(*binding.target, [&](syntax::Pattern const& pattern) {
                    checkDefinedOnce(std::get<syntax::NamePattern>(pattern.node).name, pattern.range, let);
                });
            auto numbers = std::vector<uint32_t> {};
            auto counts = std::vector<uint32_t> {};
            auto const define = [&](syntax::Binding const& binding) {
                numbers.push_back(static_cast<uint32_t>(_result.bindings.size()));
                bindTop(binding, let);
            };
            auto const isRecursive = let.recursion == syntax::Recursion::Recursive;
            if (isRecursive)
                std::ranges::for_each(let.bindings, define);
            for (auto const& binding: let.bindings)
            {
                auto const open = OpenDefinitions { *this, _lookup.current().later(), let, binding };
                if (kindOf(binding, let.kind) == DefinitionKind::Function)
                {
                    counts.push_back(walkTopFunction(binding));
                }
                else
                {
                    walkRightSide(binding);
                    counts.push_back(0);
                }
            }
            if (!isRecursive)
                std::ranges::for_each(let.bindings, define);
            for (auto const& [number, count]: std::views::zip(numbers, counts))
                if (number < _result.bindings.size() && count > 0)
                    _result.bindings[number].localCount = count;
        }

        void visitTop(syntax::Stmt const& /*statement*/, syntax::PropertyDecl const& property)
        {
            auto const& name = property.name.name;
            checkDefinedOnce(name, property.name.range, property);
            auto entry =
                NameEntry { .kind = NameKind::Value, .visibility = property.visibility, .isProperty = true };
            for (auto const& accessor: property.accessors)
            {
                auto const isGetter = accessor.kind == syntax::AccessorKind::Get;
                auto const count = [&] {
                    auto const open = OpenDefinitions { *this, _lookup.current().later(), name };
                    return walkTopFunction(accessor.function);
                }();
                auto const target = addBinding(property.name.name,
                                               isGetter ? BindingKind::Getter : BindingKind::Setter,
                                               property.visibility,
                                               accessor.function.target->id);
                _result.bindings.back().localCount = count;
                _result.bindings.back().arity = arityOf(accessor.function);
                (isGetter ? entry.target : entry.setter) = target;
                _lookup.current().replaceValue(name, entry);
            }
        }

        void visitTop(syntax::Stmt const& statement, syntax::TypeDecl const& type)
        {
            reportRepeatedParts(type, _diagnostics);
            walkChildren(type.parameters);
            std::visit([&](auto const& definition) { walkChildren(definition); }, type.definition);
            if (type.condition)
                walkCondition("self", *type.condition);
            std::ignore = statement;
        }

        void visitTop(syntax::Stmt const& /*statement*/, syntax::ModuleDecl const& module)
        {
            auto& names = _lookup.current().module(module.name.name);
            _laterModules.erase(&names);
            _lookup.enter(names);
            visitAll(statementsOf(module));
            _lookup.leave();
        }

        void visitTop(syntax::Stmt const& statement, syntax::ImportStmt const& import)
        {
            if (!_lookup.current().path().empty())
                visit(statement, import);
        }

        void visitTop(syntax::Stmt const& /*statement*/, syntax::OpenStmt const& open)
        {
            auto const parts = partsOf(open.module.name);
            auto found = _lookup.find(parts, ModuleKinds);
            if (found.result == LookupResult::Found && _laterModules.contains(found.entry->inside.get())
                && !found.entry->inside->isUnknown())
                found = { .result = LookupResult::Later, .used = parts.size() };
            if (found.result != LookupResult::Found)
            {
                _reporter.report(open.module.range, parts, ModuleKinds, found, {});
                _lookup.openUnknown();
                return;
            }
            if (open.names.empty() || found.entry->inside->isUnknown())
            {
                _lookup.open(*found.entry->inside);
                if (found.other != nullptr)
                    _lookup.open(*found.other->inside);
                return;
            }
            for (auto const& name: open.names)
            {
                auto path = parts;
                path.emplace_back(name.name);
                auto const member = _lookup.find(path, OpenKinds);
                if (member.result == LookupResult::Found)
                {
                    _lookup.open(*member.module, name.name);
                    continue;
                }
                if (_lookup.find(path, ModuleKinds).result == LookupResult::Found)
                    _diagnostics.error(name.range,
                                       std::format("'{}' is a module", joined(path)),
                                       std::format("write open {}", joined(path)));
                else
                    _reporter.report(name.range, path, OpenKinds, member, {});
                _errors.forgive(name.name);
            }
        }

        /// The function for the condition of a type, see liftConditions(). No name refers to it.
        void visitConditionOfType(syntax::Binding const& binding)
        {
            auto const& name = std::get<syntax::NamePattern>(binding.target->node).name;
            std::ignore =
                addBinding(name, BindingKind::Function, syntax::Visibility::Plain, binding.target->id);
            auto const number = _result.bindings.size() - 1;
            _result.bindings[number].arity = arityOf(binding);
            _result.bindings[number].localCount = walkTopFunction(binding);
        }

        /// Reports the names that several definitions in one `let` have. Those of one pattern are reported by
        /// reportRepeatedNames().
        void checkNames(syntax::Let const& let)
        {
            auto others = std::set<std::string_view> {};
            for (auto const& binding: let.bindings)
            {
                auto own = std::vector<std::string_view> {};
                syntax::forEachName(*binding.target, [&](syntax::Pattern const& pattern) {
                    auto const& name = std::get<syntax::NamePattern>(pattern.node).name;
                    if (others.contains(name))
                        _diagnostics.error(pattern.range,
                                           std::format("the name '{}' is given twice", name),
                                           "write another name");
                    own.push_back(name);
                });
                others.insert(own.begin(), own.end());
            }
        }

        /// Reports a second definition of a name in a module. In a script it hides the first one.
        /// @param definition What defines it; the same for all names of one statement.
        void checkDefinedOnce(std::string_view name, SourceRange const& range, auto const& definition)
        {
            auto const& module = _lookup.current().path();
            if (module.empty() && _result.kind != typedtree::FileKind::Module)
                return;
            auto const [first, isNew] = _definitions.try_emplace(
                { &_lookup.current(), name }, Definition { .statement = &definition, .line = range.line });
            if (!isNew && first->second.statement != &definition)
                _diagnostics.error(
                    range,
                    std::format("'{}' is already defined in line {}; a module defines each name once",
                                name,
                                first->second.line),
                    "write another name");
        }

        [[nodiscard]] Target addBinding(std::string_view name,
                                        BindingKind kind,
                                        syntax::Visibility visibility,
                                        syntax::NodeId node)
        {
            auto const& module = _lookup.current().path();
            auto const target = TopLevelRef { static_cast<typedtree::BindingId>(_result.bindings.size()) };
            _result.bindings.push_back(
                { .name = module.empty() ? std::string { name } : std::format("{}.{}", module, name),
                  .kind = kind,
                  .visibility = visibility,
                  .node = node });
            _result.targets.emplace(node, target);
            return target;
        }

        void bindTop(syntax::Binding const& binding, syntax::Let const& let)
        {
            auto const isFunction = kindOf(binding, let.kind) == DefinitionKind::Function;
            bindPattern(*binding.target, [&](std::string_view name, syntax::NodeId node) {
                auto const target = addBinding(
                    name, isFunction ? BindingKind::Function : BindingKind::Value, let.visibility, node);
                _result.bindings.back().arity = isFunction ? arityOf(binding) : 0;
                _result.bindings.back().fixedArguments = fixedArgumentsOf(binding);
                _result.bindings.back().isMutable = let.kind == syntax::LetKind::Mutable;
                _lookup.current().replaceValue(name,
                                               { .kind = NameKind::Value,
                                                 .target = target,
                                                 .visibility = let.visibility,
                                                 .inside = {} });
                return target;
            });
            if (let.visibility == syntax::Visibility::Private
                || (_result.kind == typedtree::FileKind::Script && !isFunction))
                noteDefinedNames(let, binding);
            // What is closed at the end needs a number, also if the program gives it no name.
            if (let.kind != syntax::LetKind::Use
                || !std::holds_alternative<syntax::WildcardPattern>(binding.target->node))
                return;
            std::ignore = addBinding({}, BindingKind::Value, syntax::Visibility::Private, binding.target->id);
            _result.bindings.back().name.clear();
        }

        /// @return The number of its locals.
        [[nodiscard]] uint32_t walkTopFunction(syntax::Binding const& binding)
        {
            auto const outside = std::exchange(_localCount, 0);
            auto const outsideFunction = std::exchange(_function, ++_functionCount);
            walkRightSide(binding);
            _function = outsideFunction;
            return std::exchange(_localCount, outside);
        }

        // }}}
        // {{{ Definitions

        /// While it exists, some names are known to be in their own definition. Further definitions of the
        /// current one in the same place do not count as those of a name that is defined further down.
        class OpenDefinitions
        {
          public:
            /// For a `let`; nothing happens if it is a `let rec`.
            /// @param later What the module or block of the definition defines further down.
            OpenDefinitions(Resolver& resolver,
                            NameCounts& later,
                            syntax::Let const& let,
                            syntax::Binding const& current):
                _resolver { resolver }, _later { later }, _size { resolver._open.size() }
            {
                if (let.recursion == syntax::Recursion::Recursive)
                    return;
                for (auto const& binding: let.bindings)
                    syntax::forEachName(*binding.target, [&](syntax::Pattern const& pattern) {
                        add(std::get<syntax::NamePattern>(pattern.node).name,
                            kindOf(binding, let.kind),
                            &binding == &current);
                    });
            }

            /// For a property.
            OpenDefinitions(Resolver& resolver, NameCounts& later, std::string_view property):
                _resolver { resolver }, _later { later }, _size { resolver._open.size() }
            {
                add(property, DefinitionKind::Property, true);
            }

            ~OpenDefinitions() { _resolver._open.resize(_size); }

            OpenDefinitions(OpenDefinitions const&) = delete;
            OpenDefinitions(OpenDefinitions&&) = delete;
            OpenDefinitions& operator=(OpenDefinitions const&) = delete;
            OpenDefinitions& operator=(OpenDefinitions&&) = delete;

          private:
            void add(std::string_view name, DefinitionKind kind, bool isCurrent)
            {
                auto const* const local = _resolver._locals.find(name);
                _resolver._open.push_back(
                    { .name = name,
                      .kind = kind,
                      .isCurrent = isCurrent,
                      .outside = local == nullptr ? std::nullopt : std::optional { *local } });
                // Behind this definition the name is always found, so nobody asks for them again.
                if (isCurrent)
                    _later.removeAll(name);
            }

            Resolver& _resolver;
            NameCounts& _later;
            std::size_t _size;
        };

        /// Visits all of a definition but the names that it defines.
        void walkRightSide(syntax::Binding const& binding)
        {
            _locals.enter();
            walkParameters(binding.parameters);
            walk(binding.type);
            walkClauses(binding.clauses, binding.parameters);
            walk(binding.body);
            _locals.leave();
        }

        void walkParameters(std::vector<syntax::Parameter> const& parameters)
        {
            for (auto const& parameter: parameters)
            {
                auto const* const name = std::get_if<syntax::NamePattern>(&parameter.pattern->node);
                walkOwnType(name == nullptr ? std::string_view {} : name->name, parameter.type);
                bindLocals(*parameter.pattern);
            }
        }

        /// Visits the type of a parameter. Its conditions can use the name of the parameter in place of
        /// `self`.
        /// @param name The name; empty if it has none.
        void walkOwnType(std::string_view name, syntax::TypePtr const& type)
        {
            auto const outside = std::exchange(_parameter, name);
            walk(type);
            _parameter = outside;
        }

        void walkClauses(syntax::Clauses const& clauses, std::span<syntax::Parameter const> parameters = {})
        {
            for (auto const& clause: clauses.conditions)
                if (clause.self)
                    walkLifted(clause, parameters);
                else if (clause.kind == syntax::ClauseKind::Ensures)
                    walkCondition("result", *clause.condition);
                else
                    walk(clause.condition);
        }

        /// Walks a condition that was written in the type of a parameter or result.
        void walkLifted(syntax::Clause const& clause, std::span<syntax::Parameter const> parameters)
        {
            walkCondition("self", *clause.condition);
            if (clause.kind == syntax::ClauseKind::Ensures)
                return;
            // It stands in front of the parameters behind its own.
            auto const own = std::ranges::find(
                parameters, *clause.self, [](syntax::Parameter const& each) { return each.pattern->id; });
            auto later = std::set<Target> {};
            for (auto const& parameter: std::ranges::subrange { own, parameters.end() } | std::views::drop(1))
                syntax::forEachName(*parameter.pattern, [&](syntax::Pattern const& name) {
                    if (auto const target = _result.targets.find(name.id); target != _result.targets.end())
                        later.insert(target->second);
                });
            reportLater(*clause.condition, later);
        }

        /// Reports the names in a condition that refer to one of some parameters.
        void reportLater(syntax::Expr const& expr, std::set<Target> const& later)
        {
            auto const target = _result.targets.find(expr.id);
            auto const* const name = std::get_if<syntax::Name>(&expr.node);
            if (name != nullptr && target != _result.targets.end() && later.contains(target->second))
                _errors.add(expr.range,
                            name->name,
                            std::format("unknown name '{}'", name->name),
                            "a condition in the type of a parameter sees only those in front of it; write "
                            "'requires'");
            syntax::forEachChild(expr, [&]<typename Node>(Node const& child) {
                if constexpr (std::is_same_v<Node, syntax::Expr>)
                    reportLater(child, later);
            });
        }

        /// @param name The name that only this condition can use.
        void walkCondition(std::string_view name, syntax::Expr const& condition)
        {
            _locals.enter();
            _locals.bind(name, ConditionRef { std::string { name } });
            walk(condition);
            _locals.leave();
        }

        // }}}
        // {{{ Patterns

        /// The names in one pattern, with their targets. A name has one target, also if several alternatives
        /// give it.
        using PatternNames = std::map<std::string_view, Target>;

        void bindLocals(syntax::Pattern const& pattern)
        {
            bindPattern(pattern, [&](std::string_view name, syntax::NodeId /*node*/) {
                auto const target = LocalRef { static_cast<typedtree::LocalId>(_localCount++) };
                _locals.bind(name, target);
                return target;
            });
        }

        /// @param define Defines a name, given its text and the node, and returns its target.
        template <typename Define>
        void bindPattern(syntax::Pattern const& pattern, Define const& define)
        {
            auto names = PatternNames {};
            bindNames(pattern, define, names);
        }

        template <typename Define>
        void bindNames(syntax::Pattern const& pattern, Define const& define, PatternNames& names)
        {
            if (auto const* const name = std::get_if<syntax::NamePattern>(&pattern.node))
            {
                auto found = names.find(name->name);
                if (found == names.end())
                    found = names.emplace(name->name, define(name->name, pattern.id)).first;
                _result.targets.insert_or_assign(pattern.id, found->second);
                return;
            }
            if (auto const* const constructor = std::get_if<syntax::ConstructorPattern>(&pattern.node))
                refer(pattern.id, pattern.range, constructor->name, CaseKinds);
            if (auto const* const choice = std::get_if<syntax::OrPattern>(&pattern.node))
                checkAlternatives(pattern, *choice);
            syntax::forEachChild(pattern, [&](auto const& child) {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
                    bindNames(child, define, names);
                else
                    walk(child);
            });
        }

        void checkAlternatives(syntax::Pattern const& pattern, syntax::OrPattern const& choice)
        {
            auto counts = std::map<std::string_view, std::size_t> {};
            for (auto const& alternative: choice.alternatives)
            {
                auto names = std::set<std::string_view> {};
                syntax::forEachName(*alternative, [&](syntax::Pattern const& name) {
                    names.insert(std::get<syntax::NamePattern>(name.node).name);
                });
                for (auto const name: names)
                    ++counts[name];
            }
            for (auto const& [name, count]: counts)
                if (count != choice.alternatives.size())
                    _diagnostics.error(
                        pattern.range,
                        std::format(
                            "the alternatives of a pattern must give the same names, but not all give '{}'",
                            name),
                        std::format("write _ in place of '{}', or a case of its own", name));
        }

        // }}}
        // {{{ Names

        /// @return Whether a name is neither visible nor explained by something else than a wrong name.
        [[nodiscard]] bool isUnknown(std::string_view name) const
        {
            return _locals.find(name) == nullptr
                   && _lookup.find(std::array { name }, ValueKinds).result == LookupResult::Missing
                   && !std::ranges::contains(_open, name, &OpenDefinition::name);
        }

        /// Notes what the name of a case or type refers to.
        void refer(syntax::NodeId node,
                   SourceRange range,
                   std::string_view name,
                   std::span<NameKind const> kinds)
        {
            auto const parts = partsOf(name);
            auto const found = _lookup.find(parts, kinds);
            if (found.result == LookupResult::Found)
                _result.targets.emplace(node, *found.entry->target);
            else
                _reporter.report(range, parts, kinds, found, _open);
        }

        /// Reports the name of another definition in the same `let` without `rec`. It does not matter what
        /// else has that name.
        /// @return Whether it is one.
        [[nodiscard]] bool reportPartner(SourceRange const& range, std::string_view name)
        {
            auto const* const local = _locals.find(name);
            auto const innermostFirst = _open | std::views::reverse;
            auto const partner = std::ranges::find_if(innermostFirst, [&](OpenDefinition const& definition) {
                auto const isSame = local == nullptr ? !definition.outside : definition.outside == *local;
                return definition.name == name && !definition.isCurrent && isSame;
            });
            if (partner == innermostFirst.end())
                return false;
            _reporter.report(range,
                             std::array { name },
                             ValueKinds,
                             { .result = LookupResult::Later },
                             std::span { _open.begin(), partner.base() });
            return true;
        }

        /// Notes what a name in an expression refers to, `x` or `M.x`, also with fields behind it.
        /// @param nodes The Name, and the Field for each further part.
        void referValue(std::span<syntax::Expr const* const> nodes, Access access)
        {
            auto const& head = *nodes.front();
            auto const parts =
                nodes | std::views::transform([](syntax::Expr const* node) {
                    auto const* const field = std::get_if<syntax::Field>(&node->node);
                    return std::string_view { field == nullptr ? std::get<syntax::Name>(node->node).name
                                                               : field->name };
                })
                | std::ranges::to<std::vector>();
            if (reportPartner(head.range, parts.front()))
                return;
            if (auto const* const local = _locals.find(parts.front()))
            {
                referLocal(head.id, *local);
                return;
            }
            auto const found = _lookup.find(parts, ValueKinds);
            if (found.result == LookupResult::Found)
            {
                auto const& node = *nodes[found.used - 1];
                if (found.entry->target == Target { BuiltinRef { std::string { ScriptArguments } } }
                    && _result.kind == typedtree::FileKind::Module)
                {
                    _errors.add(node.range,
                                ScriptArguments,
                                std::format("only a script has '{}'", ScriptArguments),
                                "pass it as a parameter");
                    return;
                }
                if (!canBeValue(*found.entry))
                {
                    _reporter.reportTypeAsValue(node.range,
                                                std::span { parts }.first(found.used),
                                                *found.entry,
                                                _callee == nodes.back() ? IsCalled::Yes : IsCalled::No);
                    return;
                }
                // An assignment to a field reads the value in front of it.
                auto const isAssigned = access == Access::Assign && found.used == parts.size();
                if (_reporter.reportShellName(
                        node.range, *found.entry, isAssigned ? IsAssigned::Yes : IsAssigned::No))
                    return;
                if (auto const target = targetOf(*found.entry, isAssigned ? Access::Assign : Access::Read))
                {
                    _result.targets.emplace(node.id, *target);
                }
                else if (std::ranges::contains(_open, parts.front(), &OpenDefinition::name))
                {
                    _errors.add(node.range,
                                parts.front(),
                                std::format("'{}' is {} in its own definition",
                                            parts.front(),
                                            isAssigned ? "assigned" : "used"));
                }
                else
                {
                    _errors.add(node.range,
                                parts.front(),
                                std::format("the property '{}' has no '{}'",
                                            found.entry->path,
                                            isAssigned ? "set" : "get"));
                }
            }
            else
            {
                _reporter.report(nodes[found.used - 1]->range, parts, ValueKinds, found, _open);
            }
        }

        /// @return Whether a name in an expression can have this meaning.
        [[nodiscard]] static bool canBeValue(NameEntry const& entry) noexcept
        {
            return entry.kind != NameKind::Type || isCallable(entry.form);
        }

        /// @return What a value refers to; nothing if it is a property that lacks that function.
        [[nodiscard]] std::optional<Target> targetOf(NameEntry const& entry, Access access) const
        {
            if (access == Access::Read)
                return entry.target;
            if (entry.setter)
                return entry.setter;
            return entry.isProperty ? std::nullopt : entry.target;
        }

        // }}}
        // {{{ Types

        void visit(syntax::TypeExpr const& type, syntax::NamedType const& named)
        {
            refer(type.id, type.range, named.name, TypeKinds);
            auto const found = _lookup.find(partsOf(named.name), TypeKinds);
            auto const* const entry = found.result == LookupResult::Found ? found.entry : nullptr;
            for (auto const index: std::views::iota(std::size_t { 0 }, named.arguments.size()))
            {
                auto const& argument = named.arguments[index];
                auto const* const name = std::get_if<syntax::NamedType>(&argument->node);
                if (name != nullptr && name->arguments.empty() && isValueArgument(entry, index, name->name))
                    referValueArgument(*argument, name->name);
                else
                    walk(argument);
            }
        }

        /// The parser reads the `n` of `Vec<i64, n>` as the name of a type.
        /// @param type The type in front of the arguments; null if it is not known.
        /// @param index The position of the argument.
        /// @param name What stands there.
        /// @return Whether the name is that of a value.
        [[nodiscard]] bool isValueArgument(NameEntry const* type,
                                           std::size_t index,
                                           std::string_view name) const
        {
            if (type != nullptr)
                return index < type->parameters.size() && type->parameters[index] == ParameterKind::Value;
            auto const parts = partsOf(name);
            return _lookup.find(parts, TypeKinds).result != LookupResult::Found
                   && (_locals.find(parts.front()) != nullptr
                       || _lookup.find(parts, ValueKinds).result == LookupResult::Found);
        }

        /// Notes what the name of a value refers to that is an argument of a type.
        void referValueArgument(syntax::TypeExpr const& argument, std::string_view name)
        {
            auto const parts = partsOf(name);
            if (reportPartner(argument.range, parts.front()))
                return;
            if (auto const* const local = _locals.find(parts.front()))
            {
                referLocal(argument.id, *local);
                return;
            }
            auto const found = _lookup.find(parts, ValueKinds);
            if (found.result == LookupResult::Found && !canBeValue(*found.entry))
            {
                _reporter.reportTypeAsValue(argument.range, parts, *found.entry, IsCalled::No);
                return;
            }
            if (found.result == LookupResult::Found
                && _reporter.reportShellName(argument.range, *found.entry, IsAssigned::No))
                return;
            auto const target =
                found.result == LookupResult::Found ? targetOf(*found.entry, Access::Read) : std::nullopt;
            if (target)
                _result.targets.emplace(argument.id, *target);
            else
                _reporter.report(argument.range, parts, ValueKinds, found, _open);
        }

        void visit(syntax::TypeExpr const& /*type*/, syntax::FunctionType const& function)
        {
            _locals.enter();
            for (auto const& parameter: function.parameters)
            {
                walkOwnType(parameter.name, parameter.type);
                if (!parameter.name.empty())
                    _locals.bind(parameter.name, ConditionRef { parameter.name });
            }
            walk(function.result);
            _locals.leave();
        }

        void visit(syntax::TypeExpr const& /*type*/, syntax::ConditionedType const& type)
        {
            walk(type.base);
            auto const parameter = std::exchange(_parameter, {});
            _locals.enter();
            if (!parameter.empty())
                _locals.bind(parameter, ConditionRef { std::string { parameter } });
            walkCondition("self", *type.condition);
            _locals.leave();
            _parameter = parameter;
        }

        // }}}
        // {{{ Expressions

        void visit(syntax::Expr const& expr, syntax::Name const& name)
        {
            // Only liftConditions() writes such a name, behind the function.
            if (typedtree::isConditionName(name.name))
            {
                auto const& bindings = _result.bindings;
                // In an inline module, its own name stands in front.
                auto const found = std::ranges::find_last_if(bindings, [&](ResolvedBinding const& each) {
                    return each.name == name.name || each.name.ends_with("." + name.name);
                });
                if (!found.empty())
                    _result.targets.emplace(expr.id,
                                            TopLevelRef { typedtree::BindingId { static_cast<uint32_t>(
                                                std::ranges::distance(bindings.begin(), found.begin())) } });
                return;
            }
            referValue(std::array { &expr }, Access::Read);
        }

        /// No definition can hide it.
        void visit(syntax::Expr const& expr, syntax::BuiltinName const& name)
        {
            _result.targets.emplace(expr.id, BuiltinRef { name.name });
        }

        void visit(syntax::Expr const& /*expr*/, syntax::ValueFulfils const& node)
        {
            walk(node.value);
            for (auto const& value: node.values)
                walk(value);
        }

        void visit(syntax::Expr const& expr, syntax::Field const& /*field*/)
        {
            walkField(expr, Access::Read);
        }

        /// Visits `x.a.b`. Only the parts up to the first `?.` can be those of a name.
        void walkField(syntax::Expr const& expr, Access access)
        {
            auto nodes = std::vector<syntax::Expr const*> { &expr };
            while (auto const* const field = std::get_if<syntax::Field>(&nodes.back()->node))
                nodes.push_back(field->base.get());
            std::ranges::reverse(nodes);
            if (!std::holds_alternative<syntax::Name>(nodes.front()->node))
            {
                walk(*nodes.front());
                return;
            }
            auto const isOptional = [](syntax::Expr const* node) {
                auto const* const field = std::get_if<syntax::Field>(&node->node);
                return field != nullptr && field->access == syntax::FieldAccess::Optional;
            };
            auto const end = std::ranges::find_if(nodes, isOptional);
            referValue({ nodes.begin(), end }, end == nodes.end() ? access : Access::Read);
        }

        void visit(syntax::Expr const& /*expr*/, syntax::Call const& call)
        {
            if (auto const* const name = std::get_if<syntax::Name>(&call.callee->node);
                name != nullptr && isUnknown(name->name))
            {
                if (_reporter.reportModuleWord(call))
                    return;
                if (auto const* const foreign = findForeignCommand(name->name);
                    foreign != nullptr && call.maybeCommand && _reporter.isLikelyProgram(name->name))
                {
                    auto const* const argument =
                        call.arguments.empty() ? nullptr
                                               : std::get_if<syntax::Name>(&call.arguments.front()->node);
                    _errors.add(call.callee->range,
                                name->name,
                                syntax::filled(ForeignCommandMessage, name->name),
                                syntax::filled(foreign->hintInFile,
                                               argument == nullptr ? std::string_view { "cmd" }
                                                                   : std::string_view { argument->name }));
                    return;
                }
                if (call.maybeCommand && _reporter.isLikelyProgram(name->name))
                {
                    // `git status` has a word that means nothing in a file; `failwith "a"` does not.
                    auto const isUnknownWord = [this](syntax::ExprPtr const& argument) {
                        return isUnknownOption(*argument);
                    };
                    if (reportBuiltinCommand(call.callee->range, name->name))
                        return;
                    if (findBuiltinCommand(name->name) != nullptr
                        || std::ranges::any_of(call.arguments, isUnknownWord))
                    {
                        _errors.add(call.callee->range,
                                    name->name,
                                    std::string { StartsLikeCommand },
                                    "write & in front of it");
                        return;
                    }
                    _errors.add(call.callee->range,
                                name->name,
                                std::format("unknown name '{}'", name->name),
                                "to run a program, write & in front of it");
                    for (auto const& argument: call.arguments)
                        walk(argument);
                    return;
                }
            }
            _callee = call.callee.get();
            walkChildren(call);
        }

        void visit(syntax::Expr const& expr, syntax::Binary const& binary)
        {
            if (auto const program = commandWithOptions(binary))
            {
                if (auto const* const foreign = findForeignCommand(*program))
                {
                    _errors.add(expr.range,
                                *program,
                                syntax::filled(ForeignCommandMessage, *program),
                                syntax::filled(foreign->hintInFile, "cmd"));
                    return;
                }
                _errors.add(expr.range,
                            *program,
                            std::string { StartsLikeCommand },
                            "write & in front of it; to subtract, put spaces on both sides of the '-'");
                return;
            }
            auto const isAssigned = binary.op == syntax::BinaryOp::Assign;
            if (isAssigned && isWithoutEffect(*binary.left))
            {
                _result.withoutEffect.insert(expr.id);
                return;
            }
            if (isAssigned && std::holds_alternative<syntax::Name>(binary.left->node))
                assignName(*binary.left, *binary.right);
            else if (isAssigned && std::holds_alternative<syntax::Field>(binary.left->node))
                walkField(*binary.left, Access::Assign);
            else
                walk(binary.left);
            if (!isAssigned || !isCaseOfProperty(*binary.left, *binary.right))
                walk(binary.right);
        }

        /// @param target What stands in front of a `<-`, such as `Prompt.layout`.
        /// @param value What stands behind it.
        /// @return Whether the value is a case that lacks its type, which is reported.
        [[nodiscard]] bool isCaseOfProperty(syntax::Expr const& target, syntax::Expr const& value)
        {
            auto const* const name = std::get_if<syntax::Name>(&value.node);
            auto const* const field = std::get_if<syntax::Field>(&target.node);
            auto const* const module =
                field == nullptr ? nullptr : std::get_if<syntax::Name>(&field->base->node);
            return name != nullptr && module != nullptr && isUnknown(name->name)
                   && _reporter.reportCase(
                       value.range, std::format("{}.{}", module->name, field->name), name->name);
        }

        /// @param target What stands in front of a `<-`.
        /// @return Whether the assignment does nothing, which is reported.
        [[nodiscard]] bool isWithoutEffect(syntax::Expr const& target)
        {
            auto const* const name = std::get_if<syntax::Name>(&target.node);
            if (name == nullptr || !isUnknown(name->name) || !_reporter.isAgentSetting(name->name))
                return false;
            _diagnostics.warning(
                target.range, std::format("'{}' has no effect", name->name), std::string { NoAgent });
            return true;
        }

        /// Visits the name in front of a `<-`.
        void assignName(syntax::Expr const& expr, syntax::Expr const& value)
        {
            auto const& name = std::get<syntax::Name>(expr.node).name;
            // With the value, the hint can show the whole new line.
            if (isUnknown(name) && _reporter.reportFormerProperty(expr.range, name, &value))
                return;
            referValue(std::array { &expr }, Access::Assign);
        }

        /// @return The program, if something read as a subtraction is a command such as `ls -l -a` or
        ///         `git log -n`.
        [[nodiscard]] std::optional<std::string_view> commandWithOptions(syntax::Binary const& binary)
        {
            auto hasUnknownOption = false;
            auto const* innermost = &binary;
            auto const* current = &binary;
            while (current != nullptr && current->op == syntax::BinaryOp::Subtract
                   && current->spacing == syntax::OperatorSpacing::TouchesRight)
            {
                hasUnknownOption = hasUnknownOption || isUnknownOption(*current->right);
                innermost = current;
                current = std::get_if<syntax::Binary>(&current->left->node);
            }
            if (!hasUnknownOption || innermost->spacing != syntax::OperatorSpacing::TouchesRight)
                return std::nullopt;
            auto const* program = innermost->left.get();
            if (auto const* const call = std::get_if<syntax::Call>(&program->node);
                call && call->maybeCommand)
                program = call->callee.get();
            auto const* const name = std::get_if<syntax::Name>(&program->node);
            if (name == nullptr || _locals.find(name->name) != nullptr)
                return std::nullopt;
            auto const found = _lookup.find(std::array { std::string_view { name->name } }, ValueKinds);
            auto const isBuiltin = found.result == LookupResult::Found && found.entry->target
                                   && std::holds_alternative<BuiltinRef>(*found.entry->target)
                                   && findBuiltinCommand(name->name) != nullptr;
            auto const isProgram =
                isBuiltin || (isUnknown(name->name) && _reporter.isLikelyProgram(name->name));
            return isProgram ? std::optional { std::string_view { name->name } } : std::nullopt;
        }

        /// @return Whether what stands behind a `-` is a name that is not known, maybe behind another `-`.
        [[nodiscard]] bool isUnknownOption(syntax::Expr const& expr) const
        {
            auto const* inner = &expr;
            if (auto const* const unary = std::get_if<syntax::Unary>(&inner->node);
                unary != nullptr && unary->op == syntax::UnaryOp::Negate)
                inner = unary->operand.get();
            if (auto const* const call = std::get_if<syntax::Call>(&inner->node))
                inner = call->callee.get();
            auto const* const name = std::get_if<syntax::Name>(&inner->node);
            return name != nullptr && isUnknown(name->name);
        }

        void visit(syntax::Expr const& /*expr*/, syntax::Lambda const& lambda)
        {
            _locals.enter();
            walkParameters(lambda.parameters);
            walk(lambda.type);
            walkClauses(lambda.clauses, lambda.parameters);
            walk(lambda.body);
            _locals.leave();
        }

        void visit(syntax::Expr const& /*expr*/, syntax::Match const& match)
        {
            walk(match.subject);
            walkArms(match.arms);
        }

        void visit(syntax::Expr const& /*expr*/, syntax::TryWith const& attempt)
        {
            walk(attempt.body);
            walkArms(attempt.arms);
        }

        void walkArms(std::vector<syntax::Arm> const& arms)
        {
            for (auto const& arm: arms)
            {
                _locals.enter();
                bindLocals(*arm.pattern);
                walk(arm.guard);
                walk(arm.body);
                _locals.leave();
            }
        }

        void visit(syntax::Expr const& /*expr*/, syntax::Comprehension const& comprehension)
        {
            _locals.enter();
            for (auto const& generator: comprehension.generators)
            {
                walk(generator.source);
                bindLocals(*generator.pattern);
                walk(generator.guard);
            }
            walk(comprehension.body);
            _locals.leave();
        }

        void visit(syntax::Expr const& /*expr*/, syntax::LetIn const& let)
        {
            _locals.enter();
            _laterLocals.emplace_back();
            walk(let.definition);
            walk(let.body);
            _laterLocals.pop_back();
            _locals.leave();
        }

        void visit(syntax::Expr const& /*expr*/, syntax::Block const& block)
        {
            _locals.enter();
            auto& later = _laterLocals.emplace_back();
            for (auto const& statement: block.statements)
                forEachDefinedName(*statement, [&](std::string_view name) { later.add(name); });
            for (auto const& statement: block.statements)
            {
                forEachDefinedName(*statement, [&](std::string_view name) { later.remove(name); });
                // The last one can be a result.
                if (statement == block.statements.back() || !reportCommandLine(*statement))
                    walk(statement);
            }
            _laterLocals.pop_back();
            _locals.leave();
        }

        // }}}
        // {{{ Statements in blocks

        void visit(syntax::Stmt const& /*statement*/, syntax::Let const& let)
        {
            checkNames(let);
            auto const define = [&](syntax::Binding const& binding) {
                bindLocals(*binding.target);
                noteDefinedNames(let, binding);
            };
            auto const isRecursive = let.recursion == syntax::Recursion::Recursive;
            if (isRecursive)
                std::ranges::for_each(let.bindings, define);
            for (auto const& binding: let.bindings)
            {
                auto const open = OpenDefinitions { *this, _laterLocals.back(), let, binding };
                walkRightSide(binding);
            }
            if (!isRecursive)
                std::ranges::for_each(let.bindings, define);
        }

        void visit(syntax::Stmt const& /*statement*/, syntax::While const& loop)
        {
            walk(loop.condition);
            walkClauses(loop.clauses);
            walk(loop.body);
        }

        void visit(syntax::Stmt const& /*statement*/, syntax::For const& loop)
        {
            walk(loop.source);
            _locals.enter();
            bindLocals(*loop.pattern);
            walkClauses(loop.clauses);
            walk(loop.body);
            _locals.leave();
        }

        // A misplaced statement, or one that could not be read, is one error. What it defines counts as
        // known, everywhere in the file.

        void visit(syntax::Stmt const& /*statement*/, syntax::ErrorStmt const& lost)
        {
            for (auto const& name: lost.names)
                _errors.forgive(name);
            // What stands behind it in the function can be the rest of something that was not read.
            _errors.mute();
        }

        void visit(syntax::Stmt const& statement, syntax::PropertyDecl const& property)
        {
            reportMisplaced(statement, "let … with");
            _errors.forgive(property.name.name);
        }

        void visit(syntax::Stmt const& statement, syntax::TypeDecl const& type)
        {
            reportMisplaced(statement, "type");
            _errors.forgive(type.name.name);
            auto const description = describe(type);
            for (auto const& name: description.cases)
                _errors.forgive(name);
        }

        void visit(syntax::Stmt const& statement, syntax::ModuleDecl const& module)
        {
            reportMisplaced(statement, "module");
            _errors.forgive(module.name.name);
        }

        void visit(syntax::Stmt const& statement, syntax::ImportStmt const& import)
        {
            reportMisplaced(statement, "import");
            _errors.forgive(partsOf(import.module.name).front());
        }

        void visit(syntax::Stmt const& statement, syntax::OpenStmt const& open)
        {
            reportMisplaced(statement, "open");
            auto const found = _lookup.find(partsOf(open.module.name), ModuleKinds);
            if (found.result != LookupResult::Found || found.entry->inside->isUnknown())
            {
                _lookup.openUnknown();
                return;
            }
            if (!_forgivenModules.insert(found.entry->inside.get()).second)
                return;
            for (auto const* const module: { found.entry, found.other })
                if (module != nullptr)
                    for (auto const& name: module->inside->all() | std::views::keys)
                        _errors.forgive(name);
        }

        void reportMisplaced(syntax::Stmt const& statement, std::string_view word)
        {
            _diagnostics.error(statement.range,
                               std::format("'{}' cannot be used here", word),
                               "move it to the top level of the file");
        }

        // }}}
        // {{{ Walking the tree

        template <typename Node>
            requires requires(Node const& node) { node.id; }
        void walk(Node const& node)
        {
            std::visit([&](auto const& part) { visit(node, part); }, node.node);
        }

        template <typename Node>
        void walk(std::unique_ptr<Node> const& node)
        {
            if (node)
                walk(*node);
        }

        /// For all nodes without a rule of their own.
        template <typename Node, typename Part>
        void visit(Node const& /*node*/, Part const& part)
        {
            walkChildren(part);
        }

        template <typename Part>
        void walkChildren(Part const& part)
        {
            syntax::forEachChild(part, [&](auto const& child) { walk(child); });
        }

        template <typename Part>
        void walkChildren(std::vector<Part> const& parts)
        {
            for (auto const& part: parts)
                walkChildren(part);
        }

        // }}}

        ResolvedFile& _result;
        /// What the blocks around the current place define further down, the innermost last. The first one
        /// belongs to no block. A deque, since a reference to one stays valid while others come and go behind
        /// it.
        std::deque<NameCounts> _laterLocals = std::deque<NameCounts>(1);
        NameLookup _lookup;
        NameErrors& _errors;
        Diagnostics& _diagnostics;
        LocalNames _locals;
        std::vector<OpenDefinition> _open; ///< The definitions around the current place, without `let rec`.
        std::set<NameTable const*> _forgivenModules; ///< Those with a misplaced `open`.
        std::set<NameTable const*> _laterModules;    ///< The inline modules further down.
        /// The first definition of each name of a module.
        std::map<std::pair<NameTable const*, std::string_view>, Definition> _definitions;
        std::string_view _parameter; ///< The parameter whose type is visited; empty if there is none.
        uint32_t _localCount = 0;    ///< The locals so far, in the current function or in `main`.
        uint32_t _function = 0;      ///< The function at the top level that it is in; 0 for `main`.
        uint32_t _functionCount = 0; ///< The functions at the top level so far.
        /// What a `let` in a block defines and nothing has used yet, by function and local.
        std::map<std::pair<uint32_t, typedtree::LocalId>, UnusedName> _unusedLocals;
        /// The definitions at the top level that have to be used, by their index in ResolvedFile::bindings.
        std::vector<std::pair<std::size_t, UnusedName>> _topNames;
        syntax::Expr const* _callee = nullptr; ///< What the last visited call calls.
        NameReporter _reporter;
    };

    /// @return The types of other files whose condition depends on values.
    [[nodiscard]] ValueTypes valueTypesOf(ModuleExports const& imported)
    {
        auto types = ValueTypes {};
        for (auto const& module: imported | std::views::values)
            for (auto const& [name, type]: module->types)
                if (std::ranges::contains(type.parameters, ParameterKind::Value)
                    && module->values.contains(typedtree::conditionName(name)))
                    types.emplace(name.substr(name.rfind('.') + 1), type.parameters);
        return types;
    }

    /// @return What the parameters of a type stand for; empty if there is none of that name.
    [[nodiscard]] std::vector<ParameterKind> parametersIn(NameTable const& names, std::string_view name)
    {
        auto const* table = &names;
        auto rest = name;
        for (auto dot = rest.find('.'); dot != std::string_view::npos; dot = rest.find('.'))
        {
            auto const module =
                table->find(rest.substr(0, dot), std::array { NameKind::Module }, Audience::Public);
            if (module.entry == nullptr || module.entry->inside == nullptr)
                return {};
            table = module.entry->inside.get();
            rest = rest.substr(dot + 1);
        }
        auto const type = table->find(rest, std::array { NameKind::Type }, Audience::Public);
        return type.entry == nullptr ? std::vector<ParameterKind> {} : type.entry->parameters;
    }

    /// @return The modules that a file imports, by their names in the whole program.
    [[nodiscard]] std::vector<std::string> importsOf(syntax::File const& file, ModuleExports const& imported)
    {
        auto names = std::vector<std::string> {};
        auto seen = std::set<std::string_view> {};
        for (auto const& statement: file.statements)
            if (auto const* const import = std::get_if<syntax::ImportStmt>(&statement->node))
                if (auto const found = imported.find(import->module.name);
                    found != imported.end() && seen.insert(found->second->name).second)
                    names.push_back(found->second->name);
        return names;
    }
} // namespace

ResolvedFile resolve(syntax::File file,
                     typedtree::FileKind kind,
                     Catalogue const& catalogue,
                     ModuleExports const& imported,
                     Diagnostics& diagnostics,
                     PropertyAccess access,
                     NameTable const* earlier)
{
    liftConditions(file, kind, valueTypesOf(imported), [&](std::string_view name) {
        return earlier == nullptr ? std::vector<ParameterKind> {} : parametersIn(*earlier, name);
    });
    auto imports = importsOf(file, imported);
    auto result = ResolvedFile { .file = std::move(file),
                                 .kind = kind,
                                 .sources = {},
                                 .targets = {},
                                 .withoutEffect = {},
                                 .imports = std::move(imports),
                                 .bindings = {} };
    auto others = Diagnostics { {} };
    reportRepeatedNames(result.file.statements, others);

    auto const builtins = namesOf(catalogue);
    auto names = NameTable {};
    addFileNames(result.file.statements, imported, names, others);
    auto errors = NameErrors {};
    auto const ownAccess = kind == typedtree::FileKind::Session ? access : PropertyAccess::None;
    Resolver { result, catalogue, ownAccess, builtins, names, errors, others, earlier }.run();
    errors.report(others, diagnostics);
    return result;
}

namespace
{
    /// @return What a definition is for other files, if there is no other half of it.
    [[nodiscard]] ValueKind kindOf(BindingKind kind)
    {
        // In the order of BindingKind.
        constexpr auto Kinds = std::to_array<ValueKind>(
            { ValueKind::Value, ValueKind::Value, ValueKind::ReadOnly, ValueKind::WriteOnly });
        return std::span { Kinds }[static_cast<std::size_t>(kind)];
    }

    /// @param binding A definition.
    /// @return What the function runs, without its words; empty if it is no such function.
    [[nodiscard]] std::string commandOf(syntax::Binding const& binding)
    {
        auto const* const command = std::get_if<syntax::CommandExpr>(&binding.body->node);
        if (binding.parameters.size() != 1
            || binding.parameters.front().kind != syntax::ParameterKind::Variadic || command == nullptr
            || !command->env.empty() || command->stages.size() != 1)
            return {};
        auto const* const stage = std::get_if<syntax::ProgramStage>(&command->stages.front());
        auto const* const rest = std::get_if<syntax::NamePattern>(&binding.parameters.front().pattern->node);
        if (stage == nullptr || rest == nullptr || !stage->redirects.empty() || stage->arguments.empty())
            return {};
        auto const& last = stage->arguments.back();
        auto const* const words =
            last.kind == syntax::ArgumentKind::Splat ? std::get_if<syntax::Name>(&last.value->node) : nullptr;
        if (words == nullptr || words->name != rest->name)
            return {};

        auto text = std::string { "&" };
        auto const add = [&](syntax::CommandArgument const& word) {
            auto const isPlain =
                word.parts.size() == 1 && word.parts.front().kind == syntax::WordPartKind::Text;
            if (isPlain)
                text += " " + word.parts.front().text;
            return isPlain;
        };
        auto const fixed = std::span { stage->arguments }.first(stage->arguments.size() - 1);
        return add(stage->program) && std::ranges::all_of(fixed, add) ? text : std::string {};
    }
} // namespace

std::vector<std::optional<std::string>> interfaceNamesOf(ResolvedFile const& file)
{
    auto names = std::vector<std::optional<std::string>> {};
    // The halves of a property are counted for themselves, as they have different names in the tree.
    auto counts = std::map<std::pair<std::string_view, bool>, uint32_t> {};
    for (auto const& binding: file.bindings)
    {
        if (file.kind != typedtree::FileKind::Session)
        {
            names.emplace_back(binding.name);
            continue;
        }
        if (binding.visibility == syntax::Visibility::Private || binding.name.empty())
        {
            names.emplace_back();
            continue;
        }
        auto const count = ++counts[{ binding.name, binding.kind == BindingKind::Setter }];
        names.emplace_back(count == 1 ? binding.name
                                      : std::format("{}{}{}", binding.name, SessionMark, count));
    }
    return names;
}

ModuleInterface interfaceOf(ResolvedFile const& file, std::string name)
{
    auto interface = ModuleInterface {
        .name = std::move(name), .values = {}, .types = {}, .lostNames = {}, .imports = {}
    };
    auto commands = std::unordered_map<syntax::NodeId, std::string> {};
    for (auto const& statement: file.file.statements)
        if (auto const* const let = std::get_if<syntax::Let>(&statement->node))
            for (auto const& binding: let->bindings)
                commands.emplace(binding.target->id, commandOf(binding));
    auto const commandAt = [&](syntax::NodeId node) {
        auto const found = commands.find(node);
        return found == commands.end() ? std::string {} : found->second;
    };
    for (auto const& [binding, valueName]: std::views::zip(file.bindings, interfaceNamesOf(file)))
    {
        if (!valueName)
            continue;
        // Each name is there once, so a second binding is the other half of a property.
        // After an error in a module, it can be another definition, and then the last one counts.
        auto const isHalf = binding.kind == BindingKind::Getter || binding.kind == BindingKind::Setter;
        auto const isNew = !isHalf || !interface.values.contains(*valueName);
        interface.values.insert_or_assign(
            *valueName,
            ModuleValue { .visibility = binding.visibility,
                          .kind = isNew ? kindOf(binding.kind) : ValueKind::ReadWrite,
                          .arity = binding.arity,
                          .fixedArguments = binding.fixedArguments,
                          .isMutable = binding.isMutable && file.kind == typedtree::FileKind::Session,
                          .type = {},
                          .command = commandAt(binding.node) });
    }
    addTypesTo(file.file.statements, interface);
    return interface;
}

} // namespace endo::frontend
