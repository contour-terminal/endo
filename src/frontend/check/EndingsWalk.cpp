// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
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

#include <frontend/check/CallArguments.hpp>
#include <frontend/check/ClauseFinder.hpp>
#include <frontend/check/EndingsWalk.hpp>
#include <frontend/check/HeldTypes.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::TypeId;

    /// @return An expression without the parentheses around it.
    [[nodiscard]] syntax::Expr const& inside(syntax::Expr const& expr)
    {
        auto const* inner = &expr;
        while (auto const* const paren = std::get_if<syntax::Paren>(&inner->node))
            inner = paren->inner.get();
        return *inner;
    }

    /// Goes through a file and finds what repeats. Whatever it does not know is of unknown size.
    class EndingsWalk
    {
      public:
        EndingsWalk(TypedFile const& file, Catalogue const& catalogue, ModuleExports const& imported):
            _file { file },
            _catalogue { catalogue },
            _modules { reachableModules(imported) },
            _refs { file,
                    imported,
                    [](typedtree::Type const& type) {
                        return std::holds_alternative<typedtree::RefType>(type);
                    } },
            _top(file.resolved.bindings.size())
        {
        }

        [[nodiscard]] Findings run() &&
        {
            visitTop(_file.resolved.file.statements);
            return std::move(_found);
        }

      private:
        /// What is known about a value.
        struct Value
        {
            Size size;                   ///< Its size.
            std::vector<Value> elements; ///< If it is written as a tuple: its elements.
        };

        /// A list that a pattern `head :: tail` has taken apart.
        struct TakenApart
        {
            Target head; ///< The name for its first element.
            Size size;   ///< The size of the whole list.
        };

        /// What is known about a name.
        struct Known
        {
            std::optional<syntax::NodeId> definition; ///< The pattern that defines it.
            Value value;                              ///< Its value.
            std::optional<std::size_t> function;      ///< The number of a RecursiveFunction.
            std::optional<std::size_t> variable;      ///< The number of a FoundVariable.
            std::optional<uint32_t> fixedArguments;   ///< The parameters in front of a `...rest`, if any.
            std::optional<TakenApart> list;           ///< The list that it is the tail of.
        };

        /// A function whose body is being visited.
        struct OpenFunction
        {
            std::size_t number {}; ///< That of the RecursiveFunction.
            std::size_t seqs {};   ///< How many `seq` were around it.
        };

        /// An argument of a call.
        struct Argument
        {
            syntax::Expr const* expr = nullptr; ///< As written; null if a function gives it.
            Value value;                        ///< Its value, if a function gives it.
        };

        /// What a condition says about a number.
        struct Limit
        {
            std::optional<ParameterId> parameter; ///< The parameter that it is, or
            std::optional<std::size_t> variable;  ///< the variable.
            Bound bound {};                       ///< How it is limited.

            bool operator==(Limit const&) const = default;

            [[nodiscard]] bool isOfParameter() const { return parameter.has_value(); }
        };

        /// Counts something that is around the current part.
        class Inside
        {
          public:
            explicit Inside(std::size_t& count): _count { count } { ++_count; }

            ~Inside() { --_count; }

            Inside(Inside const&) = delete;
            Inside(Inside&&) = delete;
            Inside& operator=(Inside const&) = delete;
            Inside& operator=(Inside&&) = delete;

          private:
            std::size_t& _count;
        };

        // {{{ Types and names

        [[nodiscard]] Target const* targetOf(syntax::NodeId node) const
        {
            auto const found = _file.resolved.targets.find(node);
            return found == _file.resolved.targets.end() ? nullptr : &found->second;
        }

        [[nodiscard]] std::optional<TypeId> typeOf(syntax::NodeId node) const
        {
            auto const found = _file.typeOf.find(node);
            return found == _file.typeOf.end() ? std::nullopt : std::optional { found->second };
        }

        /// @return Whether an expression or pattern has the type `Kind`.
        template <typename Kind>
        [[nodiscard]] bool isOf(syntax::NodeId node) const
        {
            auto const type = typeOf(node);
            return type && std::holds_alternative<Kind>(_file.types[*type]);
        }

        /// @return The type of an expression, if it is one of whole numbers.
        [[nodiscard]] std::optional<typedtree::Primitive> wholeNumberType(syntax::NodeId node) const
        {
            auto const type = typeOf(node);
            auto const* const primitive =
                type ? std::get_if<typedtree::PrimitiveType>(&_file.types[*type]) : nullptr;
            if (primitive == nullptr)
                return std::nullopt;
            auto const numberClass = typedtree::primitiveInfo(primitive->primitive).numberClass;
            auto const isWhole =
                numberClass != typedtree::NumberClass::None && numberClass != typedtree::NumberClass::Float;
            return isWhole ? std::optional { primitive->primitive } : std::nullopt;
        }

        /// @return What is known about a name of this file; null if it is another one.
        [[nodiscard]] Known* knownOf(Target const* target)
        {
            if (target == nullptr)
                return nullptr;
            if (auto const* const top = std::get_if<TopLevelRef>(target))
            {
                auto const index = std::to_underlying(top->binding);
                return index < _top.size() ? &_top[index] : nullptr;
            }
            if (auto const* const local = std::get_if<LocalRef>(target))
                return &_locals[local->local];
            return nullptr;
        }

        [[nodiscard]] Known* knownOf(syntax::Expr const& expr) { return knownOf(targetOf(expr.id)); }

        /// @return The type of a function that is called by its name, if it is known and has no `...rest`.
        [[nodiscard]] std::optional<CalleeType> calleeType(Target const& target)
        {
            if (auto const* const known = knownOf(&target))
            {
                auto const type = known->definition ? typeOf(*known->definition) : std::nullopt;
                if (!type || known->fixedArguments)
                    return std::nullopt;
                auto const generics = _file.generics.find(*known->definition);
                return CalleeType { .types = &_file.types,
                                    .type = *type,
                                    .variables = generics == _file.generics.end()
                                                     ? std::vector<uint32_t> {}
                                                     : generics->second.variables };
            }
            auto const* const scheme = schemeOf(target);
            if (scheme == nullptr)
                return std::nullopt;
            return CalleeType { .types = &scheme->types,
                                .type = scheme->type,
                                .variables = std::views::iota(uint32_t { 0 },
                                                              static_cast<uint32_t>(scheme->variables.size()))
                                             | std::ranges::to<std::vector>() };
        }

        /// @return The value of another module that a target names; null if it is none.
        [[nodiscard]] ModuleValue const* importedValue(Target const& target) const
        {
            auto const* const import = std::get_if<ImportRef>(&target);
            if (import == nullptr)
                return nullptr;
            auto const module = std::ranges::find(_modules, import->module, &ModuleInterface::name);
            if (module == _modules.end())
                return nullptr;
            auto const value = (*module)->values.find(import->name);
            return value == (*module)->values.end() ? nullptr : &value->second;
        }

        /// @return The type of a function from outside of this file; null if it is not known.
        [[nodiscard]] Scheme const* schemeOf(Target const& target) const
        {
            if (auto const* const builtin = std::get_if<BuiltinRef>(&target))
            {
                auto const* const function = _catalogue.findFunction(builtin->name);
                return function == nullptr ? nullptr : &function->type;
            }
            auto const* const value = importedValue(target);
            return value == nullptr || !value->type || value->fixedArguments ? nullptr : &*value->type;
        }

        // }}}
        // {{{ Statements

        /// Visits statements at the top level of the file or of a module in it.
        void visitTop(std::span<syntax::StmtPtr const> statements)
        {
            for (auto const& statement: statements)
            {
                // The names of each function are numbered from 0, so what was known means nothing here.
                _locals = {};
                visit(*statement);
            }
        }

        void visit(syntax::Stmt const& statement)
        {
            std::visit([&](auto const& node) { visitStatement(statement, node); }, statement.node);
        }

        template <typename Node>
        void visitStatement(syntax::Stmt const& /*statement*/, Node const& node)
        {
            visitChildren(node);
        }

        // Nothing of these runs.
        void visitStatement(syntax::Stmt const& /*statement*/, syntax::TypeDecl const& /*node*/) {}

        void visitStatement(syntax::Stmt const& /*statement*/, syntax::ModuleDecl const& node)
        {
            if (auto const* const block = std::get_if<syntax::Block>(&node.body->node))
                visitTop(block->statements);
        }

        void visitStatement(syntax::Stmt const& /*statement*/, syntax::PropertyDecl const& node)
        {
            for (auto const& accessor: node.accessors)
            {
                _locals = {};
                visitDefinition(accessor.function, std::nullopt);
            }
        }

        void visitStatement(syntax::Stmt const& /*statement*/, syntax::Let const& let)
        {
            auto const isRecursive = let.recursion == syntax::Recursion::Recursive;
            auto const first = _found.functions.size();
            if (isRecursive)
                for (auto const& binding: let.bindings)
                    defineRecursive(binding, first);
            for (auto const index: std::views::iota(std::size_t { 0 }, let.bindings.size()))
            {
                auto const& binding = let.bindings[index];
                if (std::holds_alternative<TopLevelRef>(*orNoTarget(targetOf(binding.target->id))))
                    _locals = {};
                auto const value =
                    visitDefinition(binding, isRecursive ? std::optional { first + index } : std::nullopt);
                if (!isRecursive)
                    define(let, binding, value);
            }
        }

        [[nodiscard]] static Target const* orNoTarget(Target const* target)
        {
            static auto const none = Target { ConditionRef {} };
            return target == nullptr ? &none : target;
        }

        /// Makes a function known to its own `let rec`.
        void defineRecursive(syntax::Binding const& binding, std::size_t group)
        {
            auto const number = _found.functions.size();
            auto function = RecursiveFunction { .name = binding.target->id, .group = group };
            for (auto const& parameter: parametersOf(binding))
            {
                auto const* const name = std::get_if<syntax::NamePattern>(&parameter.pattern->node);
                function.parameters.push_back(static_cast<ParameterId>(_found.parameters.size()));
                _found.parameters.push_back({ .name = name == nullptr ? std::string {} : name->name });
            }
            function.fixedArguments = fixedArgumentsOf(binding);
            if (auto* const known = knownOf(targetOf(binding.target->id)))
                *known = { .definition = binding.target->id,
                           .function = number,
                           .fixedArguments = function.fixedArguments };
            _found.functions.push_back(std::move(function));
        }

        /// Makes the names of a `let` known behind it.
        void define(syntax::Let const& let, syntax::Binding const& binding, Value const& value)
        {
            auto const isVariable = let.kind == syntax::LetKind::Mutable;
            bind(*binding.target, isVariable ? Value {} : value);
            auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node);
            auto* const known = name == nullptr ? nullptr : knownOf(targetOf(binding.target->id));
            if (known == nullptr)
                return;
            known->fixedArguments = fixedArgumentsOf(binding);
            auto const isRef = !isVariable && binding.parameters.empty() && makesRef(*binding.body);
            if (!isVariable && !isRef)
                return;
            known->variable = _found.variables.size();
            _found.variables.push_back(
                { .name = name->name + (isRef ? ".value" : ""), .isRef = isRef, .functions = _functions });
        }

        /// @return Whether an expression is `ref …`.
        [[nodiscard]] bool makesRef(syntax::Expr const& expr) const
        {
            auto const* const call = std::get_if<syntax::Call>(&inside(expr).node);
            auto const* const target = call == nullptr ? nullptr : targetOf(inside(*call->callee).id);
            auto const* const builtin = target == nullptr ? nullptr : std::get_if<BuiltinRef>(target);
            return builtin != nullptr && builtin->name == "ref";
        }

        [[nodiscard]] static std::span<syntax::Parameter const> parametersOf(syntax::Binding const& binding)
        {
            auto const* const lambda = wholeLambda(binding);
            return lambda == nullptr ? binding.parameters : std::get<syntax::Lambda>(lambda->node).parameters;
        }

        [[nodiscard]] static std::optional<uint32_t> fixedArgumentsOf(syntax::Binding const& binding)
        {
            auto const parameters = parametersOf(binding);
            auto const rest =
                std::ranges::find(parameters, syntax::ParameterKind::Variadic, &syntax::Parameter::kind);
            return rest == parameters.end()
                       ? std::nullopt
                       : std::optional { static_cast<uint32_t>(rest - parameters.begin()) };
        }

        /// Visits the right side of a definition.
        /// @param number The number of the RecursiveFunction, if it is one.
        /// @return Its value.
        Value visitDefinition(syntax::Binding const& binding, std::optional<std::size_t> number)
        {
            auto const* const lambda = wholeLambda(binding);
            auto const isFunction = lambda != nullptr || !binding.parameters.empty();
            auto const functions = _functions;
            _functions += isFunction ? 1 : 0;
            auto const parameters = parametersOf(binding);
            for (auto const index: std::views::iota(std::size_t { 0 }, parameters.size()))
                bind(*parameters[index].pattern,
                     number ? Value { .size = { .relation = SizeRelation::Same,
                                                .parameter = _found.functions[*number].parameters[index] } }
                            : Value {});
            if (number)
            {
                _found.functions[*number].measure = measureIn(binding.clauses);
                _open.push_back({ .number = *number, .seqs = _seqs });
            }
            visitConditions(binding.clauses);
            auto const* const whole = lambda == nullptr ? nullptr : &std::get<syntax::Lambda>(lambda->node);
            if (whole != nullptr)
                visitConditions(whole->clauses);
            auto value = visit(whole == nullptr ? *binding.body : *whole->body);
            if (number)
                _open.pop_back();
            _functions = functions;
            return isFunction ? Value {} : std::move(value);
        }

        // }}}
        // {{{ Loops

        void visitStatement(syntax::Stmt const& statement, syntax::While const& node)
        {
            auto loop = FoundLoop { .whileNode = statement.id, .range = statement.range };
            loop.measure = measureIn(node.clauses);
            for (auto const& limit: limitsIn(*node.condition, true))
                if (limit.variable)
                    loop.compared.push_back({ .variable = *limit.variable, .bound = limit.bound });
            loop.certain = certainIn(*node.body);
            _loops.push_back(std::move(loop));
            visitConditions(node.clauses);
            visit(*node.condition);
            visit(*node.body);
            closeLoop();
        }

        void visitStatement(syntax::Stmt const& statement, syntax::For const& node)
        {
            auto const source = visit(*node.source);
            bind(*node.pattern, elementOf(*node.source, source));
            auto loop = FoundLoop { .range = statement.range };
            loop.measure = measureIn(node.clauses);
            // Each round has another element.
            if (loop.measure && names(*node.pattern, node.clauses))
                loop.measure->namesChange = true;
            _loops.push_back(std::move(loop));
            visit(*node.body);
            closeLoop();
        }

        void closeLoop()
        {
            _found.loops.push_back(std::move(_loops.back()));
            _loops.pop_back();
        }

        /// Finds the variables from around a loop that every round assigns, unless something ends the loop.
        /// @param body The body, or a part of it. It is not visited.
        /// @return Their numbers.
        [[nodiscard]] std::set<std::size_t> certainIn(syntax::Expr const& body)
        {
            auto const& expr = inside(body);
            auto certain = std::set<std::size_t> {};
            if (auto const* const block = std::get_if<syntax::Block>(&expr.node))
            {
                for (auto const& statement: block->statements)
                {
                    if (auto const* const inner = std::get_if<syntax::ExprStmt>(&statement->node))
                        certain.merge(certainIn(*inner->expr));
                    if (hasContinue(*statement))
                        break;
                }
            }
            else if (auto const* const binary = std::get_if<syntax::Binary>(&expr.node))
            {
                if (binary->op == syntax::BinaryOp::Assign && !hasContinue(expr))
                    if (auto const variable = variableWrittenBy(*binary->left))
                        certain.insert(*variable);
            }
            else if (auto const* const branches = std::get_if<syntax::If>(&expr.node))
            {
                auto const isPlain =
                    std::ranges::none_of(branches->branches, [](syntax::Branch const& branch) {
                        return hasContinue(*branch.condition);
                    });
                if (branches->otherwise && isPlain)
                {
                    certain = certainIn(*branches->otherwise);
                    for (auto const& branch: branches->branches)
                        keepOnly(certain, certainIn(*branch.body));
                }
            }
            else if (auto const* const match = std::get_if<syntax::Match>(&expr.node))
            {
                auto const isPlain = !hasContinue(*match->subject)
                                     && std::ranges::none_of(match->arms, [](syntax::Arm const& arm) {
                                            return arm.guard && hasContinue(*arm.guard);
                                        });
                if (isPlain)
                {
                    certain = certainIn(*match->arms.front().body);
                    for (auto const& arm: match->arms | std::views::drop(1))
                        keepOnly(certain, certainIn(*arm.body));
                }
            }
            return certain;
        }

        /// Removes the variables that are not also in others.
        static void keepOnly(std::set<std::size_t>& variables, std::set<std::size_t> const& others)
        {
            std::erase_if(variables, [&](std::size_t variable) { return !others.contains(variable); });
        }

        /// @return Whether a part of a loop has a `continue` for it, and not for a loop further inside. Only
        /// the
        ///         body of a loop is inside of it: its condition or source belongs to the loop around.
        template <typename Part>
        [[nodiscard]] static bool hasContinue(Part const& part)
        {
            auto found = false;
            auto const look = [&]<typename Node>(this auto const& self, Node const& node) -> void {
                if constexpr (std::is_same_v<Node, syntax::Stmt>)
                {
                    found = found || std::holds_alternative<syntax::Continue>(node.node);
                    if (auto const* const loop = std::get_if<syntax::While>(&node.node))
                        return self(*loop->condition);
                    if (auto const* const loop = std::get_if<syntax::For>(&node.node))
                        return self(*loop->source);
                }
                syntax::forEachChild(node, self);
            };
            look(part);
            return found;
        }

        /// @param target The left side of an assignment.
        /// @return The variable that it changes. A ref can be changed by its name alone.
        [[nodiscard]] std::optional<std::size_t> variableWrittenBy(syntax::Expr const& target)
        {
            auto const& left = inside(target);
            auto const* const named = knownOf(left);
            return named != nullptr && named->variable ? named->variable : variableReadBy(left);
        }

        /// @return The variable whose value an expression is: `x`, or `r.value`.
        [[nodiscard]] std::optional<std::size_t> variableReadBy(syntax::Expr const& expr)
        {
            auto const& value = inside(expr);
            auto const* const content = contentField(value);
            auto const* const known = knownOf(content == nullptr ? value : inside(*content->base));
            auto const isRead = known != nullptr && known->variable
                                && _found.variables[*known->variable].isRef == (content != nullptr);
            return isRead ? known->variable : std::nullopt;
        }

        /// @return An expression as a field, if it is the content of a ref.
        [[nodiscard]] syntax::Field const* contentField(syntax::Expr const& expr) const
        {
            auto const* const field = std::get_if<syntax::Field>(&expr.node);
            return field != nullptr && targetOf(expr.id) == nullptr
                           && isOf<typedtree::RefType>(field->base->id)
                       ? field
                       : nullptr;
        }

        Value assign(syntax::Binary const& node)
        {
            auto const variable = variableWrittenBy(*node.left);
            if (!variable)
                visit(*node.left);
            visit(*node.right);
            if (!variable)
                return {};
            auto const step = stepIn(*node.right, *variable);
            for (auto& loop: _loops)
                loop.changes.push_back({ .variable = *variable, .step = step });
            auto& changed = _found.variables[*variable];
            changed.isAssigned = true;
            changed.isAssignedElsewhere |= changed.functions != _functions;
            return {};
        }

        /// @return How a new value of a variable is made from the old one.
        [[nodiscard]] SizeRelation stepIn(syntax::Expr const& value, std::size_t variable)
        {
            auto const* const binary = std::get_if<syntax::Binary>(&inside(value).node);
            return binary != nullptr && variableReadBy(*binary->left) == variable
                       ? stepOf(binary->op, inside(*binary->right))
                       : SizeRelation::Unknown;
        }

        // }}}
        // {{{ Measures

        /// Visits the conditions that are computed while the program runs.
        void visitConditions(syntax::Clauses const& clauses)
        {
            for (auto const& clause: clauses.conditions)
                if (clause.kind != syntax::ClauseKind::Decreases)
                    visit(*clause.condition);
        }

        [[nodiscard]] std::optional<WrittenMeasure> measureIn(syntax::Clauses const& clauses)
        {
            auto const clause =
                std::ranges::find(clauses.conditions, syntax::ClauseKind::Decreases, &syntax::Clause::kind);
            if (clause == clauses.conditions.end())
                return std::nullopt;
            auto measure = WrittenMeasure { .range = clause->range };
            findNames(*clause->condition, measure);
            return measure;
        }

        /// Collects what a measure names.
        void findNames(syntax::Expr const& expr, WrittenMeasure& measure)
        {
            if (auto const* const target = targetOf(expr.id))
                findName(*target, measure);
            else if (auto const* const field = std::get_if<syntax::Field>(&expr.node))
                // Conditions have no types. Only a ref is read like this, or a field that is called so.
                measure.namesChange |= field->name == "value";
            syntax::forEachChild(expr, [&]<typename Node>(Node const& child) {
                if constexpr (std::is_same_v<Node, syntax::Expr>)
                    findNames(child, measure);
            });
        }

        void findName(Target const& target, WrittenMeasure& measure)
        {
            auto const* const top = std::get_if<TopLevelRef>(&target);
            auto const* const builtin = std::get_if<BuiltinRef>(&target);
            auto const* const import = importedValue(target);
            // A property, and what another file can change, may be different each time.
            measure.namesChange |=
                (top != nullptr
                 && _file.resolved.bindings[std::to_underlying(top->binding)].kind == BindingKind::Getter)
                || (builtin != nullptr && _catalogue.findProperty(builtin->name) != nullptr)
                || (import != nullptr && (import->kind != ValueKind::Value || import->arity == 0));
            auto const* const known = knownOf(&target);
            if (known == nullptr)
                return;
            if (known->variable)
                measure.variables.push_back(*known->variable);
            if (known->value.size.relation != SizeRelation::Unknown)
                measure.parameters.push_back(known->value.size.parameter);
            auto const type = known->definition ? typeOf(*known->definition) : std::nullopt;
            // In a type that is too large to look through, there can be a ref too.
            measure.namesChange |= type && _refs.canHold(*type);
        }

        /// @return Whether the clauses of a loop name something that its pattern defines.
        [[nodiscard]] bool names(syntax::Pattern const& pattern, syntax::Clauses const& clauses) const
        {
            auto defined = std::vector<Target> {};
            auto const collect = [&](this auto const& self, auto const& node) -> void {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::Pattern>)
                    if (std::holds_alternative<syntax::NamePattern>(node.node))
                        if (auto const* const target = targetOf(node.id))
                            defined.push_back(*target);
                syntax::forEachChild(node, self);
            };
            collect(pattern);
            auto const isNamed = [&](this auto const& self, syntax::Expr const& expr) -> bool {
                auto const* const target = targetOf(expr.id);
                auto found = target != nullptr && std::ranges::contains(defined, *target);
                syntax::forEachChild(expr, [&]<typename Node>(Node const& child) {
                    if constexpr (std::is_same_v<Node, syntax::Expr>)
                        found = found || self(child);
                });
                return found;
            };
            return std::ranges::any_of(clauses.conditions, [&](syntax::Clause const& clause) {
                return clause.kind == syntax::ClauseKind::Decreases && isNamed(*clause.condition);
            });
        }

        // }}}
        // {{{ Conditions

        /// Visits something that a condition decides about.
        /// @param limits What the condition says then.
        /// @param body Visits it.
        template <typename Body>
        void visitLimited(std::vector<Limit> const& limits, Body const& body)
        {
            auto const count = _limits.size();
            _limits.insert(_limits.end(), limits.begin(), limits.end());
            body();
            _limits.erase(_limits.begin() + static_cast<std::ptrdiff_t>(count), _limits.end());
        }

        /// Adds limits to others, each once, so that a long `match` stays cheap.
        static void add(std::vector<Limit>& limits, std::vector<Limit> const& more)
        {
            for (auto const& limit: more)
                if (!std::ranges::contains(limits, limit))
                    limits.push_back(limit);
        }

        /// @param condition A condition. It is not visited.
        /// @param holds Whether it is true.
        /// @return What is known then about parameters and variables.
        [[nodiscard]] std::vector<Limit> limitsIn(syntax::Expr const& condition, bool holds)
        {
            auto const& expr = inside(condition);
            if (auto const* const unary = std::get_if<syntax::Unary>(&expr.node);
                unary != nullptr && unary->op == syntax::UnaryOp::Not)
                return limitsIn(*unary->operand, !holds);
            auto const* const binary = std::get_if<syntax::Binary>(&expr.node);
            if (binary == nullptr)
                return mentionedIn(expr);
            if (binary->op == syntax::BinaryOp::And || binary->op == syntax::BinaryOp::Or)
            {
                auto limits = limitsIn(*binary->left, holds);
                auto const right = limitsIn(*binary->right, holds);
                // Both sides are true in `a && b`, and false in `a || b` if that is false.
                if ((binary->op == syntax::BinaryOp::And) != holds)
                    return eitherOf(limits, right);
                add(limits, right);
                return limits;
            }
            if (!isComparison(binary->op))
                return mentionedIn(expr);
            auto limits = std::vector<Limit> {};
            for (auto const* const operand: { binary->left.get(), binary->right.get() })
                limits.append_range(limitsOf(*binary, *operand, holds));
            return limits;
        }

        /// @return What a comparison says about one of its operands.
        [[nodiscard]] std::vector<Limit> limitsOf(syntax::Binary const& comparison,
                                                  syntax::Expr const& operand,
                                                  bool holds)
        {
            auto const& expr = inside(operand);
            auto const* const known = knownOf(expr);
            auto const isParameter = known != nullptr && known->value.size.relation == SizeRelation::Same;
            auto const variable = variableReadBy(expr);
            auto const type = wholeNumberType(expr.id);
            if (!type || (!isParameter && !variable))
                return mentionedIn(expr);
            auto const bound = boundOf(comparison, operand, holds, *type);
            if (!bound)
                return {};
            return { { .parameter =
                           isParameter ? std::optional { known->value.size.parameter } : std::nullopt,
                       .variable = variable,
                       .bound = *bound } };
        }

        /// @return For each parameter that an expression names that it matters, but not how.
        [[nodiscard]] std::vector<Limit> mentionedIn(syntax::Expr const& expr)
        {
            auto limits = std::vector<Limit> {};
            auto const look = [&](this auto const& self, auto const& node) -> void {
                if (auto const* const known = knownOf(targetOf(node.id));
                    known != nullptr && known->value.size.relation == SizeRelation::Same)
                    limits.push_back({ .parameter = known->value.size.parameter, .bound = Bound::Unknown });
                syntax::forEachChild(node, self);
            };
            look(expr);
            return limits;
        }

        /// @param first What one condition says.
        /// @param second What another one says.
        /// @return What is known about the parameters if one of the two is true. A parameter can count in a
        ///         direction only if both limit it there.
        [[nodiscard]] static std::vector<Limit> eitherOf(std::vector<Limit> const& first,
                                                         std::vector<Limit> const& second)
        {
            auto both = std::vector<Limit> {};
            for (auto const& limit: first | std::views::filter(&Limit::isOfParameter))
            {
                auto const isLimitedFor = [&](SizeRelation step) {
                    auto const size = Size { .relation = step, .parameter = *limit.parameter };
                    return isLimitedBy(first, size) && isLimitedBy(second, size);
                };
                auto const isLimitedDown = isLimitedFor(SizeRelation::Less);
                auto const isLimitedUp = isLimitedFor(SizeRelation::More);
                if (isLimitedDown && isLimitedUp)
                    add(both, { { .parameter = limit.parameter, .bound = Bound::Unknown } });
                else if (isLimitedDown || isLimitedUp)
                    add(both,
                        { { .parameter = limit.parameter,
                            .bound = isLimitedDown ? Bound::Above : Bound::Below } });
            }
            return both;
        }

        /// @return Whether a parameter that counts gets to a limit that decides about the current part.
        [[nodiscard]] bool isLimited(Size size) const { return isLimitedBy(_limits, size); }

        /// @return Whether one of some limits stops a parameter that counts.
        [[nodiscard]] static bool isLimitedBy(std::vector<Limit> const& limits, Size size)
        {
            return std::ranges::any_of(limits, [&](Limit const& limit) {
                return limit.parameter == size.parameter && leadsTo(size.relation, limit.bound);
            });
        }

        // }}}
        // {{{ Patterns

        [[nodiscard]] static Value partOf(Value const& whole) { return { .size = sizeOfPart(whole.size) }; }

        /// @return What is known of each element that a loop gets out of a value.
        [[nodiscard]] Value elementOf(syntax::Expr const& source, Value const& value) const
        {
            // A `seq` computes its elements, so they are no parts of it.
            return isOf<typedtree::ListType>(source.id) ? Value { .size = sizeOfElement(value.size) }
                                                        : Value {};
        }

        void bind(syntax::Pattern const& pattern, Value const& value)
        {
            std::visit([&](auto const& node) { bindNode(pattern, node, value); }, pattern.node);
        }

        /// Whatever has no other rule has no names in it.
        template <typename Node>
        void bindNode(syntax::Pattern const& /*pattern*/, Node const& /*node*/, Value const& /*value*/)
        {
            static_assert(!requires { Node::Children; } || std::is_same_v<Node, syntax::LiteralPattern>);
        }

        void bindNode(syntax::Pattern const& pattern, syntax::NamePattern const& /*node*/, Value const& value)
        {
            auto* const known = knownOf(targetOf(pattern.id));
            if (known == nullptr)
                return;
            // Another alternative may take the list apart in another way.
            known->list.reset();
            if (!_isLaterAlternative)
                *known = { .definition = pattern.id, .value = value };
            else if (known->value.size != value.size)
                known->value = {};
            else
                known->value.elements.clear();
        }

        void bindNode(syntax::Pattern const& /*pattern*/,
                      syntax::TuplePattern const& node,
                      Value const& value)
        {
            auto const isWritten = value.elements.size() == node.elements.size();
            for (auto const index: std::views::iota(std::size_t { 0 }, node.elements.size()))
                bind(*node.elements[index], isWritten ? value.elements[index] : partOf(value));
        }

        void bindNode(syntax::Pattern const& /*pattern*/,
                      syntax::ConstructorPattern const& node,
                      Value const& value)
        {
            if (node.argument)
                bind(*node.argument, partOf(value));
        }

        void bindNode(syntax::Pattern const& /*pattern*/, syntax::ListPattern const& node, Value const& value)
        {
            for (auto const& element: node.elements)
                bind(*element, { .size = sizeOfElement(value.size) });
        }

        /// @return What a pattern defines, if it is only a name.
        [[nodiscard]] Target const* nameIn(syntax::Pattern const& pattern) const
        {
            return std::holds_alternative<syntax::NamePattern>(pattern.node) ? targetOf(pattern.id) : nullptr;
        }

        void bindNode(syntax::Pattern const& /*pattern*/, syntax::ConsPattern const& node, Value const& value)
        {
            bind(*node.head, { .size = sizeOfElement(value.size) });
            bind(*node.tail, { .size = sizeOfRest(value.size) });
            auto const* const head = nameIn(*node.head);
            auto* const tail = nameIn(*node.tail) == nullptr ? nullptr : knownOf(targetOf(node.tail->id));
            if (head != nullptr && tail != nullptr && !_isLaterAlternative)
                tail->list = { .head = *head, .size = value.size };
        }

        void bindNode(syntax::Pattern const& /*pattern*/,
                      syntax::RecordPattern const& node,
                      Value const& value)
        {
            for (auto const& field: node.fields)
                bind(*field.pattern, partOf(value));
        }

        void bindNode(syntax::Pattern const& /*pattern*/, syntax::AsPattern const& node, Value const& value)
        {
            bind(*node.pattern, value);
            bind(*node.name, value);
        }

        /// A name is the same in all alternatives, so only what holds in each of them is known.
        void bindNode(syntax::Pattern const& /*pattern*/, syntax::OrPattern const& node, Value const& value)
        {
            auto const outside = _isLaterAlternative;
            for (auto const& alternative: node.alternatives)
            {
                bind(*alternative, value);
                _isLaterAlternative = true;
            }
            _isLaterAlternative = outside;
        }

        // }}}
        // {{{ Expressions

        /// Visits an expression once.
        /// @return What is known about its value.
        Value visit(syntax::Expr const& expr)
        {
            return std::visit([&](auto const& node) { return visitExpr(expr, node); }, expr.node);
        }

        /// Visits all that is directly in a node.
        template <typename Node>
        void visitChildren(Node const& node)
        {
            syntax::forEachChild(node, [&]<typename Child>(Child const& child) {
                if constexpr (std::is_same_v<Child, syntax::Expr> || std::is_same_v<Child, syntax::Stmt>)
                    visit(child);
                else if constexpr (std::is_same_v<Child, syntax::Pattern>)
                    bind(child, {});
            });
        }

        template <typename Node>
        Value visitExpr(syntax::Expr const& /*expr*/, Node const& node)
        {
            visitChildren(node);
            return {};
        }

        Value visitExpr(syntax::Expr const& /*expr*/, syntax::Paren const& node)
        {
            return visit(*node.inner);
        }

        Value visitExpr(syntax::Expr const& /*expr*/, syntax::Tuple const& node)
        {
            auto value = Value {};
            for (auto const& element: node.elements)
                value.elements.push_back(visit(*element));
            return value;
        }

        Value visitExpr(syntax::Expr const& expr, syntax::Name const& /*node*/) { return use(expr); }

        /// Looks at a name that is not called.
        Value use(syntax::Expr const& expr)
        {
            auto const* const known = knownOf(expr);
            if (known == nullptr)
                return {};
            if (known->function)
                // As a value it can be called with anything.
                addCall(*known->function, {}, expr.range);
            if (known->variable)
                _found.variables[*known->variable].isEscaped = true;
            return known->value;
        }

        Value visitExpr(syntax::Expr const& expr, syntax::Field const& node)
        {
            if (targetOf(expr.id) != nullptr)
                return use(expr);
            if (variableReadBy(expr))
                return {};
            auto const base = visit(*node.base);
            auto const isPart =
                node.access == syntax::FieldAccess::Direct && !_file.members.contains(expr.id)
                && (isOf<typedtree::NamedType>(node.base->id) || isOf<typedtree::TupleType>(node.base->id));
            return isPart ? partOf(base) : Value {};
        }

        Value visitExpr(syntax::Expr const& /*expr*/, syntax::Index const& node)
        {
            auto const base = visit(*node.base);
            visit(*node.index);
            return elementOf(*node.base, base);
        }

        Value visitExpr(syntax::Expr const& expr, syntax::Binary const& node)
        {
            if (_file.resolved.withoutEffect.contains(expr.id))
                return {};
            if (node.op == syntax::BinaryOp::Assign)
                return assign(node);
            if (node.op == syntax::BinaryOp::Pipe)
                return apply(*node.right, { { .expr = node.left.get() } }, expr.range);
            auto const left = visit(*node.left);
            if (node.op == syntax::BinaryOp::And || node.op == syntax::BinaryOp::Or)
            {
                // The left side decides whether the right one runs.
                visitLimited(limitsIn(*node.left, node.op == syntax::BinaryOp::And),
                             [&] { visit(*node.right); });
                return {};
            }
            auto const right = visit(*node.right);
            if (node.op == syntax::BinaryOp::Cons)
                return { .size = sizeOfCons(inside(*node.left), inside(*node.right)) };
            if (!wholeNumberType(expr.id))
                return {};
            if (node.op == syntax::BinaryOp::Remainder && right.size.relation == SizeRelation::Same)
                return { .size = { .relation = SizeRelation::Remainder, .parameter = right.size.parameter } };
            auto const step = stepOf(node.op, inside(*node.right));
            return left.size.relation == SizeRelation::Same && step != SizeRelation::Unknown
                       ? Value { .size = { .relation = step, .parameter = left.size.parameter } }
                       : Value {};
        }

        /// @return The size of `head :: tail`. It is known if a pattern gave both names to the parts of one
        ///         list, since then it has the same elements as that list.
        [[nodiscard]] Size sizeOfCons(syntax::Expr const& head, syntax::Expr const& tail)
        {
            auto const* const first = targetOf(head.id);
            auto const* const rest = knownOf(tail);
            return first != nullptr && std::holds_alternative<syntax::Name>(head.node) && rest != nullptr
                           && rest->list && rest->list->head == *first
                       ? rest->list->size
                       : Size {};
        }

        Value visitExpr(syntax::Expr const& /*expr*/, syntax::If const& node)
        {
            auto others = std::vector<Limit> {};
            for (auto const& branch: node.branches)
            {
                visitLimited(others, [&] {
                    visit(*branch.condition);
                    visitLimited(limitsIn(*branch.condition, true), [&] { visit(*branch.body); });
                });
                // What follows runs only if no condition so far is true.
                add(others, limitsIn(*branch.condition, false));
            }
            if (node.otherwise)
                visitLimited(others, [&] { visit(*node.otherwise); });
            return {};
        }

        Value visitExpr(syntax::Expr const& /*expr*/, syntax::Match const& node)
        {
            auto const subject = visit(*node.subject);
            visitArms(node.arms, subject, node.subject.get());
            return {};
        }

        Value visitExpr(syntax::Expr const& /*expr*/, syntax::TryWith const& node)
        {
            visit(*node.body);
            visitArms(node.arms, {}, nullptr);
            return {};
        }

        /// @param value What is known about the subject.
        /// @param subject What is matched; null for an error.
        void visitArms(std::span<syntax::Arm const> arms, Value const& value, syntax::Expr const* subject)
        {
            auto others = std::vector<Limit> {};
            for (auto const& arm: arms)
            {
                bind(*arm.pattern, value);
                auto const limitsIf = [&](bool fits) {
                    return subject == nullptr ? std::vector<Limit> {}
                                              : limitsOfPattern(*subject, *arm.pattern, fits);
                };
                auto limits = others;
                add(limits, limitsIf(true));
                visitLimited(limits, [&] {
                    if (!arm.guard)
                    {
                        visit(*arm.body);
                        return;
                    }
                    visit(*arm.guard);
                    visitLimited(limitsIn(*arm.guard, true), [&] { visit(*arm.body); });
                });
                // The next arms run if the pattern did not fit, or if the guard is false.
                if (!arm.guard)
                    add(others, limitsIf(false));
                else if (fitsAll(*arm.pattern))
                    add(others, limitsIn(*arm.guard, false));
                else
                    add(others, eitherOf(limitsIf(false), limitsIn(*arm.guard, false)));
            }
        }

        /// @return Whether a pattern matches every value and so tells nothing about it.
        [[nodiscard]] static bool fitsAll(syntax::Pattern const& pattern)
        {
            if (auto const* const as = std::get_if<syntax::AsPattern>(&pattern.node))
                return fitsAll(*as->pattern);
            if (auto const* const tuple = std::get_if<syntax::TuplePattern>(&pattern.node))
                return std::ranges::all_of(tuple->elements,
                                           [](syntax::PatternPtr const& each) { return fitsAll(*each); });
            return std::holds_alternative<syntax::NamePattern>(pattern.node)
                   || std::holds_alternative<syntax::WildcardPattern>(pattern.node);
        }

        /// @param fits Whether the pattern matches.
        /// @return What this says about the numbers in the subject.
        [[nodiscard]] std::vector<Limit> limitsOfPattern(syntax::Expr const& subject,
                                                         syntax::Pattern const& pattern,
                                                         bool fits)
        {
            // What always fits tells nothing, and nothing comes behind it.
            if (fitsAll(pattern))
                return {};
            if (auto const* const as = std::get_if<syntax::AsPattern>(&pattern.node))
                return limitsOfPattern(subject, *as->pattern, fits);

            auto all = std::vector<std::vector<Limit>> {};
            auto const* const alternatives = std::get_if<syntax::OrPattern>(&pattern.node);
            auto const* const elements = std::get_if<syntax::TuplePattern>(&pattern.node);
            auto const* const values = std::get_if<syntax::Tuple>(&inside(subject).node);
            if (alternatives != nullptr)
            {
                for (auto const& alternative: alternatives->alternatives)
                    all.push_back(limitsOfPattern(subject, *alternative, fits));
            }
            else if (elements != nullptr && values != nullptr
                     && elements->elements.size() == values->elements.size())
            {
                for (auto const& [element, each]: std::views::zip(values->elements, elements->elements))
                    if (!fitsAll(*each))
                        all.push_back(limitsOfPattern(*element, *each, fits));
            }
            else
            {
                auto const* const literal = std::get_if<syntax::LiteralPattern>(&pattern.node);
                auto const* const truth =
                    literal == nullptr ? nullptr : std::get_if<syntax::BoolLit>(&literal->literal->node);
                return truth == nullptr ? mentionedIn(subject) : limitsIn(subject, truth->value == fits);
            }
            // All elements of a tuple have to fit, but only one alternative.
            auto limits = std::move(all.front());
            for (auto const& more: all | std::views::drop(1))
                if ((elements != nullptr) == fits)
                    add(limits, more);
                else
                    limits = eitherOf(limits, more);
            return limits;
        }

        Value visitExpr(syntax::Expr const& /*expr*/, syntax::Comprehension const& node)
        {
            for (auto const& generator: node.generators)
            {
                auto const source = visit(*generator.source);
                bind(*generator.pattern, elementOf(*generator.source, source));
                if (generator.guard)
                    visit(*generator.guard);
            }
            visit(*node.body);
            return {};
        }

        Value visitExpr(syntax::Expr const& /*expr*/, syntax::Lazy const& node)
        {
            auto const inFunction = Inside { _functions };
            visit(*node.body);
            return {};
        }

        Value visitExpr(syntax::Expr const& /*expr*/, syntax::Seq const& node)
        {
            auto const inFunction = Inside { _functions };
            auto const inSeq = Inside { _seqs };
            visit(*node.body);
            return {};
        }

        Value visitExpr(syntax::Expr const& expr, syntax::Lambda const& /*node*/)
        {
            visitFunction(expr, {});
            return {};
        }

        Value visitExpr(syntax::Expr const& expr, syntax::PlaceholderLambda const& /*node*/)
        {
            visitFunction(expr, {});
            return {};
        }

        Value visitExpr(syntax::Expr const& /*expr*/, syntax::Placeholder const& /*node*/)
        {
            return { .size = _placeholders.empty() ? Size {} : _placeholders.back() };
        }

        Value visitExpr(syntax::Expr const& expr, syntax::Call const& /*node*/)
        {
            return apply(expr, {}, expr.range);
        }

        // }}}
        // {{{ Calls

        /// Visits a function that is an argument.
        /// @param given The sizes of what it is called with, as far as known.
        void visitFunction(syntax::Expr const& function, std::span<Size const> given)
        {
            auto const& expr = inside(function);
            if (auto const* const lambda = std::get_if<syntax::Lambda>(&expr.node))
            {
                auto const inFunction = Inside { _functions };
                for (auto const index: std::views::iota(std::size_t { 0 }, lambda->parameters.size()))
                    bind(*lambda->parameters[index].pattern,
                         { .size = index < given.size() ? given[index] : Size {} });
                visitConditions(lambda->clauses);
                visit(*lambda->body);
            }
            else if (auto const* const placeholder = std::get_if<syntax::PlaceholderLambda>(&expr.node))
            {
                auto const inFunction = Inside { _functions };
                _placeholders.push_back(given.empty() ? Size {} : given.front());
                visit(*placeholder->body);
                _placeholders.pop_back();
            }
            else
            {
                // A name, or a call that lacks some arguments: it gets the rest from who calls it.
                apply(expr,
                      given | std::views::transform([](Size size) {
                          return Argument { .expr = nullptr, .value = { .size = size } };
                      }) | std::ranges::to<std::vector>(),
                      expr.range);
            }
        }

        /// Visits a function that gets arguments.
        /// @param function The function, maybe with its first arguments.
        /// @param more The arguments behind those.
        /// @param range The whole call.
        Value apply(syntax::Expr const& function, std::vector<Argument> more, SourceRange range)
        {
            auto arguments = std::vector<Argument> {};
            auto const* callee = &inside(function);
            while (auto const* const call = std::get_if<syntax::Call>(&callee->node))
            {
                auto const& inner = inside(*call->callee);
                auto const* const known = knownOf(inner);
                auto own = argumentsOf(*call, known == nullptr ? std::nullopt : known->fixedArguments)
                           | std::views::transform([](syntax::ExprPtr const& argument) {
                                 return Argument { .expr = argument.get(), .value = {} };
                             })
                           | std::ranges::to<std::vector>();
                own.insert(own.end(), arguments.begin(), arguments.end());
                arguments = std::move(own);
                callee = &inner;
            }
            arguments.insert(arguments.end(), more.begin(), more.end());

            auto const* const target = targetOf(callee->id);
            if (target == nullptr || arguments.empty())
            {
                auto const value = visit(*callee);
                for (auto const& argument: arguments)
                    if (argument.expr != nullptr)
                        visit(*argument.expr);
                return arguments.empty() ? value : Value {};
            }
            auto type = calleeType(*target);
            auto sizes = type ? std::optional { CallSizes { *std::move(type) } } : std::nullopt;
            auto const known = visitArguments(arguments, sizes);
            if (auto const* const own = knownOf(target); own != nullptr && own->function)
                addCall(*own->function, known, range);
            return sizes ? Value { .size = sizes->ofResult(known) } : Value {};
        }

        /// Visits the arguments of a call: first the values, since they tell what the functions get.
        /// @return Their sizes.
        std::vector<Size> visitArguments(std::span<Argument const> arguments, std::optional<CallSizes>& sizes)
        {
            auto known = std::vector<Size>(arguments.size());
            auto const isFunction = [&](std::size_t index) {
                return sizes && sizes->takesFunction(index);
            };
            for (auto const index: std::views::iota(std::size_t { 0 }, arguments.size()))
                if (auto const& argument = arguments[index]; argument.expr == nullptr)
                    known[index] = argument.value.size;
                else if (!isFunction(index))
                    known[index] = visit(*argument.expr).size;
            for (auto const index: std::views::iota(std::size_t { 0 }, arguments.size()))
                if (arguments[index].expr != nullptr && isFunction(index))
                    visitFunction(*arguments[index].expr, sizes->givenTo(index, known));
            return known;
        }

        /// Notes the use of a function, if it stands in one of its own `let rec`.
        void addCall(std::size_t callee, std::span<Size const> arguments, SourceRange range)
        {
            auto const& function = _found.functions[callee];
            auto const caller =
                std::ranges::find_if(_open | std::views::reverse, [&](OpenFunction const& open) {
                    return _found.functions[open.number].group == function.group;
                });
            if (caller == std::ranges::rend(_open) || _seqs > caller->seqs)
                return;
            auto sizes = std::vector<Size>(function.parameters.size());
            auto const count = std::min({ sizes.size(),
                                          arguments.size(),
                                          std::size_t { function.fixedArguments.value_or(UINT32_MAX) } });
            std::ranges::copy(arguments.first(count), sizes.begin());
            auto limited = sizes | std::views::transform([&](Size size) { return isLimited(size); })
                           | std::ranges::to<std::vector<bool>>();
            _found.calls.push_back({ .caller = caller->number,
                                     .callee = callee,
                                     .arguments = std::move(sizes),
                                     .isLimited = std::move(limited),
                                     .range = range });
        }

        // }}}

        TypedFile const& _file;
        Catalogue const& _catalogue;
        std::vector<ModuleInterface const*> _modules; ///< Those that the file can mention.
        HeldTypes _refs;                              ///< Finds the types with a ref in them.
        std::vector<Known> _top;                      ///< The names of the top level, by their numbers.
        std::unordered_map<typedtree::LocalId, Known> _locals; ///< The others in the current definition.
        std::vector<OpenFunction> _open;                       ///< The outermost first.
        std::vector<FoundLoop> _loops;                         ///< Those around, the outermost first.
        std::vector<Size> _placeholders; ///< What `_` is in each PlaceholderLambda around.
        std::size_t _functions = 0; ///< How many functions, `lazy` and `seq` are around the current part.
        std::size_t _seqs = 0;      ///< How many of these are a `seq`.
        std::vector<Limit> _limits; ///< What the conditions say that decide about the current part.
        bool _isLaterAlternative = false; ///< Whether an alternative in front defines the same names.
        Findings _found;
    };
} // namespace

Findings findRepetitions(TypedFile const& file, Catalogue const& catalogue, ModuleExports const& imported)
{
    return EndingsWalk { file, catalogue, imported }.run();
}

} // namespace endo::frontend
