// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/HeldTypes.hpp>
#include <frontend/check/OwnTypes.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/check/ThreadFunctions.hpp>
#include <frontend/syntax/Parentheses.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

namespace
{
    /// Finds the names that a piece of code uses, and those that it defines itself.
    class UsedNames: public RuleWalk
    {
      public:
        /// @param file Has the code; must outlive this object.
        explicit UsedNames(ResolvedFile const& file): _file { file } {}

        void found(syntax::Expr const& expr, syntax::Name const& /*node*/) { use(expr); }

        void found(syntax::Expr const& expr, syntax::Field const& /*node*/) { use(expr); }

        void found(syntax::Pattern const& pattern, syntax::NamePattern const& /*node*/)
        {
            _names.push_back(pattern.id);
            if (auto const target = _file.targets.find(pattern.id); target != _file.targets.end())
                if (auto const* const local = std::get_if<LocalRef>(&target->second))
                    _defined.insert(local->local);
        }

        /// @return The names that come from outside of the code: where they stand, and what they are.
        [[nodiscard]] std::vector<std::pair<syntax::Expr const*, Target>> fromOutside() const
        {
            auto names = _used;
            std::erase_if(names, [&](auto const& each) {
                auto const* const local = std::get_if<LocalRef>(&each.second);
                return local != nullptr && _defined.contains(local->local);
            });
            return names;
        }

        /// @return The patterns of the names that it defines.
        [[nodiscard]] std::span<syntax::NodeId const> names() const noexcept { return _names; }

      private:
        void use(syntax::Expr const& expr)
        {
            if (auto const target = _file.targets.find(expr.id); target != _file.targets.end())
                _used.emplace_back(&expr, target->second);
        }

        ResolvedFile const& _file;
        std::vector<std::pair<syntax::Expr const*, Target>> _used;
        std::unordered_set<typedtree::LocalId> _defined;
        std::vector<syntax::NodeId> _names;
    };

    /// Finds all definitions of a file.
    class Definitions: public RuleWalk
    {
      public:
        void found(syntax::Stmt const& /*statement*/, syntax::Let const& let)
        {
            for (auto const& binding: let.bindings)
                byName.emplace(binding.target->id, &binding);
        }

        std::unordered_map<syntax::NodeId, syntax::Binding const*> byName; ///< By their patterns.
    };

    [[nodiscard]] std::unordered_map<syntax::NodeId, syntax::Binding const*> definitionsIn(
        syntax::File const& file)
    {
        auto definitions = Definitions {};
        definitions.visitAll(file);
        return std::move(definitions.byName);
    }

    /// Looks at each use of a function that runs others on other threads. What such a thread gets and gives
    /// is copied, so it can only be plain data.
    class Threads: public RuleWalk
    {
      public:
        Threads(RuleInput const& input, Reports& reports):
            _input { input },
            _ownTypes { input },
            _uncopied { input.file,
                        input.imported,
                        [this](typedtree::Type const& type) {
                            return !whyNot(_uncopied.types(), type, Crossing::Copied).empty();
                        } },
            _unhanded { input.file,
                        input.imported,
                        [this](typedtree::Type const& type) {
                            return !whyNot(_unhanded.types(), type, Crossing::HandedOver).empty();
                        } },
            _unlent { input.file,
                      input.imported,
                      [this](typedtree::Type const& type) {
                          return !whyNot(_unlent.types(), type, Crossing::Lent).empty();
                      } },
            _reports { reports },
            _definitions { definitionsIn(input.file.resolved.file) }
        {
            for (auto const& kind: input.file.ownedKinds.all())
                if (auto const* const own = std::get_if<TopLevelRef>(&kind.get().function))
                    _closing.emplace_back(
                        *own,
                        HeldTypes { input.file,
                                    input.imported,
                                    [&input, wanted = &kind.get()](typedtree::Type const& type) {
                                        return input.file.ownedKinds.find(type) == wanted;
                                    },
                                    HeldTypes::Content::AlsoLater });
        }

