// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/SourcePosition.hpp>
#include <frontend/check/OpenFacts.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/check/Target.hpp>
#include <frontend/check/TypeConditions.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

namespace
{
    /// The number of a definition in ResolvedFile::bindings. Both halves of a property have that of the
    /// first.
    using Definitions = std::set<std::size_t>;
    using Uses = std::map<std::size_t, Definitions>;

    [[nodiscard]] bool waits(std::unordered_map<syntax::NodeId, EndingOf> const& endings, syntax::NodeId node)
    {
        auto const known = endings.find(node);
        return known != endings.end() && known->second.ending == Ending::WaitsForProof;
    }

    /// @return Whether a value can hold code that runs later: a function, or what a `lazy` or `seq` still
    /// does.
    [[nodiscard]] bool canHoldCode(typedtree::TypeTable const& types, typedtree::TypeId type)
    {
        auto const& known = types[type];
        auto const* const named = std::get_if<typedtree::NamedType>(&known);
        if (std::holds_alternative<typedtree::FunctionType>(known)
            || std::holds_alternative<typedtree::LazyType>(known)
            || std::holds_alternative<typedtree::SeqType>(known)
            || std::holds_alternative<typedtree::TypeVariable>(known)
            || (named != nullptr && named->module != BuiltinModule))
            return true;
        return std::ranges::any_of(partsOf(known),
                                   [&](typedtree::TypeId part) { return canHoldCode(types, part); });
    }

    [[nodiscard]] bool isLimited(syntax::TypePtr const& type)
    {
        return type && hasCondition(*type);
    }

    [[nodiscard]] bool haveCondition(std::span<syntax::Parameter const> parameters)
    {
        return std::ranges::any_of(parameters, [](auto const& each) { return isLimited(each.type); });
    }

    /// @return Whether one of them asks or promises something. A `decreases` asks nothing of a caller.
    [[nodiscard]] bool haveCondition(syntax::Clauses const& clauses)
    {
        return std::ranges::any_of(clauses.conditions, [](syntax::Clause const& clause) {
            return clause.kind != syntax::ClauseKind::Decreases;
        });
    }

    /// @return Whether a `fun` has a condition.
    [[nodiscard]] bool isConditioned(syntax::Lambda const& lambda)
    {
        return haveCondition(lambda.parameters) || isLimited(lambda.type) || haveCondition(lambda.clauses);
    }

    /// @return Whether the head of a definition has a condition.
    [[nodiscard]] bool hasOwnConditions(syntax::Binding const& binding)
    {
        return haveCondition(binding.parameters) || isLimited(binding.type) || haveCondition(binding.clauses);
    }

    /// @return Whether a function has a condition, in whichever way it is defined.
    [[nodiscard]] bool isConditioned(syntax::Binding const& binding)
    {
        auto const* const lambda = wholeLambdaOf(binding);
        return hasOwnConditions(binding) || (lambda != nullptr && isConditioned(*lambda));
    }

    /// Looks at the code of one definition.
    class BodyWalk: public RuleWalk
    {
      public:
        BodyWalk(TypedFile const& file, ModuleExports const& imported): _file { file }, _imported { imported }
        {
        }

        Definitions uses;           ///< The names of the file in it.
        Definitions given;          ///< Those that are not only called.
        bool waitsForProof = false; ///< Whether it has a loop or recursion of that kind, or uses one outside.
        /// Whether it has a function with a condition, or gives on one from outside.
        bool hasFunctionWithConditions = false;
        bool hasFurtherEffects = false; ///< Whether it uses something of another module that has some.
        bool hasUnknownEffects = false; ///< The same if that is not known.

        template <typename Whole, typename Node>
        void found(Whole const& whole, Node const& node)
        {
            if (std::ranges::contains(around(), Surrounding::Condition))
                return;
            look(whole, node);
            if constexpr (std::is_same_v<Whole, syntax::Expr>)
            {
                if (auto const target = _file.resolved.targets.find(whole.id);
                    target != _file.resolved.targets.end())
                    use(target->second, _called.contains(whole.id));
                if (auto const member = _file.members.find(whole.id); member != _file.members.end())
                    use(member->second.function, true);
            }
        }

