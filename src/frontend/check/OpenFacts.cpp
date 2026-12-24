// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <ranges>
#include <set>
#include <span>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <frontend/check/OpenFacts.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/check/Target.hpp>
#include <frontend/check/TypeConditions.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

namespace
{
    using Names = std::set<std::string, std::less<>>;
    using Uses = std::map<std::string, Names, std::less<>>;

    [[nodiscard]] bool waits(std::unordered_map<syntax::NodeId, EndingOf> const& endings, syntax::NodeId node)
    {
        auto const known = endings.find(node);
        return known != endings.end() && known->second.ending == Ending::WaitsForProof;
    }

    [[nodiscard]] bool isLimited(syntax::TypePtr const& type)
    {
        return type && hasCondition(*type);
    }

    [[nodiscard]] bool haveCondition(std::span<syntax::Parameter const> parameters)
    {
        return std::ranges::any_of(parameters, [](auto const& each) { return isLimited(each.type); });
    }

    /// @return Whether the head of a definition has a condition. A `decreases` asks nothing of a caller.
    [[nodiscard]] bool hasOwnConditions(syntax::Binding const& binding)
    {
        return haveCondition(binding.parameters) || isLimited(binding.type)
               || std::ranges::any_of(binding.clauses.conditions, [](syntax::Clause const& clause) {
                      return clause.kind != syntax::ClauseKind::Decreases;
                  });
    }

    /// @return Whether a value can hold a function that this file does not say more about.
    [[nodiscard]] bool canHoldFunction(typedtree::TypeTable const& types, typedtree::TypeId id)
    {
        auto const& type = types[id];
        auto const* const named = std::get_if<typedtree::NamedType>(&type);
        if (std::holds_alternative<typedtree::FunctionType>(type)
            || (named != nullptr && named->module != BuiltinModule))
            return true;
        return std::ranges::any_of(partsOf(type),
                                   [&](typedtree::TypeId part) { return canHoldFunction(types, part); });
    }

    /// @return Whether a function has a condition, in whichever way it is defined.
    [[nodiscard]] bool isConditioned(syntax::Binding const& binding)
    {
        auto const* const lambda = wholeLambdaOf(binding);
        return hasOwnConditions(binding)
               || (lambda != nullptr && (haveCondition(lambda->parameters) || isLimited(lambda->type)));
    }

    /// Looks at the code of one definition.
    class BodyWalk: public RuleWalk
    {
      public:
        BodyWalk(TypedFile const& file, ModuleExports const& imported): _file { file }, _imported { imported }
        {
        }