        void found(syntax::Expr const& /*expr*/, syntax::Binary const& binary)
        {
            // The last argument of `xs |> Thread.map f` stands in front.
            if (binary.op == syntax::BinaryOp::Pipe)
                _piped.insert(syntax::withoutParentheses(*binary.right).id);
        }

        void found(syntax::Expr const& expr, syntax::Call const& call)
        {
            auto const& callee = syntax::withoutParentheses(*call.callee);
            checkLock(callee);
            checkAtomic(callee);
            auto const* const function = threadFunction(callee);
            if (function == nullptr)
                return;
            auto const& info = *findThreadFunction(function->name);
            auto const needed = info.first + info.count;
            auto const given = call.arguments.size() + (_piped.contains(expr.id) ? 1 : 0);
            if (call.arguments.size() < needed || given < function->arity)
                return;
            _called.insert(callee.id);
            if (_input.file.resolved.kind == typedtree::FileKind::Session)
            {
                _reports.error(callee.range,
                               std::format("'{}' cannot be used at the prompt yet", function->name),
                               "put this into a script or a module");
                return;
            }
            checkTypes(callee, *function, info.crossing);
            for (auto const& argument:
                 call.arguments | std::views::take(needed) | std::views::drop(info.first))
                checkFunction(syntax::withoutParentheses(*argument), function->name);
        }

        void found(syntax::Expr const& expr, syntax::Name const& /*node*/) { checkUse(expr); }

        void found(syntax::Expr const& expr, syntax::Field const& /*node*/) { checkUse(expr); }

      private:
        /// @param types Has the parts of the type.
        /// @return Why a value of a type cannot go to another thread, as `a function`; empty if it can, as
        /// far as what
        ///         it holds can.
        [[nodiscard]] std::string whyNot(typedtree::TypeTable const& types,
                                         typedtree::Type const& type,
                                         Crossing crossing) const
        {
            return std::visit(
                core::Overloaded {
                    [](typedtree::FunctionType const&) { return std::string { "a function" }; },
                    [](typedtree::RefType const&) { return std::string { "a ref" }; },
                    [](typedtree::LazyType const&) { return std::string { "a 'lazy'" }; },
                    [](typedtree::SeqType const&) { return std::string { "a 'seq'" }; },
                    [](typedtree::TypeVariable const&) { return std::string { "a value of any type" }; },
                    [&](typedtree::NamedType const& named) {
                        auto const* const known =
                            named.module == BuiltinModule ? _input.catalogue.findType(named.name) : nullptr;
                        // Only the number of a lock is copied.
                        if (named.module == BuiltinModule && named.name == LockName)
                            return std::string {};
                        // Its value stands in the shared memory, like the elements of a buffer.
                        if (named.module == BuiltinModule && named.name == AtomicName)
                            return std::string {};
                        // The same goes for a connection, but only one thread can have it.
                        if (named.module == BuiltinModule && named.name == ConnectionName
                            && crossing == Crossing::HandedOver)
                            return std::string {};
                        // Its numbers stand in memory that all threads share, so only their address is
                        // copied.
                        if (named.module == BuiltinModule && named.name == BufferName
                            && crossing != Crossing::Copied
                            && isNumberInMemory(types[named.arguments.front()]))
                            return std::string {};
                        auto const isHidden = known != nullptr && known->declaration == nullptr;
                        auto const hasOwner = crossing != Crossing::HandedOver && _ownTypes(type);
                        return isHidden || hasOwner ? std::format("a '{}'", named.name) : std::string {};
                    },
                    [](auto const&) { return std::string {}; },
                },
                type);
        }