      private:
        template <typename Whole, typename Node>
        void look(Whole const& /*whole*/, Node const& /*node*/)
        {
        }

        void look(syntax::Stmt const& whole, syntax::While const& /*node*/)
        {
            waitsForProof = waitsForProof || waits(_file.endings.loops, whole.id);
        }

        void look(syntax::Stmt const& /*whole*/, syntax::Let const& node)
        {
            for (auto const& binding: node.bindings)
            {
                waitsForProof = waitsForProof || waits(_file.endings.functions, binding.target->id);
                hasFunctionWithConditions = hasFunctionWithConditions || hasOwnConditions(binding);
            }
        }

        void look(syntax::Expr const& /*whole*/, syntax::Lambda const& node)
        {
            hasFunctionWithConditions = hasFunctionWithConditions || isConditioned(node);
        }

        void look(syntax::Expr const& whole, syntax::Call const& node) { call(whole, *node.callee); }

        void look(syntax::Expr const& whole, syntax::Binary const& node)
        {
            if (node.op == syntax::BinaryOp::Pipe)
                call(whole, *node.right);
        }

        /// Notes a function that gets all its arguments: then nobody else gets the function.
        void call(syntax::Expr const& whole, syntax::Expr const& function)
        {
            auto const type = _file.typeOf.find(whole.id);
            if (type != _file.typeOf.end()
                && !std::holds_alternative<typedtree::FunctionType>(_file.types[type->second]))
                _called.insert(function.id);
        }

        void use(Target const& target, bool isCalled)
        {
            if (auto const* const own = std::get_if<TopLevelRef>(&target))
            {
                uses.insert(std::to_underlying(own->binding));
                if (!isCalled)
                    given.insert(std::to_underlying(own->binding));
            }
            else if (auto const* const import = std::get_if<ImportRef>(&target))
            {
                auto const* const value = valueOf(*import);
                waitsForProof = waitsForProof || value == nullptr || mayBe(value->waitsForProof);
                auto const isKnown = value != nullptr && value->effects;
                hasFurtherEffects =
                    hasFurtherEffects
                    || (isKnown && (!value->undeclared.empty() || value->furtherEffects == Answer::Yes));
                hasUnknownEffects =
                    hasUnknownEffects || !isKnown || value->furtherEffects == Answer::NotKnown;
                hasFunctionWithConditions = hasFunctionWithConditions
                                            || (!isCalled && (value == nullptr || mayBe(value->conditions)));
            }
        }

        [[nodiscard]] ModuleValue const* valueOf(ImportRef const& import) const
        {
            for (auto const& module: _imported | std::views::values)
                if (module->name == import.module)
                    if (auto const value = module->values.find(import.name); value != module->values.end())
                        return &value->second;
            return nullptr;
        }

        TypedFile const& _file;
        ModuleExports const& _imported;
        std::unordered_set<syntax::NodeId> _called;
    };

    /// Looks for the names of effects that do not exist. In a file that the prompt runs all the same, each
    /// can be any effect.
    class UnknownNameSearch
    {
      public:
        UnknownNameSearch(TypedFile const& file, ModuleExports const& imported): _file { file }
        {
            auto left = std::vector<ModuleInterface const*> {};
            for (auto const& module: imported | std::views::values)
                left.push_back(module.get());
            while (!left.empty())
            {
                auto const* const module = left.back();
                left.pop_back();
                if (_modules.emplace(module->name, module).second)
                    for (auto const& each: module->imports)
                        left.push_back(each.get());
            }
        }