        Names uses;                 ///< The names of the file in it.
        Names given;                ///< Those that are not only called.
        bool waitsForProof = false; ///< Whether it has a loop or recursion of that kind, or uses one outside.
        /// Whether it has a function with a condition, or gives on one from outside.
        bool hasFunctionWithConditions = false;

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
            hasFunctionWithConditions =
                hasFunctionWithConditions || haveCondition(node.parameters) || isLimited(node.type);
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
                auto const& name = _file.resolved.bindings.at(std::to_underlying(own->binding)).name;
                uses.insert(name);
                if (!isCalled)
                    given.insert(name);
            }
            else if (auto const* const import = std::get_if<ImportRef>(&target))
            {
                auto const* const value = valueOf(*import);
                waitsForProof = waitsForProof || value == nullptr || mayBe(value->waitsForProof);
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

    /// Finds the facts of a file.
    class FactFinder
    {
      public:
        FactFinder(TypedFile const& file, ModuleExports const& imported):
            _file { file }, _imported { imported }
        {
        }

        [[nodiscard]] OpenFactsOfFile run()
        {
            visitAll(_file.resolved.file.statements, {});
            // Who uses something that waits, waits too.
            for (auto open = std::vector<std::string> { _waiting.begin(), _waiting.end() }; !open.empty();)
            {
                auto const name = std::move(open.back());
                open.pop_back();
                for (auto const& user: _users[name])
                    if (_waiting.insert(user).second)
                        open.push_back(user);
            }
            for (auto open = std::vector<std::string> { _conditioned.begin(), _conditioned.end() };
                 !open.empty();)
            {
                auto const name = std::move(open.back());
                open.pop_back();
                for (auto const& giver: _givers[name])
                {
                    _ofOthers.insert(giver);
                    if (_conditioned.insert(giver).second)
                        open.push_back(giver);
                }
            }

            auto const isIn = [](Names const& names, std::string const& name) {
                return names.contains(name) ? Answer::Yes : Answer::No;
            };
            // Without the effects, nobody has looked at what ends.
            auto const hasEndings = _file.effects.has_value();
            auto facts = OpenFactsOfFile {};
            for (auto const& binding: _file.resolved.bindings)
                facts.names.insert_or_assign(binding.name,
                                             OpenFacts { .conditions = isIn(_conditioned, binding.name),
                                                         .isOfOthers = isIn(_ofOthers, binding.name),
                                                         .waitsForProof = hasEndings
                                                                              ? isIn(_waiting, binding.name)
                                                                              : Answer::NotKnown });
            if (hasEndings)
                facts.importWaits = isIn(_waiting, std::string { TopLevel });
            return facts;
        }

      private:
        /// Stands for the code that runs at the import. No name is like it.
        static constexpr auto TopLevel = std::string_view { "(top level)" };

        void visitAll(std::span<syntax::StmtPtr const> statements, std::string const& prefix)
        {
            for (auto const& statement: statements)
            {
                if (auto const* const let = std::get_if<syntax::Let>(&statement->node))
                {
                    for (auto const& binding: let->bindings)
                        syntax::forEachName(*binding.target, [&](syntax::Pattern const& pattern) {
                            add(prefix + std::get<syntax::NamePattern>(pattern.node).name,
                                binding,
                                binding.target->id);
                        });
                    for (auto const& binding: let->bindings)
                        if (binding.parameters.empty() && wholeLambdaOf(binding) == nullptr)
                            addTopLevel(*binding.body);
                }
                else if (auto const* const property = std::get_if<syntax::PropertyDecl>(&statement->node))
                {
                    for (auto const& accessor: property->accessors)
                        add(prefix + property->name.name, accessor.function, accessor.function.target->id);
                }
                else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                {
                    if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                        visitAll(block->statements, prefix + module->name.name + ".");
                }
                else if (!std::holds_alternative<syntax::TypeDecl>(statement->node))
                    addTopLevel(*statement);
            }
        }

        template <typename Node>
        void addTopLevel(Node const& node)
        {
            auto walk = BodyWalk { _file, _imported };
            walk.visit(node);
            addUses(std::string { TopLevel }, walk);
        }

        void addUses(std::string const& name, BodyWalk const& walk)
        {
            if (walk.waitsForProof)
                _waiting.insert(name);
            for (auto const& used: walk.uses)
                _users[used].insert(name);
        }

        void add(std::string const& name, syntax::Binding const& binding, syntax::NodeId definition)
        {
            if (waits(_file.endings.functions, definition))
                _waiting.insert(name);
            if (isConditioned(binding))
                _conditioned.insert(name);

            auto const* const lambda = wholeLambdaOf(binding);
            auto const& code = lambda == nullptr ? *binding.body : *lambda->body;
            auto walk = BodyWalk { _file, _imported };
            walk.visit(code);
            addUses(name, walk);
            auto const type = _file.typeOf.find(code.id);
            if (type != _file.typeOf.end() && !canHoldFunction(_file.types, type->second))
                return;
            if (walk.hasFunctionWithConditions)
            {
                _conditioned.insert(name);
                _ofOthers.insert(name);
            }
            for (auto const& given: walk.given)
                _givers[given].insert(name);
        }

        TypedFile const& _file;
        ModuleExports const& _imported;
        Uses _users;        ///< For each name those whose code has it.
        Uses _givers;       ///< For each name those that can give it out.
        Names _waiting;     ///< The names with something that waits for a proof.
        Names _conditioned; ///< The names with conditions.
        Names _ofOthers;    ///< See OpenFacts::isOfOthers.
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
    auto const factsOf = [&](std::string const& name) {
        auto const known = facts.names.find(name);
        return known == facts.names.end() ? OpenFacts {} : known->second;
    };
    auto const noOrOpen = [](bool isOpen) {
        return isOpen ? Answer::NotKnown : Answer::No;
    };
    auto waiting = facts.importWaits;
    auto isOpen = true;
    if (around != nullptr)
    {
        auto const binding =
            std::ranges::find(file.resolved.bindings, around->target->id, &ResolvedBinding::node);
        waiting =
            binding == file.resolved.bindings.end() ? Answer::NotKnown : factsOf(binding->name).waitsForProof;
        // It can only give out what the code around it has.
        auto walk = BodyWalk { file, imported };
        walk.visit(*around->body);
        isOpen =
            walk.hasFunctionWithConditions || std::ranges::any_of(walk.given, [&](std::string const& each) {
                return mayBe(factsOf(each).conditions);
            });
    }
    auto const* const lambda = wholeLambdaOf(local);
    auto const type = file.typeOf.find((lambda == nullptr ? local.body : lambda->body)->id);
    isOpen = isOpen && (type == file.typeOf.end() || canHoldFunction(file.types, type->second));
    return { .conditions = isConditioned(local) ? Answer::Yes : noOrOpen(isOpen),
             .isOfOthers = noOrOpen(isOpen),
             .waitsForProof = noOrOpen(mayBe(waiting)) };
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