        /// @return Whether the elements of a type stand in the shared memory if they are in a buffer.
        [[nodiscard]] static bool isNumberInMemory(typedtree::Type const& type)
        {
            auto const* const primitive = std::get_if<typedtree::PrimitiveType>(&type);
            return primitive != nullptr && primitive->primitive != typedtree::Primitive::BigInt
                   && primitive->primitive != typedtree::Primitive::Str
                   && primitive->primitive != typedtree::Primitive::Unit;
        }

        /// @return What finds a value that cannot cross in this way.
        [[nodiscard]] HeldTypes& refusedFor(Crossing crossing) noexcept
        {
            switch (crossing)
            {
                case Crossing::Copied: break;
                case Crossing::HandedOver: return _unhanded;
                case Crossing::Lent: return _unlent;
            }
            return _uncopied;
        }

        /// @return The function that a name stands for if it runs others on other threads, else null.
        [[nodiscard]] CatalogueFunction const* threadFunction(syntax::Expr const& expr) const
        {
            auto const& targets = _input.file.resolved.targets;
            auto const target = targets.find(expr.id);
            auto const* const builtin =
                target == targets.end() ? nullptr : std::get_if<BuiltinRef>(&target->second);
            auto const* const function =
                builtin == nullptr ? nullptr : _input.catalogue.findFunction(builtin->name);
            return function != nullptr && function->runsOn == syntax::RunsOn::OtherThreads ? function
                                                                                           : nullptr;
        }

        /// Checks what a lock guards, which is copied to whoever takes it.
        /// @param callee What is called.
        void checkLock(syntax::Expr const& callee)
        {
            auto const& targets = _input.file.resolved.targets;
            auto const target = targets.find(callee.id);
            auto const* const builtin =
                target == targets.end() ? nullptr : std::get_if<BuiltinRef>(&target->second);
            if (builtin == nullptr || !builtin->name.starts_with(std::format("{}.", LockName)))
                return;
            // What a lock guards is the first type variable of all these functions.
            auto const arguments = _input.file.typeArguments.find(callee.id);
            if (arguments == _input.file.typeArguments.end() || arguments->second.empty()
                || !_uncopied.canHold(arguments->second.front()))
                return;
            _reports.error(callee.range,
                           std::format("a lock can only guard data, but this has {}",
                                       heldBy(arguments->second.front(), Crossing::Copied)),
                           "guard the data that is needed for it");
        }

        /// Checks the type of an `Atomic`: its value has to fit into what the machine changes at once.
        /// @param callee What is called.
        void checkAtomic(syntax::Expr const& callee)
        {
            auto const& targets = _input.file.resolved.targets;
            auto const target = targets.find(callee.id);
            auto const* const builtin =
                target == targets.end() ? nullptr : std::get_if<BuiltinRef>(&target->second);
            if (builtin == nullptr || !builtin->name.starts_with(std::format("{}.", AtomicName)))
                return;
            auto const arguments = _input.file.typeArguments.find(callee.id);
            if (arguments == _input.file.typeArguments.end() || arguments->second.empty())
                return;
            auto const& type = _input.file.types[arguments->second.front()];
            auto const* const primitive = std::get_if<typedtree::PrimitiveType>(&type);
            if (isNumberInMemory(type) && primitive->primitive != typedtree::Primitive::F32
                && primitive->primitive != typedtree::Primitive::F64)
                return;
            _reports.error(callee.range,
                           "an 'Atomic' holds a whole number of a fixed size, or a 'bool'",
                           "use a 'Lock' for anything else");
        }

        void checkUse(syntax::Expr const& expr)
        {
            if (auto const* const function = threadFunction(expr);
                function != nullptr && !_called.contains(expr.id))
                _reports.error(expr.range,
                               std::format("'{}' has to get all of its arguments here", function->name),
                               "write a function around it, such as fun xs -> …");
        }