        /// @return Whether the file has such a name or uses one of an earlier part, by a type or by something
        /// whose
        ///         effects are not known.
        [[nodiscard]] bool run()
        {
            auto isFound = false;
            auto const visit = [&](this auto const& self, auto const& node) -> void {
                using Node = std::remove_cvref_t<decltype(node)>;
                if constexpr (std::is_same_v<Node, syntax::TypeExpr>)
                    isFound = isFound || hasUnknownName(node);
                if constexpr (std::is_same_v<Node, syntax::Stmt>)
                {
                    if (auto const* const let = std::get_if<syntax::Let>(&node.node))
                        for (auto const& binding: let->bindings)
                            isFound = isFound || hasUnknownUses(binding);
                    if (auto const* const property = std::get_if<syntax::PropertyDecl>(&node.node))
                        for (auto const& accessor: property->accessors)
                            isFound = isFound || hasUnknownUses(accessor.function);
                }
                syntax::forEachChild(node, self);
            };
            for (auto const& statement: _file.resolved.file.statements)
                visit(*statement);
            return isFound
                   || std::ranges::any_of(_file.resolved.targets | std::views::values,
                                          [&](auto const& each) {
                                              auto const* const import = std::get_if<ImportRef>(&each);
                                              return import != nullptr && isOpen(*import);
                                          })
                   || isIn(_file.types);
        }

      private:
        [[nodiscard]] static bool hasUnknownUses(syntax::Binding const& binding)
        {
            return binding.clauses.uses && hasUnknownName(*binding.clauses.uses);
        }

        [[nodiscard]] bool isOpen(ImportRef const& import) const
        {
            auto const module = _modules.find(import.module);
            if (module == _modules.end())
                return true;
            auto const value = module->second->values.find(import.name);
            return value == module->second->values.end() || value->second.furtherEffects == Answer::NotKnown;
        }

        /// @return Whether a type of an earlier part among some types has such a name, also in what it is
        /// made of.
        [[nodiscard]] bool isIn(typedtree::TypeTable const& types)
        {
            return std::ranges::any_of(
                std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(types.size())), [&](uint32_t id) {
                    auto const* const named =
                        std::get_if<typedtree::NamedType>(&types[typedtree::TypeId { id }]);
                    return named != nullptr && _seen.emplace(named->module, named->name).second
                           && isIn(*named);
                });
        }

        [[nodiscard]] bool isIn(typedtree::NamedType const& named)
        {
            // One of this file, whose text was looked at, or of the language.
            if (named.module.empty() || named.module == BuiltinModule)
                return false;
            auto const module = _modules.find(named.module);
            if (module == _modules.end())
                return true;
            auto const type = module->second->types.find(named.name);
            if (type == module->second->types.end() || !type->second.parts)
                return true;
            auto const isWrong = [&](std::optional<Scheme> const& scheme, EffectScheme const& effects) {
                return effects.hasUnknownName || (scheme && isIn(scheme->types));
            };
            auto const isWrongPart = [&](TypePart const& part) {
                return isWrong(part.type, part.effects);
            };
            auto const& definition = type->second.parts->definition;
            if (auto const* const fields = std::get_if<std::vector<TypePart>>(&definition))
                return std::ranges::any_of(*fields, isWrongPart);
            if (auto const* const cases = std::get_if<std::vector<CaseParts>>(&definition))
                return std::ranges::any_of(*cases, [&](CaseParts const& each) {
                    return std::ranges::any_of(each.parts, isWrongPart);
                });
            auto const& conversion = std::get<ConversionParts>(definition);
            return isWrong(conversion.base, conversion.effects);
        }

        TypedFile const& _file;
        std::map<std::string, ModuleInterface const*, std::less<>>
            _modules;                                        ///< Also those behind the imports.
        std::set<std::pair<std::string, std::string>> _seen; ///< The types that were looked at.
    };

    /// Finds the facts of a file.
    class FactFinder
    {
      public:
        FactFinder(TypedFile const& file, ModuleExports const& imported):
            _file { file }, _imported { imported }
        {
            for (auto const index: std::views::iota(std::size_t { 0 }, file.resolved.bindings.size()))
                _keys.emplace(file.resolved.bindings[index].node, index);
            shareHalves(file.resolved.file.statements);
            _hasUnknownName = file.resolved.kind == typedtree::FileKind::Session && file.effects
                              && UnknownNameSearch { file, imported }.run();
        }

        [[nodiscard]] OpenFactsOfFile run()
        {
            visitAll(_file.resolved.file.statements);
            // Who uses something that waits, waits too.
            spread(_waiting, _users, {});
            // What a declaration lacks belongs to its name. Who uses that does more than what is seen there.
            for (auto const& [definition, undeclared]: _undeclared)
                if (!undeclared.empty())
                    for (auto const user: _users[definition])
                        if (user != definition && !_plain.contains(user))
                            _further.insert(user);
            spread(_further, _users, _plain);
            spread(_unknown, _users, _plain);
            for (auto open = std::vector<std::size_t> { _conditioned.begin(), _conditioned.end() };
                 !open.empty();)
            {
                auto const definition = open.back();
                open.pop_back();
                for (auto const giver: _givers[definition])
                {
                    _ofOthers.insert(giver);
                    if (_conditioned.insert(giver).second)
                        open.push_back(giver);
                }
            }

            auto const isIn = [](Definitions const& definitions, std::size_t definition) {
                return definitions.contains(definition) ? Answer::Yes : Answer::No;
            };
            // Without the effects, nobody has looked at what ends either.
            auto const isExamined = _file.effects.has_value();
            auto facts = OpenFactsOfFile {};
            for (auto const& binding: _file.resolved.bindings)
            {
                auto const key = _keys.at(binding.node);
                auto const undeclared = _undeclared.find(key);
                auto const own = OpenFacts {
                    .conditions = isIn(_conditioned, key),
                    .isOfOthers = isIn(_ofOthers, key),
                    .waitsForProof = isExamined ? isIn(_waiting, key) : Answer::NotKnown,
                    .undeclared =
                        undeclared == _undeclared.end() ? typedtree::EffectSet {} : undeclared->second,
                    .furtherEffects = furtherOf(key),
                };
                facts.definitions.insert_or_assign(binding.node, own);
                facts.names.insert_or_assign(binding.name, own);
            }
            if (isExamined)
                facts.importWaits = isIn(_waiting, TopLevel);
            facts.importFurther = furtherOf(TopLevel);
            return facts;
        }

      private:
        /// Stands for the code that runs at the import. No definition has this number.
        static constexpr auto TopLevel = std::numeric_limits<std::size_t>::max();

        [[nodiscard]] Answer furtherOf(std::size_t definition) const
        {
            if (!_file.effects)
                return Answer::NotKnown;
            if (_further.contains(definition))
                return Answer::Yes;
            return _unknown.contains(definition) ? Answer::NotKnown : Answer::No;
        }

        /// Adds all that use something of a set, also through others.
        /// @param without Those that are never added.
        static void spread(Definitions& definitions, Uses& users, Definitions const& without)
        {
            for (auto open = std::vector<std::size_t> { definitions.begin(), definitions.end() };
                 !open.empty();)
            {
                auto const definition = open.back();
                open.pop_back();
                for (auto const user: users[definition])
                    if (!without.contains(user) && definitions.insert(user).second)
                        open.push_back(user);
            }
        }

        /// Gives both halves of each property one number.
        void shareHalves(std::span<syntax::StmtPtr const> statements)
        {
            for (auto const& statement: statements)
            {
                if (auto const* const property = std::get_if<syntax::PropertyDecl>(&statement->node))
                {
                    auto const first = _keys.find(property->accessors.front().function.target->id);
                    if (first == _keys.end())
                        continue;
                    for (auto const& accessor: property->accessors)
                        _keys.insert_or_assign(accessor.function.target->id, first->second);
                }
                else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                {
                    if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                        shareHalves(block->statements);
                }
            }
        }

        void visitAll(std::span<syntax::StmtPtr const> statements)
        {
            for (auto const& statement: statements)
            {
                if (auto const* const let = std::get_if<syntax::Let>(&statement->node))
                {
                    for (auto const& binding: let->bindings)
                        syntax::forEachName(*binding.target, [&](syntax::Pattern const& pattern) {
                            add(pattern.id, binding, binding.target->id);
                            addUndeclared(pattern.id,
                                          [&](ResolvedBinding const& each) { return effectsIn(each); });
                        });
                    for (auto const& binding: let->bindings)
                        if (binding.parameters.empty() && wholeLambdaOf(binding) == nullptr)
                            addTopLevel(*binding.body);
                }
                else if (auto const* const property = std::get_if<syntax::PropertyDecl>(&statement->node))
                {
                    for (auto const& accessor: property->accessors)
                    {
                        auto const& function = accessor.function;
                        add(function.target->id, function, function.target->id);
                        addUndeclared(function.target->id, [&](ResolvedBinding const& half) {
                            return effectsOfHalf(_file, half, function);
                        });
                    }
                }
                else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                {
                    if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                        visitAll(block->statements);
                }
                else if (!std::holds_alternative<syntax::TypeDecl>(statement->node))
                {
                    addTopLevel(*statement);
                }
            }
        }

        template <typename Node>
        void addTopLevel(Node const& node)
        {
            auto walk = BodyWalk { _file, _imported };
            walk.visit(node);
            addUses(TopLevel, walk);
        }

        void addUses(std::size_t definition, BodyWalk const& walk)
        {
            if (walk.waitsForProof)
                _waiting.insert(definition);
            if (walk.hasFurtherEffects && !_plain.contains(definition))
                _further.insert(definition);
            if (walk.hasUnknownEffects && !_plain.contains(definition))
                _unknown.insert(definition);
            for (auto const used: walk.uses)
                _users[keyOf(used)].insert(definition);
        }

        [[nodiscard]] std::size_t keyOf(std::size_t binding) const
        {
            return _keys.at(_file.resolved.bindings.at(binding).node);
        }

        /// @param node The pattern of the name.
        /// @param definition That of the whole definition.
        void add(syntax::NodeId node, syntax::Binding const& binding, syntax::NodeId definition)
        {
            auto const known = _keys.find(node);
            if (known == _keys.end())
                return;
            auto const key = known->second;
            if (waits(_file.endings.functions, definition))
                _waiting.insert(key);
            if (isConditioned(binding))
                _conditioned.insert(key);

            auto const* const lambda = wholeLambdaOf(binding);
            auto const& code = lambda == nullptr ? *binding.body : *lambda->body;
            auto const value = _file.typeOf.find(code.id);
            // What its code has done counts there, and nothing of it runs again when somebody reads the
            // value.
            if (_file.resolved.bindings[key].kind == BindingKind::Value && value != _file.typeOf.end()
                && !canHoldCode(_file.types, value->second))
                _plain.insert(key);
            else if (_hasUnknownName || hasWrongEffects(_file, binding))
                _unknown.insert(key);
            auto walk = BodyWalk { _file, _imported };
            walk.visit(code);
            addUses(key, walk);
            auto const type = _file.typeOf.find(code.id);
            if (type != _file.typeOf.end() && !canHoldFunction(_file.types, type->second))
                return;
            if (walk.hasFunctionWithConditions)
            {
                _conditioned.insert(key);
                _ofOthers.insert(key);
            }
            for (auto const given: walk.given)
                _givers[keyOf(given)].insert(key);
        }

        /// @return The effects that the type of a function has at the arrows of its own parameters.
        [[nodiscard]] typedtree::EffectSet effectsIn(ResolvedBinding const& function) const
        {
            auto const effects = _file.effects->definitions.find(function.node);
            auto const type = _file.typeOf.find(function.node);
            if (effects == _file.effects->definitions.end() || type == _file.typeOf.end())
                return {};
            auto shown = typedtree::EffectSet {};
            auto arrow = std::size_t { 0 };
            auto next = type->second;
            for ([[maybe_unused]] auto const parameter: std::views::iota(uint32_t { 0 }, function.arity))
            {
                auto const* const each = std::get_if<typedtree::FunctionType>(&_file.types[next]);
                if (each == nullptr || arrow >= effects->second.arrows.size())
                    break;
                shown = shown | effects->second.arrows[arrow].own;
                arrow += 1 + countArrows(_file.types, each->parameter);
                next = each->result;
            }
            return shown;
        }

        /// @param node Where a function is defined.
        /// @param shownBy Tells which effects are shown for it.
        template <typename ShownBy>
        void addUndeclared(syntax::NodeId node, ShownBy const& shownBy)
        {
            if (!_file.effects)
                return;
            auto const body = _file.effects->bodies.find(node);
            auto const binding = std::ranges::find(_file.resolved.bindings, node, &ResolvedBinding::node);
            if (body == _file.effects->bodies.end() || binding == _file.resolved.bindings.end())
                return;
            auto const key = _keys.at(node);
            auto const shown = shownBy(*binding);
            auto& known = _undeclared[key];
            known = known | undeclaredIn(body->second, shown);
            if (reachesUndeclared(body->second, shown))
                _further.insert(key);
        }

        TypedFile const& _file;
        ModuleExports const& _imported;
        std::unordered_map<syntax::NodeId, std::size_t> _keys; ///< By ResolvedBinding::node.
        Uses _users;          ///< For each definition those whose code has it.
        Uses _givers;         ///< For each definition those that can give it out.
        Definitions _waiting; ///< Those with something that waits for a proof.
        Definitions _further; ///< Those with ModuleValue::furtherEffects.
        Definitions _unknown; ///< Those where that is not known.
        Definitions _plain;   ///< The values that hold no code.
        /// Whether this is a part of a session with the name of an effect that does not exist, see
        /// UnknownNameSearch. Then nobody follows which of its names can run such code: each that holds code
        /// can.
        bool _hasUnknownName = false;
        Definitions _conditioned;                                ///< Those with conditions.
        Definitions _ofOthers;                                   ///< See OpenFacts::isOfOthers.
        std::map<std::size_t, typedtree::EffectSet> _undeclared; ///< See ModuleValue::undeclared.
    };
} // namespace