        /// Checks what the threads get and give, by what the type variables of the function stand for.
        void checkTypes(syntax::Expr const& callee, CatalogueFunction const& function, Crossing crossing)
        {
            auto& refused = refusedFor(crossing);
            auto const arguments = _input.file.typeArguments.find(callee.id);
            if (arguments == _input.file.typeArguments.end())
                return;
            for (auto const type: arguments->second)
                if (refused.canHold(type))
                {
                    _reports.error(callee.range,
                                   std::format("'{}' copies what its threads get and give, but this has {}",
                                               function.name,
                                               heldBy(type, crossing)),
                                   std::string { OnlyData });
                    return;
                }
        }

        /// @return What stands in the way of copying a value of a type.
        [[nodiscard]] std::string heldBy(typedtree::TypeId type, Crossing crossing)
        {
            auto const* const held = refusedFor(crossing).find(type);
            return held == nullptr ? std::string { "a type that is too large to look through" }
                                   : whyNot(refusedFor(crossing).types(), *held, crossing);
        }

        /// Checks a function that runs on other threads.
        void checkFunction(syntax::Expr const& function, std::string const& taker)
        {
            auto code = UsedNames { _input.file.resolved };
            code.visit(function);
            if (!std::holds_alternative<syntax::Lambda>(function.node)
                && !std::holds_alternative<syntax::PlaceholderLambda>(function.node)
                && !isDefinedFunction(function))
            {
                _reports.error(function.range,
                               std::format("'{}' needs a function that is written here, or a name of one "
                                           "that is defined at the top level",
                                           taker),
                               "write fun x -> … here");
                return;
            }
            auto seen = std::unordered_set<syntax::NodeId> {};
            checkNames(code, function.range, taker, seen);
        }

        /// @return Whether an expression is the name of a function that no other function has made.
        [[nodiscard]] bool isDefinedFunction(syntax::Expr const& expr) const
        {
            auto const& file = _input.file.resolved;
            auto const target = file.targets.find(expr.id);
            if (target == file.targets.end())
                return false;
            return std::visit(core::Overloaded {
                                  [&](TopLevelRef const& name) {
                                      return file.bindings[std::to_underlying(name.binding)].kind
                                             == BindingKind::Function;
                                  },
                                  [&](ImportRef const& name) {
                                      auto const* const value = importedValue(name);
                                      return value != nullptr && value->arity > 0;
                                  },
                                  [&](BuiltinRef const& name) {
                                      auto const* const known = _input.catalogue.findFunction(name.name);
                                      return known != nullptr && known->arity > 0;
                                  },
                                  [](CaseRef const&) { return true; },
                                  [](TypeRef const&) { return true; },
                                  [](TryRef const&) { return true; },
                                  [](auto const&) { return false; },
                              },
                              target->second);
        }

        [[nodiscard]] ModuleValue const* importedValue(ImportRef const& name) const
        {
            auto const module = _input.imported.find(name.module);
            if (module == _input.imported.end())
                return nullptr;
            auto const value = module->second->values.find(name.name);
            return value == module->second->values.end() ? nullptr : &value->second;
        }

        /// Checks the names that a function uses from outside, also through other functions of the file.
        /// @param range The function that is given to @p taker.
        void checkNames(UsedNames const& code,
                        SourceRange range,
                        std::string const& taker,
                        std::unordered_set<syntax::NodeId>& seen)
        {
            // Nothing is around a function of the top level, so all locals in it are its own.
            auto const hasOuterLocals = seen.empty();
            for (auto const& [name, target]: code.fromOutside())
            {
                if (std::holds_alternative<LocalRef>(target) && hasOuterLocals)
                    checkCopied(*name, name->range, taker);
                if (auto const* const own = std::get_if<TopLevelRef>(&target))
                    checkTopLevel(*own, *name, range, taker, seen);
            }
            // What a name holds is closed at its end, without a call that is written.
            for (auto const name: code.names())
                if (auto const type = _input.file.typeOf.find(name); type != _input.file.typeOf.end())
                    checkClosing(type->second, range, taker, seen);
        }