OpenFactsOfFile openFactsOf(TypedFile const& file, ModuleExports const& imported)
{
    return FactFinder { file, imported }.run();
}

OpenFacts openFactsOfLocal(TypedFile const& file,
                           ModuleExports const& imported,
                           OpenFactsOfFile const& facts,
                           syntax::Binding const& local,
                           syntax::Binding const* around)
{
    auto const factsOf = [&](syntax::NodeId definition) {
        auto const known = facts.definitions.find(definition);
        return known == facts.definitions.end() ? OpenFacts {} : known->second;
    };
    auto const noOrOpen = [](bool isOpen) {
        return isOpen ? Answer::NotKnown : Answer::No;
    };
    // What the code at the import does is not looked at.
    auto whole = OpenFacts { .waitsForProof = facts.importWaits,
                             .undeclared = {},
                             .furtherEffects = facts.importFurther };
    if (around != nullptr)
        whole = factsOf(around->target->id);
    auto isOpen = true;
    if (around != nullptr)
    {
        // It can only give out what the code around it has.
        auto walk = BodyWalk { file, imported };
        walk.visit(*around->body);
        isOpen = walk.hasFunctionWithConditions || std::ranges::any_of(walk.given, [&](std::size_t each) {
                     return mayBe(factsOf(file.resolved.bindings.at(each).node).conditions);
                 });
    }
    auto const* const lambda = wholeLambdaOf(local);
    auto const type = file.typeOf.find((lambda == nullptr ? local.body : lambda->body)->id);
    isOpen = isOpen && (type == file.typeOf.end() || canHoldFunction(file.types, type->second));
    return { .conditions = isConditioned(local) ? Answer::Yes : noOrOpen(isOpen),
             .isOfOthers = noOrOpen(isOpen),
             .waitsForProof = noOrOpen(mayBe(whole.waitsForProof)),
             .undeclared = {},
             .furtherEffects = noOrOpen(mayBe(whole.furtherEffects) || hasWrongEffects(file, local)) };
}

typedtree::EffectSet undeclaredIn(BodyEffects const& body, typedtree::EffectSet shown)
{
    auto const diverge = typedtree::EffectSet { typedtree::Effect::Diverge };
    auto const missing = body.effects.own - typedtree::withImplied(shown);
    auto const repeats = std::ranges::any_of(body.causes, [](EffectCause const& cause) {
        return cause.effect == typedtree::Effect::Diverge && !cause.through
               && (cause.kind == CauseKind::Loop || cause.kind == CauseKind::Recursion);
    });
    return repeats && !shown.contains(typedtree::Effect::Diverge) ? missing | diverge : missing;
}

bool reachesUndeclared(BodyEffects const& body, typedtree::EffectSet shown)
{
    return !(body.complete - typedtree::withImplied(shown | body.effects.own)).empty();
}

bool hasWrongEffects(TypedFile const& file, syntax::Binding const& definition)
{
    auto const isWrongType = [](syntax::TypePtr const& type) {
        return type && hasUnknownName(*type);
    };
    auto const areWrong = [&](std::vector<syntax::Parameter> const& parameters) {
        return std::ranges::any_of(parameters, isWrongType, &syntax::Parameter::type);
    };
    auto const* const lambda = wholeLambdaOf(definition);
    if ((definition.clauses.uses && hasUnknownName(*definition.clauses.uses)) || isWrongType(definition.type)
        || areWrong(definition.parameters)
        || (lambda != nullptr && (isWrongType(lambda->type) || areWrong(lambda->parameters))))
        return true;
    return file.effects && std::ranges::any_of(file.effects->mismatches, [&](EffectMismatch const& each) {
               return startOf(definition.range) <= startOf(each.range)
                      && endOf(each.range) <= endOf(definition.range);
           });
}