        /// Checks the functions that close what a value of a type holds.
        void checkClosing(typedtree::TypeId type,
                          SourceRange range,
                          std::string const& taker,
                          std::unordered_set<syntax::NodeId>& seen)
        {
            for (auto& [function, held]: _closing)
            {
                auto const node = _input.file.resolved.bindings[std::to_underlying(function.binding)].node;
                if (!seen.contains(node) && held.canHold(type))
                    checkFunctionBody(function, range, taker, seen);
            }
        }

        void checkTopLevel(TopLevelRef const& own,
                           syntax::Expr const& use,
                           SourceRange range,
                           std::string const& taker,
                           std::unordered_set<syntax::NodeId>& seen)
        {
            auto const& file = _input.file.resolved;
            auto const& binding = file.bindings[std::to_underlying(own.binding)];
            // Each thread makes the values of a module itself, since that has no effects.
            if (binding.kind == BindingKind::Value)
            {
                // The variables of a file are the business of the effects.
                if (file.kind != typedtree::FileKind::Module && !binding.isMutable)
                    checkCopied(use, seen.empty() ? use.range : range, taker);
                return;
            }
            checkFunctionBody(own, range, taker, seen);
        }

        /// Checks what a function of the file uses.
        void checkFunctionBody(TopLevelRef const& own,
                               SourceRange range,
                               std::string const& taker,
                               std::unordered_set<syntax::NodeId>& seen)
        {
            auto const& file = _input.file.resolved;
            auto const& binding = file.bindings[std::to_underlying(own.binding)];
            if (!seen.insert(binding.node).second)
                return;
            auto const definition = _definitions.find(binding.node);
            if (definition == _definitions.end())
                return;
            auto code = UsedNames { file };
            code.visit(*definition->second->body);
            for (auto const& parameter: definition->second->parameters)
                if (auto const type = _input.file.typeOf.find(parameter.pattern->id);
                    type != _input.file.typeOf.end())
                    checkClosing(type->second, range, taker, seen);
            checkNames(code, range, taker, seen);
        }

        /// @param use The name of a value from outside.
        /// @param range Where to report it.
        void checkCopied(syntax::Expr const& use, SourceRange range, std::string const& taker)
        {
            auto const type = _input.file.typeOf.find(use.id);
            if (type == _input.file.typeOf.end() || !_unlent.canHold(type->second))
                return;
            auto const* const name = std::get_if<syntax::Name>(&use.node);
            _reports.error(
                range,
                std::format("'{}' copies {} to its threads, but that has {}",
                            taker,
                            name == nullptr ? std::string { "this" } : std::format("'{}'", name->name),
                            heldBy(type->second, Crossing::Lent)),
                std::string { OnlyData });
        }

        static constexpr auto LockName = std::string_view { "Lock" };
        static constexpr auto AtomicName = std::string_view { "Atomic" };
        static constexpr auto BufferName = std::string_view { "Buffer" };
        static constexpr auto ConnectionName = std::string_view { "Connection" };
        static constexpr auto OnlyData =
            std::string_view { "only data can be copied: take out what the threads need before" };

        RuleInput const& _input;
        OwnTypes _ownTypes;
        HeldTypes _uncopied; ///< Finds what cannot be copied.
        HeldTypes _unhanded; ///< Finds what cannot even be handed over.
        HeldTypes _unlent;   ///< Finds what cannot be lent.
        /// The functions of this file that close values, and what finds those values.
        std::vector<std::pair<TopLevelRef, HeldTypes>> _closing;
        Reports& _reports;
        std::unordered_set<syntax::NodeId> _piped;  ///< What stands behind a `|>`.
        std::unordered_set<syntax::NodeId> _called; ///< The names that are looked at with their call.
        std::unordered_map<syntax::NodeId, syntax::Binding const*> _definitions; ///< By their names.
    };
} // namespace

void checkThreads(RuleInput const& input, Reports& reports)
{
    auto rule = Threads { input, reports };
    rule.visitAll(input.file.resolved.file);
}

} // namespace endo::frontend