bool canHoldFunction(typedtree::TypeTable const& types, typedtree::TypeId type)
{
    auto const* const named = std::get_if<typedtree::NamedType>(&types[type]);
    if (std::holds_alternative<typedtree::FunctionType>(types[type])
        || (named != nullptr && named->module != BuiltinModule))
        return true;
    return std::ranges::any_of(partsOf(types[type]),
                               [&](typedtree::TypeId part) { return canHoldFunction(types, part); });
}

typedtree::EffectSet effectsOfHalf(TypedFile const& file,
                                   ResolvedBinding const& half,
                                   syntax::Binding const& function)
{
    if (function.clauses.uses)
        return effectsIn(*function.clauses.uses);
    auto const isExported =
        file.resolved.kind == typedtree::FileKind::Module && half.visibility != syntax::Visibility::Private;
    if (isExported || !file.effects)
        return {};
    auto const body = file.effects->bodies.find(half.node);
    return body == file.effects->bodies.end() ? typedtree::EffectSet {} : body->second.effects.own;
}

std::string nameOf(syntax::Parameter const& parameter)
{
    auto const* const name = std::get_if<syntax::NamePattern>(&parameter.pattern->node);
    return name == nullptr ? std::string {} : name->name;
}

std::vector<std::string> parameterNamesOf(syntax::Binding const& binding)
{
    auto const* const lambda = binding.type ? nullptr : wholeLambdaOf(binding);
    return (lambda == nullptr ? binding.parameters : lambda->parameters) | std::views::transform(nameOf)
           | std::ranges::to<std::vector>();
}

} // namespace endo::frontend
