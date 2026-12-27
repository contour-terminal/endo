// SPDX-License-Identifier: Apache-2.0

#include <core/Overloaded.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/FileNames.hpp>
#include <frontend/check/HeldTypes.hpp>
#include <frontend/check/Lending.hpp>
#include <frontend/check/LendingPaths.hpp>
#include <frontend/check/OwnTypes.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/ValueParts.hpp>

namespace endo::frontend
{

namespace
{
    using syntax::Passing;

    /// What happens to the value of an expression.
    enum class Want : uint8_t
    {
        Look, ///< It is only looked at.
        Keep, ///< It is stored, given out or handed over, so it needs an owner.
    };

    /// How a name has its value.
    enum class Holding : uint8_t
    {
        Owns,    ///< It is the owner, or a part of what the owner has.
        Looks,   ///< It is a parameter that is lent for looking.
        Changes, ///< It is a parameter that is lent for changing.
    };

    /// What is known about a name.
    struct Holder
    {
        Holding holding {};
        LentPlace place; ///< Itself, or for a name in a pattern the part of the value that it stands for.
        std::size_t depth {};   ///< In how many functions it is.
        bool canChange = false; ///< Whether it can be written: a `let mut` or a `mut` parameter.
        /// Whether it is a parameter with `own`. Then a value whose type is a variable counts as owned, too.
        bool isTaken = false;
        bool isLet = false;     ///< Whether a `let` defines it.
        bool isOwned = false;   ///< Whether its value has one owner.
        bool isClosing = false; ///< Whether it is the parameter of the function behind a `closed by`.
        std::size_t region = 0; ///< See LendingWalk::_region.
        /// Whether its type is a variable, in a function that takes a value of such a type with `own`: it can
        /// be that value.
        bool canBeTaken = false;
        std::optional<syntax::NodeId> pattern; ///< Where it is defined, if it finishes its value at its end.
    };

    /// A name, field or element in the program.
    struct Place
    {
        LentPlace place;
        Holder const* holder {};                  ///< Of the name; null for one that nothing is known about.
        std::vector<syntax::Expr const*> indices; ///< The indices in it, from left to right.
    };

    /// What a function uses from outside: values with one owner, and names that can change. Whoever calls it
    /// uses them.
    using Captures = std::map<LentPlace, LentFor>;

    /// A call without its pipes: `x |> f a` is `f a x`.
    struct Application
    {
        syntax::Expr const* callee {};
        std::vector<syntax::Expr const*> arguments;
        std::vector<std::size_t> order; ///< The numbers of the arguments, as the program computes them.
        bool isPiped = false; ///< Whether the first one of these comes in front of the function itself.
    };

    [[nodiscard]] syntax::Expr const& withoutParens(syntax::Expr const& expr)
    {
        auto const* inner = &expr;
        while (true)
        {
            auto const* const paren = std::get_if<syntax::Paren>(&inner->node);
            if (paren == nullptr || paren->lending)
                return *inner;
            inner = paren->inner.get();
        }
    }

    /// @return The values that a file lends in an argument with `mut`.
    [[nodiscard]] std::vector<syntax::Expr const*> lentValues(RuleInput const& input)
    {
        auto found = std::vector<syntax::Expr const*> {};
        auto const look = [&](this auto const& self, auto const& part) -> void {
            using Part = std::remove_cvref_t<decltype(part)>;
            if constexpr (std::is_same_v<Part, syntax::Paren>)
                if (part.lending)
                    found.push_back(part.inner.get());
            syntax::forEachChild(part, [&](auto const& child) { std::visit<void>(self, child.node); });
        };
        for (auto const& statement: input.file.resolved.file.statements)
            std::visit(look, statement->node);
        return found;
    }

    /// Follows the program along each way.
    class LendingWalk
    {
      public:
        LendingWalk(RuleInput const& input, Reports& reports):
            _input { input },
            _file { input.file },
            _ownTypes { input },
            _owned { input.file, input.imported, OwnTypes { input }, HeldTypes::Content::AlsoLater },
            _open { input.file,
                    input.imported,
                    [](typedtree::Type const& type) {
                        return std::holds_alternative<typedtree::TypeVariable>(type);
                    },
                    HeldTypes::Content::AlsoLater },
            _code { input.file,
                    input.imported,
                    [](typedtree::Type const& type) {
                        return std::holds_alternative<typedtree::FunctionType>(type)
                               || std::holds_alternative<typedtree::LazyType>(type)
                               || std::holds_alternative<typedtree::SeqType>(type)
                               || std::holds_alternative<typedtree::TypeVariable>(type);
                    } },
            _closing { input.file,
                       input.imported,
                       [&input](typedtree::Type const& type) {
                           auto const* const kind = input.file.ownedKinds.find(type);
                           return kind != nullptr && kind->rules == FinishingRules::Ownership;
                       },
                       HeldTypes::Content::AlsoLater },
            _reports { reports },
            _changing { input }
        {
            for (auto const* value: lentValues(input))
                if (auto const name = nameOf(rootOf(*value).id);
                    name && std::holds_alternative<typedtree::BindingId>(*name))
                    _lent.insert(*name);
        }

        [[nodiscard]] OwnerEnds run() &&
        {
            through(std::span { _file.resolved.file.statements }, Want::Look);
            return std::move(_ends);
        }

      private:
        // {{{ Reports

        void error(SourceRange const& range, std::string message, std::string hint)
        {
            // A loop is looked at until nothing changes any more.
            if (_reported.emplace(range, message).second)
                _reports.error(range, std::move(message), std::move(hint));
        }

        void report(LendingPaths::Conflict const& conflict, syntax::Expr const& expr)
        {
            if (!conflict)
                return;
            auto const name = textOf(conflict->place);
            auto const line = conflict->earlier.line;
            switch (conflict->kind)
            {
                case LendingConflict::Kind::Gone:
                    error(expr.range,
                          conflict->earlier == expr.range
                              ? std::format(
                                    "'{}' is handed over here in each round, but it is there only once", name)
                              : std::format(
                                    "'{}' was handed over in line {}, so it cannot be used here", name, line),
                          "use it before, or let the function that got it give it back");
                    break;
                case LendingConflict::Kind::LentToLook:
                    error(expr.range,
                          std::format("'{}' cannot be changed or handed over while the same call looks at it",
                                      name),
                          "do one after the other");
                    break;
                case LendingConflict::Kind::LentToChange:
                    error(expr.range,
                          std::format(
                              "nothing else can use '{}' while the call in line {} changes it", name, line),
                          "do one after the other");
                    break;
            }
        }

        [[nodiscard]] std::string textOf(LentPlace const& place) const
        {
            auto const known = _texts.find(place.name);
            auto text = known == _texts.end() ? std::string { "it" } : known->second;
            for (auto const& part: place.parts)
                text += part == LentPlace::Element ? part : "." + part;
            return text;
        }

        // }}}
        // {{{ Names

        [[nodiscard]] bool isOwned(syntax::NodeId node)
        {
            auto const type = _file.typeOf.find(node);
            return type != _file.typeOf.end() && _owned.holds(type->second);
        }

        /// @return Whether a value can have one owner, as far as the function around it knows.
        [[nodiscard]] bool canBeOwned(syntax::NodeId node)
        {
            return isOwned(node) || (_takesOpen && isOpen(node));
        }

        /// @return Whether a place has one owner: by its type, or since a function takes it that does not
        /// know the
        ///         type.
        [[nodiscard]] bool hasOneOwner(syntax::NodeId node, Place const& place)
        {
            if (isOwned(node))
                return true;
            return place.holder != nullptr && (place.holder->isTaken || place.holder->canBeTaken)
                   && isOpen(node);
        }

        /// @return Whether the type of a name or expression has a variable in it.
        [[nodiscard]] bool isOpen(syntax::NodeId node)
        {
            auto const type = _file.typeOf.find(node);
            return type != _file.typeOf.end() && _open.canHold(type->second);
        }

        /// @return What is known about the arguments of a function with a name; null if that is nothing.
        [[nodiscard]] ResultSources const* sourcesOf(Target const& function) const
        {
            if (auto const* const builtin = std::get_if<BuiltinRef>(&function))
            {
                auto const* const known = _input.catalogue.findFunction(builtin->name);
                return known == nullptr ? nullptr : &known->sources;
            }
            if (auto const* const import = std::get_if<ImportRef>(&function))
            {
                for (auto const* const module: reachableModules(_input.imported))
                    if (module->name == import->module)
                        if (auto const value = module->values.find(import->name);
                            value != module->values.end())
                            return &value->second.sources;
                return nullptr;
            }
            auto node = std::optional<syntax::NodeId> {};
            if (auto const* const local = std::get_if<LocalRef>(&function))
                node = functionNode(local->local);
            else if (auto const* const topLevel = std::get_if<TopLevelRef>(&function))
                node = _file.resolved.bindings.at(std::to_underlying(topLevel->binding)).node;
            if (!node || _input.ownership == nullptr)
                return nullptr;
            auto const known = _input.ownership->functions.find(*node);
            return known == _input.ownership->functions.end() ? nullptr : &known->second;
        }

        [[nodiscard]] std::optional<syntax::NodeId> functionNode(typedtree::LocalId local) const
        {
            auto const known = _functions.find(local);
            return known == _functions.end() ? std::nullopt : std::optional { known->second };
        }

        /// @return Whether a function only looks at an argument, or gives it only to a function that it is
        /// given
        ///         too, which is looked at by itself.
        [[nodiscard]] static bool onlyLooks(ResultSources const* sources, std::size_t argument)
        {
            if (sources == nullptr || sources->isUnsure || argument >= sources->parameters.size()
                || argument >= sources->stored.size())
                return false;
            auto const kept = sources->parameters[argument];
            return (kept == Kept::Never || kept == Kept::Nothing || kept == Kept::ByFunction)
                   && !sources->stored[argument].canBeStored;
        }

        /// @return Whether a use of something generic stands for one with owned values.
        [[nodiscard]] bool isForOwned(syntax::NodeId use)
        {
            auto const arguments = _file.typeArguments.find(use);
            return arguments != _file.typeArguments.end()
                   && std::ranges::any_of(arguments->second, [&](typedtree::TypeId type) {
                          return _owned.holds(type) || (_takesOpen && _open.canHold(type));
                      });
        }

        /// @return Whether a name converts to a type, as in `Port n` or `tryPort n`.
        [[nodiscard]] bool isConversion(syntax::NodeId callee) const
        {
            auto const target = _file.resolved.targets.find(callee);
            return target != _file.resolved.targets.end()
                   && (std::holds_alternative<TypeRef>(target->second)
                       || std::holds_alternative<TryRef>(target->second));
        }

        /// Reports a conversion that gives the same value with another type, which would have two owners
        /// then.
        void conversionOfOwned(SourceRange const& range)
        {
            error(range,
                  "a value with one owner cannot be converted to another type yet",
                  "write the condition where the value is used, or in its own type");
        }

        /// A generic function is passed on as a value, so nobody sees any more what it does with an owned
        /// one.
        void checkFunctionValue(syntax::Expr const& expr)
        {
            auto const target = _file.resolved.targets.find(expr.id);
            auto const type = _file.typeOf.find(expr.id);
            if (isConversion(expr.id) && type != _file.typeOf.end())
                if (auto const* const function =
                        std::get_if<typedtree::FunctionType>(&_file.types[type->second]);
                    function != nullptr && _owned.holds(function->result))
                    conversionOfOwned(expr.range);
            // `None` has type arguments, too, but gets nothing.
            if (target == _file.resolved.targets.end() || type == _file.typeOf.end() || !isForOwned(expr.id)
                || !std::holds_alternative<typedtree::FunctionType>(_file.types[type->second]))
                return;
            auto const* const sources = sourcesOf(target->second);
            auto const count = sources == nullptr ? std::size_t { 0 } : sources->parameters.size();
            auto const isFine =
                count > 0
                && std::ranges::all_of(std::views::iota(std::size_t { 0 }, count),
                                       [&](std::size_t each) { return onlyLooks(sources, each); });
            if (!isFine)
                error(expr.range,
                      "this function can keep what it gets, and the value has one owner",
                      "write a 'fun' that says what to do with each value");
        }

        /// Reports a value of another module, or of an earlier line at the prompt, that is given away here.
        /// Nobody would know there that it is gone.
        void checkForeign(syntax::Expr const& expr)
        {
            auto const target = _file.resolved.targets.find(expr.id);
            if (target == _file.resolved.targets.end() || !std::holds_alternative<ImportRef>(target->second)
                || std::holds_alternative<syntax::Call>(expr.node) || !isOwned(expr.id))
                return;
            auto const type = _file.typeOf.find(expr.id);
            if (std::holds_alternative<typedtree::FunctionType>(_file.types[type->second]))
                return;
            error(expr.range,
                  std::format("'{}' was made elsewhere, so it can only be looked at here",
                              std::get<ImportRef>(target->second).name),
                  "write a function there that does this with it");
        }

        [[nodiscard]] std::optional<LentName> nameOf(syntax::NodeId node) const
        {
            auto const target = _file.resolved.targets.find(node);
            if (target == _file.resolved.targets.end())
                return std::nullopt;
            if (auto const* const local = std::get_if<LocalRef>(&target->second))
                return local->local;
            if (auto const* const topLevel = std::get_if<TopLevelRef>(&target->second))
                return topLevel->binding;
            return std::nullopt;
        }

        /// @return Who closes the value of a name or expression; null if nobody has to.
        [[nodiscard]] OwnedKind const* kindOf(syntax::NodeId node) const
        {
            auto const type = _file.typeOf.find(node);
            return type == _file.typeOf.end() ? nullptr : _file.ownedKinds.find(_file.types[type->second]);
        }

        /// @return Whether the value of a new name is finished at its end.
        [[nodiscard]] bool endsHere(syntax::NodeId pattern, Holder const& holder) const
        {
            auto const* const kind = kindOf(pattern);
            if (kind == nullptr || (holder.isTaken && holder.depth == _closingDepth))
                return false;
            // For the types of the catalogue, `let use` says it.
            return holder.isTaken || kind->rules == FinishingRules::Ownership;
        }

        /// @return Whether something is, or holds, a value that a function of the program has to close.
        [[nodiscard]] bool holdsClosing(syntax::NodeId node)
        {
            auto const type = _file.typeOf.find(node);
            return type != _file.typeOf.end() && _closing.holds(type->second);
        }

        /// Checks that a pattern gives a name of its own to each value of a new one that has to be closed.
        void checkNames(syntax::Pattern const& pattern)
        {
            if (!holdsClosing(pattern.id))
                return;
            auto const lost = [&](SourceRange const& range) {
                error(range,
                      "a value that has to be closed gets lost here",
                      "give it a name: then it is closed at the end of that");
            };
            std::visit(core::Overloaded {
                           [&](syntax::NamePattern const& /*node*/) {
                               if (kindOf(pattern.id) == nullptr)
                                   error(
                                       pattern.range,
                                       "this holds a value that has to be closed, and nobody would do that",
                                       "take it apart at once with 'match', or give it to who takes it over");
                           },
                           [&](syntax::WildcardPattern const& /*node*/) { lost(pattern.range); },
                           [&](syntax::RecordPattern const& node) {
                               auto named = std::set<std::string_view> {};
                               for (auto const& field: node.fields)
                                   named.insert(field.name);
                               if (!_closing.otherFieldsHolding(_file.typeOf.at(pattern.id), named).empty())
                                   lost(pattern.range);
                           },
                           [&](syntax::ListPattern const& /*node*/) {},
                           [](auto const& /*node*/) {},
                       },
                       pattern.node);
            syntax::forEachChild(pattern, [&](auto const& child) {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
                    checkNames(child);
            });
        }

        /// Reports a value with one owner from an expression that does not say whose it is.
        void checkUnknown(syntax::Expr const& expr, Want want)
        {
            if (auto const member = _file.members.find(expr.id); member != _file.members.end())
            {
                checkMember(expr, member->second);
                return;
            }
            if (!canBeOwned(expr.id))
                return;
            auto const isPart = std::holds_alternative<syntax::Field>(expr.node)
                                || std::holds_alternative<syntax::Index>(expr.node);
            auto const isTarget = _file.resolved.targets.contains(expr.id);
            if (std::holds_alternative<syntax::Placeholder>(expr.node))
            {
                if (want == Want::Keep)
                    error(expr.range,
                          "'_' only looks at its value, which has one owner",
                          "write: fun (x: own …) -> …");
            }
            else if (isPart && !isTarget)
            {
                if (want == Want::Keep)
                    error(expr.range,
                          "this is a part of a value with one owner, and cannot be taken out like this",
                          "take the whole apart with 'match'");
            }
            else if (want == Want::Look && isChoice(expr))
            {
                error(expr.range,
                      "this can be one of several values with one owner",
                      "give each a name, or write the call where it is known which one it is");
            }
        }

        /// @return Whether the value of an expression is that of one of its parts.
        [[nodiscard]] static bool isChoice(syntax::Expr const& expr)
        {
            auto const* const unary = std::get_if<syntax::Unary>(&expr.node);
            auto const* const binary = std::get_if<syntax::Binary>(&expr.node);
            return std::holds_alternative<syntax::If>(expr.node)
                   || std::holds_alternative<syntax::Match>(expr.node)
                   || std::holds_alternative<syntax::Block>(expr.node)
                   || std::holds_alternative<syntax::LetIn>(expr.node)
                   || std::holds_alternative<syntax::TryWith>(expr.node)
                   || std::holds_alternative<syntax::TryFinally>(expr.node)
                   || (unary != nullptr && unary->op == syntax::UnaryOp::Propagate)
                   || (binary != nullptr && binary->op == syntax::BinaryOp::Default);
        }

        /// Checks a function that is written like a field, as in `x.f`. It can only look at the value.
        void checkMember(syntax::Expr const& expr, MemberUse const& member)
        {
            auto const* const field = std::get_if<syntax::Field>(&expr.node);
            auto const* const topLevel = std::get_if<TopLevelRef>(&member.function);
            auto const known = topLevel == nullptr ? _captured.end() : _captured.find(topLevel->binding);
            auto const usesOwned = known != _captured.end() && !known->second.empty();
            auto const isKept = field != nullptr && isOwned(field->base->id) && isForOwned(expr.id)
                                && !onlyLooks(sourcesOf(member.function), member.receiver);
            auto const type = _file.typeOf.find(expr.id);
            auto const isWaiting =
                field != nullptr && isOwned(field->base->id) && type != _file.typeOf.end()
                && std::holds_alternative<typedtree::FunctionType>(_file.types[type->second]);
            if (usesOwned || isKept || isWaiting)
                error(expr.range,
                      "with values that have one owner, a function cannot be written like a field here",
                      "write the function in front of its arguments");
        }

        /// Looks at a value that is made only to be looked at. Behind a call, its argument ends. Everywhere
        /// else, nobody closes it, which is reported.
        void checkTemporary(syntax::Expr const& expr)
        {
            auto const isMade = _file.members.contains(expr.id)
                                || std::holds_alternative<syntax::Call>(expr.node)
                                || std::holds_alternative<syntax::Binary>(expr.node)
                                || std::holds_alternative<syntax::Record>(expr.node)
                                || std::holds_alternative<syntax::Update>(expr.node)
                                || std::holds_alternative<syntax::Tuple>(expr.node)
                                || std::holds_alternative<syntax::List>(expr.node)
                                || std::holds_alternative<syntax::Comprehension>(expr.node);
            if (!isMade || !holdsClosing(expr.id))
                return;
            auto const* const kind = kindOf(expr.id);
            if (!_isInCondition && _looksAt == expr.id && kind != nullptr
                && kind->rules == FinishingRules::Ownership)
                _ends.unnamed.insert(expr.id);
            else
                error(expr.range,
                      "nobody closes this value",
                      "give it a name with 'let': then it is closed at the end of that");
        }

        /// Makes the names of a pattern known.
        /// @param like How they have their values. Its place is that of the whole value, if it has one.
        /// @param hasPlace Whether the names stand for parts of a value that has a name already.
        void define(syntax::Pattern const& pattern, Holder const& like, bool hasPlace)
        {
            auto const part = [&](syntax::Pattern const& inner, std::string step) {
                auto holder = like;
                holder.place.parts.push_back(std::move(step));
                define(inner, holder, hasPlace);
            };
            std::visit(
                core::Overloaded {
                    [&](syntax::NamePattern const& node) {
                        auto const name = nameOf(pattern.id);
                        if (!name)
                            return;
                        auto holder = like;
                        holder.canBeTaken = _takesOpen && like.holding == Holding::Owns && isOpen(pattern.id);
                        holder.isOwned =
                            isOwned(pattern.id) || holder.canBeTaken || (like.isTaken && isOpen(pattern.id));
                        // A name for a part has the region of the whole.
                        if (!hasPlace)
                            holder.region = _region;
                        // A name for a part is not a variable, even if what it is a part of is one.
                        if (hasPlace)
                            holder.canChange = false;
                        // The numbers of local names start again in each function at the top level.
                        _captured.erase(*name);
                        if (auto const* const local = std::get_if<typedtree::LocalId>(&*name))
                            _functions.erase(*local);
                        if (!hasPlace)
                            holder.place = { .name = *name, .parts = {} };
                        if (!hasPlace && holder.holding == Holding::Owns && endsHere(pattern.id, holder))
                        {
                            holder.pattern = pattern.id;
                            _ends.names.try_emplace(pattern.id, OwnerEnds::Holds::Always);
                        }
                        if (!hasPlace && holder.holding == Holding::Changes && kindOf(pattern.id) != nullptr)
                        {
                            holder.pattern = pattern.id;
                        }
                        _holders.insert_or_assign(*name, std::move(holder));
                        _texts.insert_or_assign(*name, node.name);
                        _paths.forget(*name);
                    },
                    [&](syntax::TuplePattern const& node) {
                        for (auto const& [index, each]: std::views::zip(std::views::iota(0U), node.elements))
                            part(*each, std::to_string(index));
                    },
                    [&](syntax::ConstructorPattern const& node) {
                        if (node.argument)
                            part(*node.argument, node.name);
                    },
                    [&](syntax::RecordPattern const& node) {
                        for (auto const& field: node.fields)
                            part(*field.pattern, field.name);
                    },
                    [&](syntax::ListPattern const& node) {
                        for (auto const& each: node.elements)
                            part(*each, LentPlace::Element);
                    },
                    [&](syntax::ConsPattern const& node) {
                        part(*node.head, LentPlace::Element);
                        part(*node.tail, LentPlace::Element);
                    },
                    [&](syntax::AsPattern const& node) {
                        if (!hasPlace && isOwned(pattern.id))
                            error(pattern.range,
                                  "a value with one owner can have only one name",
                                  "leave out the 'as', or what stands in front of it");
                        define(*node.pattern, like, hasPlace);
                        define(*node.name, like, hasPlace);
                    },
                    [&](syntax::OrPattern const& node) {
                        auto namesOwned = false;
                        syntax::forEachName(pattern, [&](syntax::Pattern const& each) {
                            namesOwned = namesOwned || isOwned(each.id)
                                         || ((like.isTaken || _takesOpen) && isOpen(each.id));
                        });
                        if (namesOwned)
                            error(pattern.range,
                                  "a value with one owner cannot come from one of several patterns",
                                  "write an arm for each");
                        for (auto const& each: node.alternatives)
                            define(*each, like, hasPlace);
                    },
                    [](auto const& /*node*/) {},
                },
                pattern.node);
        }

        /// Makes the names of a pattern known that takes a new value apart.
        /// @param kind Of the `let` that does so; nothing if it is something else.
        void defineOwner(syntax::Pattern const& pattern, std::optional<syntax::LetKind> kind = std::nullopt)
        {
            if (kind)
            {
                if (*kind == syntax::LetKind::Manual && holdsClosing(pattern.id))
                    error(pattern.range,
                          "this value is closed at the end of its name, unless it is handed over",
                          "write 'let' without 'manual'");
            }
            checkNames(pattern);
            define(pattern,
                   { .holding = Holding::Owns,
                     .place = {},
                     .depth = _depth,
                     .canChange = kind == syntax::LetKind::Mutable,
                     .isLet = kind.has_value() },
                   false);
        }

        /// Makes the names of a pattern known that looks into a value with a name.
        void defineParts(syntax::Pattern const& pattern, Place const& whole)
        {
            auto holder = whole.holder != nullptr ? *whole.holder : Holder {};
            holder.place = whole.place;
            define(pattern, holder, true);
        }

        /// @return Whether a type is a record that a program declares.
        [[nodiscard]] bool isRecord(typedtree::Type const& type) const
        {
            auto const* const named = std::get_if<typedtree::NamedType>(&type);
            if (named == nullptr)
                return false;
            auto const isIt = [](TypeParts const& parts) {
                return std::holds_alternative<std::vector<TypePart>>(parts.definition);
            };
            if (named->module.empty())
            {
                auto const own = _file.declared.find(named->name);
                return own != _file.declared.end() && isIt(own->second);
            }
            return std::ranges::any_of(reachableModules(_input.imported), [&](ModuleInterface const* module) {
                auto const known = module->types.find(named->name);
                return module->name == named->module && known != module->types.end() && known->second.parts
                       && isIt(*known->second.parts);
            });
        }

        /// @return Whether a program may write to a place: each step to it is a field with `mut`.
        [[nodiscard]] bool canChangePart(syntax::Expr const& whole) const
        {
            auto const& expr = withoutParens(whole);
            auto const* const field = std::get_if<syntax::Field>(&expr.node);
            if (field == nullptr || _file.resolved.targets.contains(expr.id))
                return !std::holds_alternative<syntax::Index>(expr.node);
            auto const type = _file.typeOf.find(field->base->id);
            auto const* const named = type == _file.typeOf.end()
                                          ? nullptr
                                          : std::get_if<typedtree::NamedType>(&_file.types[type->second]);
            return named != nullptr && _changing.canChange(*named, field->name)
                   && canChangePart(*field->base);
        }

        /// @return What stands in front of all fields and indices of an expression.
        [[nodiscard]] syntax::Expr const& rootOf(syntax::Expr const& whole) const
        {
            auto const* expr = &withoutParens(whole);
            while (!_file.resolved.targets.contains(expr->id) && !_file.members.contains(expr->id))
                if (auto const* const field = std::get_if<syntax::Field>(&expr->node))
                    expr = &withoutParens(*field->base);
                else if (auto const* const index = std::get_if<syntax::Index>(&expr->node))
                    expr = &withoutParens(*index->base);
                else
                    break;
            return *expr;
        }

        /// @return What an expression names; nothing if it computes something.
        [[nodiscard]] std::optional<Place> placeOf(syntax::Expr const& whole)
        {
            auto const& expr = withoutParens(whole);
            if (auto const* const index = std::get_if<syntax::Index>(&expr.node))
            {
                auto place = placeOf(*index->base);
                if (place)
                {
                    place->place.parts.emplace_back(LentPlace::Element);
                    place->indices.push_back(index->index.get());
                }
                return place;
            }
            auto const* const field = std::get_if<syntax::Field>(&expr.node);
            if (field != nullptr && !_file.resolved.targets.contains(expr.id))
            {
                if (_file.members.contains(expr.id) || field->access != syntax::FieldAccess::Direct)
                    return std::nullopt;
                // The parts of a tuple or union have several names.
                auto const base = _file.typeOf.find(field->base->id);
                if (base == _file.typeOf.end() || !isRecord(_file.types[base->second]))
                    return std::nullopt;
                auto place = placeOf(*field->base);
                if (place)
                    place->place.parts.push_back(field->name);
                return place;
            }
            auto const name = nameOf(expr.id);
            if (!name)
                return std::nullopt;
            auto const known = _holders.find(*name);
            if (known == _holders.end())
                return Place { .place = { .name = *name, .parts = {} }, .holder = nullptr, .indices = {} };
            return Place { .place = known->second.place, .holder = &known->second, .indices = {} };
        }

        void lookAtIndices(Place const& place)
        {
            for (auto const* const index: place.indices)
                through(*index, Want::Look);
        }

        /// Notes that a name that would finish its value does not have it any more.
        void noteHandOver(syntax::Expr const& expr, Place const& place)
        {
            if (!place.holder->pattern)
                return;
            if (!place.place.parts.empty())
            {
                error(expr.range,
                      std::format("'{}' is a part of a value that is closed as a whole", textOf(place.place)),
                      "take the whole apart with 'let { … } = …', which only its own file can do");
                return;
            }
            _ends.handedOver.insert_or_assign(expr.id, *place.holder->pattern);
            _ends.names.insert_or_assign(*place.holder->pattern, OwnerEnds::Holds::Maybe);
        }

        /// Hands over what is at a place.
        void handOver(syntax::Expr const& expr, Place const& place)
        {
            auto const name = textOf(place.place);
            auto const* const holder = place.holder;
            if (holder == nullptr || holder->depth != _depth)
            {
                error(expr.range,
                      std::format("'{}' is from outside of this function, which can run more than once, so "
                                  "it cannot be "
                                  "handed over here",
                                  name),
                      "give it to the function as a parameter with 'own'");
            }
            else if (holder->holding != Holding::Owns)
            {
                error(expr.range,
                      std::format("'{}' is only lent to this function, so it cannot keep it or give it on",
                                  name),
                      "write 'own' in front of the type of the parameter");
            }
            else if (holder->region < _region)
            {
                error(expr.range,
                      std::format("'{}' cannot be handed over in a 'finally' or in the condition of an arm",
                                  name),
                      "do it in front of that, or behind it");
            }
            else if (holder->isClosing && !_isTakenApart)
            {
                error(expr.range,
                      std::format("'{}' is what this function closes, so nobody else can have it", name),
                      "take it apart with 'let { … } = …'");
            }
            else if (_depth == 0 && std::holds_alternative<typedtree::BindingId>(place.place.name)
                     && _file.resolved.kind != typedtree::FileKind::Script)
            {
                error(expr.range,
                      std::format("'{}' can still be used later, so it cannot be handed over", name),
                      "make the value in the same expression, or do all of it in a function");
            }
            else if (std::ranges::contains(place.place.parts, LentPlace::Element))
            {
                error(expr.range,
                      std::format("'{}' is one of several, and cannot be taken out here", name),
                      "take the whole apart with 'match', or hand over the whole");
            }
            else if (auto const conflict = _paths.take(place.place, expr.range))
            {
                report(conflict, expr);
            }
            else
            {
                for (auto& each: _cleanups)
                    std::ignore = each.take(place.place, expr.range);
                noteHandOver(expr, place);
            }
        }

        // }}}
        // {{{ Ways

        /// Runs several parts of which the program takes one, and joins the ways at their ends.
        class Ways
        {
          public:
            explicit Ways(LendingPaths& paths): _paths { paths }, _start { paths }, _end { paths }
            {
                _end.leave();
            }

            /// Begins another way from the start.
            void begin() { _paths = _start; }

            /// Ends the current way.
            void end() { std::ignore = _end.join(_paths); }

            /// Goes on behind all of them.
            void finish() { _paths = _end; }

          private:
            LendingPaths& _paths;
            LendingPaths _start;
            LendingPaths _end;
        };

        void maybe(auto const& part)
        {
            auto ways = Ways { _paths };
            ways.end();
            part();
            ways.end();
            ways.finish();
        }

        /// A `?` or a command can leave here.
        /// @param range Where that is.
        void canFail(SourceRange const& range)
        {
            if (_isOnItsWay)
                error(range,
                      "if this leaves the function, nobody closes the value that is handed over in the same "
                      "expression",
                      "put this into a 'let' in front of it");
            if (!_failures.empty())
                std::ignore = _failures.back().join(_paths);
        }

        /// A `break` or `continue` leaves the round here.
        /// @param range Where that is.
        void leavesRound(SourceRange const& range)
        {
            if (_isOnItsWay)
                error(range,
                      "if this leaves the round, nobody closes the value that is handed over in the same "
                      "expression",
                      "put this into a 'let' in front of it");
        }

        /// The ways that leave a loop, or go on with its next round.
        struct Loop
        {
            LendingPaths broken;
            LendingPaths continued;
        };

        void loop(auto const& head, auto const& body)
        {
            auto nowhere = _paths;
            nowhere.leave();
            auto start = _paths;
            auto after = nowhere;
            for (auto isChanged = true; isChanged;)
            {
                _paths = start;
                head();
                after = _paths;
                _loops.push_back({ .broken = nowhere, .continued = nowhere });
                body();
                auto const ends = std::move(_loops.back());
                _loops.pop_back();
                std::ignore = after.join(ends.broken);
                // What is gone only gets more, and there are only so many names.
                auto const isMore = start.join(_paths);
                isChanged = start.join(ends.continued) || isMore;
            }
            _paths = after;
        }

        /// @return Whether a function takes a value whose type is a variable, so that it can have one owner.
        /// One that changes such a value cannot be called with one, see apply(). The elements of a buffer
        /// have none.
        [[nodiscard]] bool canGetOwned(syntax::Parameter const& parameter)
        {
            auto const type = _file.typeOf.find(parameter.pattern->id);
            auto const* const named = type == _file.typeOf.end()
                                          ? nullptr
                                          : std::get_if<typedtree::NamedType>(&_file.types[type->second]);
            return parameter.passing == Passing::Take && isOpen(parameter.pattern->id)
                   && (named == nullptr || named->module != BuiltinModule);
        }

        /// @return How a parameter has its value.
        [[nodiscard]] static Holding holdingOf(Passing passing)
        {
            switch (passing)
            {
                case Passing::Take: return Holding::Owns;
                case Passing::Change: return Holding::Changes;
                case Passing::Look: break;
            }
            return Holding::Looks;
        }

        /// Looks at a function, which runs later, or more than once.
        /// @return What it uses from outside.
        Captures function(std::span<syntax::Parameter const> parameters, auto const& body)
        {
            auto const before = _paths;
            auto const loops = std::exchange(_loops, {});
            auto const failures = std::exchange(_failures, {});
            auto const cleanups = std::exchange(_cleanups, {});
            auto const isOnItsWay = std::exchange(_isOnItsWay, false);
            ++_depth;
            _inside.emplace_back();
            auto const region = std::exchange(_region, 0);
            auto const aliased = std::exchange(_aliased, {});
            auto const takesOpen = _takesOpen;
            for (auto const& each: parameters)
                _takesOpen = _takesOpen || canGetOwned(each);
            for (auto const& each: parameters)
            {
                auto const isClosing = each.passing == Passing::Take && _depth == _closingDepth;
                auto const isName = std::holds_alternative<syntax::NamePattern>(each.pattern->node);
                if (!isName
                    && (each.passing == Passing::Change
                        || (each.passing == Passing::Take && holdsClosing(each.pattern->id))))
                    error(each.pattern->range,
                          "this parameter needs one name for the whole value",
                          "take it apart in the function");
                else if (each.passing == Passing::Take && !isClosing)
                    checkNames(*each.pattern);
                auto const holding = holdingOf(each.passing);
                define(*each.pattern,
                       { .holding = holding,
                         .place = {},
                         .depth = _depth,
                         .canChange = holding == Holding::Changes,
                         .isTaken = holding == Holding::Owns,
                         .isClosing = isClosing },
                       false);
            }
            body();
            --_depth;
            _region = region;
            _aliased = aliased;
            _takesOpen = takesOpen;
            _cleanups = cleanups;
            _isOnItsWay = isOnItsWay;
            _failures = failures;
            _loops = loops;
            _paths = before;
            auto captures = std::move(_inside.back());
            _inside.pop_back();
            // What is from outside of the function around this one, too, that one uses as well.
            for (auto const& [place, use]: captures)
                if (auto const holder = _holders.find(place.name); holder != _holders.end())
                    noteUse({ .place = place, .holder = &holder->second, .indices = {} }, use);
            return captures;
        }

        // }}}
        // {{{ Expressions

        [[nodiscard]] std::optional<Application> applicationOf(syntax::Expr const& whole) const
        {
            // A call in parentheses is made by itself, before its result gets more arguments.
            auto const partOf = [&](syntax::Expr const& function) {
                return std::holds_alternative<syntax::Paren>(function.node) ? std::nullopt
                                                                            : applicationOf(function);
            };
            auto const& expr = withoutParens(whole);
            if (auto const* const call = std::get_if<syntax::Call>(&expr.node))
            {
                auto inner = partOf(*call->callee);
                auto result =
                    inner ? *std::move(inner)
                          : Application { .callee = call->callee.get(), .arguments = {}, .order = {} };
                for (auto const& argument: call->arguments)
                {
                    result.order.push_back(result.arguments.size());
                    result.arguments.push_back(argument.get());
                }
                return result;
            }
            auto const* const binary = std::get_if<syntax::Binary>(&expr.node);
            if (binary == nullptr || binary->op != syntax::BinaryOp::Pipe)
                return std::nullopt;
            auto inner = partOf(*binary->right);
            auto result = inner ? *std::move(inner)
                                : Application { .callee = binary->right.get(), .arguments = {}, .order = {} };
            // What stands in front of a `|>` is computed first.
            result.order.insert(result.order.begin(), result.arguments.size());
            result.isPiped = true;
            result.arguments.push_back(binary->left.get());
            return result;
        }

        /// Checks that an owned value is only looked at by the function that it is lent to.
        /// @param argument The value.
        /// @param isLookedAt Whether the function itself only looks.
        void checkLoan(syntax::Expr const& argument, bool isLookedAt)
        {
            if (!isLookedAt)
                error(argument.range,
                      "the function can keep this value, which has one owner",
                      "take the value apart yourself, or use a function that only looks at it");
        }

        /// @param sources What is known about the function; null if that is nothing.
        /// @return Whether a call gives fewer arguments than the function needs, as far as one knows.
        [[nodiscard]] bool isPartial(Application const& application,
                                     syntax::Expr const& whole,
                                     ResultSources const* sources) const
        {
            auto const type = _file.typeOf.find(whole.id);
            return type != _file.typeOf.end()
                   && std::holds_alternative<typedtree::FunctionType>(_file.types[type->second])
                   && (sources == nullptr || sources->parameters.empty()
                       || application.arguments.size() < sources->parameters.size());
        }

        /// A call without all arguments keeps those that it has, and can be used any number of times.
        void checkPartial(SourceRange const& range)
        {
            error(range,
                  "this waits for one more argument, and until then it would keep the value",
                  "give all arguments, or write a 'fun' with the whole call");
        }

        /// @param whole The expression with the call.
        void apply(Application const& application, syntax::Expr const& whole)
        {
            auto const& callee = withoutParens(*application.callee);
            auto const loans = _paths.loans();
            auto const outside = _isOnItsWay;
            auto const isCase = caseOf(_file, callee) != nullptr;
            auto const function = _file.resolved.targets.find(callee.id);
            auto const* const sources =
                function == _file.resolved.targets.end() ? nullptr : sourcesOf(function->second);
            auto const isWaiting = !isCase && isPartial(application, whole, sources);
            auto used = std::optional<decltype(LentPlace::name)> {}; // A function with a name
            auto const lookAtCallee = [&] {
                // What a function with a name does with its arguments is looked at below.
                if (!isCase && !std::holds_alternative<syntax::Name>(callee.node)
                    && function == _file.resolved.targets.end())
                {
                    through(callee, Want::Look);
                }
                else if (auto const place = placeOf(callee))
                {
                    report(_paths.look(place->place), callee);
                    noteUse(*place, LentFor::Looking);
                    if (isWaiting)
                        checkKept(whole, capturesOf(place->place));
                    used = place->place.name;
                }
                // Nobody sees any more what it does with the arguments that are still missing.
                if (isWaiting)
                    checkFunctionValue(callee);
                else if (auto const result = _file.typeOf.find(whole.id);
                         !isCase && result != _file.typeOf.end() && isForOwned(callee.id)
                         && _code.canHold(result->second))
                    error(
                        callee.range,
                        "nobody sees what the function that this gives does with a value that has one owner",
                        "call the function that you need by its name");
            };
            auto const reserved = _reserved.size();
            for (auto const* const argument: application.arguments)
                if (auto const* const paren = std::get_if<syntax::Paren>(&argument->node);
                    paren != nullptr && paren->lending)
                    if (auto const place = placeOf(*paren->inner))
                        _reserved.push_back({ .argument = argument, .place = place->place });
            if (isConversion(callee.id) && isOwned(whole.id)
                && std::ranges::any_of(application.arguments,
                                       [&](syntax::Expr const* each) { return isOwned(each->id); }))
                conversionOfOwned(whole.range);
            auto const isGeneric = !isCase && isForOwned(callee.id);
            auto const modes = _file.passing.find(callee.id);
            // The function starts when all arguments are there. So the others can still look at what it
            // changes.
            auto lent = std::vector<syntax::Expr const*> {};
            if (!application.isPiped)
                lookAtCallee();
            for (auto const index: application.order)
            {
                auto const* const argument = application.arguments[index];
                auto const hasMode = modes != _file.passing.end() && index < modes->second.size();
                auto const written = hasMode ? modes->second[index] : Passing::Look;
                auto const mode = isCase ? Passing::Take : written;
                if (mode == Passing::Change && isForOwned(callee.id))
                    error(argument->range,
                          "a function that knows nothing about this value could give it to two owners",
                          "write a function for this type");
                else if (mode == Passing::Take && !isCase && isForOwned(callee.id)
                         && holdsClosing(argument->id))
                    error(argument->range,
                          "a function that knows nothing about this value cannot close it",
                          "write a function for this type");
                auto const isKeeping = isOwned(argument->id) || mode == Passing::Change;
                if (isWaiting && isKeeping)
                    checkPartial(argument->range);
                else if (mode == Passing::Look && canBeOwned(argument->id))
                    checkLoan(*argument, !isGeneric || onlyLooks(sources, index));
                auto const stays = !isWaiting && staysInCall(sources, index, whole);
                if (mode == Passing::Change)
                {
                    lent.push_back(argument);
                }
                else if (!giveFunction(*argument, stays))
                {
                    if (mode == Passing::Look && !isWaiting)
                        _looksAt = withoutParens(*argument).id;
                    give(*argument, mode);
                }
                if (application.isPiped && index == application.order.front())
                    lookAtCallee();
            }
            // Only now, since the functions in the arguments have returned: `add (next ())` is right if both
            // change the same variable.
            if (used)
                lendCaptures(*used, callee.range);
            for (auto const* const argument: lent)
                give(*argument, Passing::Change);
            _reserved.resize(reserved);
            _paths.end(loans);
            _isOnItsWay = outside;
            auto const target = _file.resolved.targets.find(callee.id);
            if (target == _file.resolved.targets.end())
                return;
            if (auto const* const builtin = std::get_if<BuiltinRef>(&target->second);
                builtin != nullptr && builtin->name == "exit")
                _paths.leave();
        }

        /// Notes that the functions around this place use something from outside.
        void noteUse(Place const& place, LentFor use)
        {
            auto const* const holder = place.holder;
            if (holder == nullptr || holder->depth >= _depth || _inside.empty()
                || (!holder->isOwned && !holder->canChange))
                return;
            auto const known = _inside.back().try_emplace(place.place, use).first;
            known->second = std::max(known->second, use);
        }

        /// @return What a function with a name uses from outside; none if it is no function.
        [[nodiscard]] Captures capturesOf(LentPlace const& place) const
        {
            auto const known = _captured.find(place.name);
            return known == _captured.end() || !place.parts.empty() ? Captures {} : known->second;
        }

        /// @return What happened to a place that a function uses, behind "which".
        [[nodiscard]] static std::string whyNot(LendingConflict const& conflict)
        {
            using enum LendingConflict::Kind;
            switch (conflict.kind)
            {
                case Gone: return std::format("was handed over in line {}", conflict.earlier.line);
                case LentToLook: return "the same call looks at";
                case LentToChange: return "the same call lends for a change";
            }
            std::unreachable();
        }

        /// Lends what a function uses to a call, until that returns.
        void lend(Captures const& captures, SourceRange const& range)
        {
            for (auto const& [place, use]: captures)
            {
                if (use == LentFor::Changing)
                    checkChange(place, range, nullptr);
                if (auto const conflict = _paths.lend(place, use, range))
                    error(range,
                          std::format("this function uses '{}', which {}", textOf(place), whyNot(*conflict)),
                          "give the function what it needs as a parameter");
                if (auto const holder = _holders.find(place.name); holder != _holders.end())
                    noteUse({ .place = place, .holder = &holder->second, .indices = {} }, use);
            }
        }

        void lendCaptures(LentName const& name, SourceRange const& range)
        {
            if (auto const known = _captured.find(name); known != _captured.end())
                lend(known->second, range);
        }

        /// Reports a function that is stored or given out, so that it can run when a value that it uses has
        /// ended.
        void checkKept(syntax::Expr const& expr, Captures const& captures)
        {
            auto const isOwnedPlace = [&](LentPlace const& place) {
                auto const holder = _holders.find(place.name);
                return holder != _holders.end() && holder->second.isOwned;
            };
            auto const kept = std::ranges::find_if(captures | std::views::keys, isOwnedPlace);
            if (kept != std::ranges::end(captures | std::views::keys))
                error(
                    expr.range,
                    std::format("this uses '{}', and can still be there when that has ended", textOf(*kept)),
                    "give it directly to a function that only calls it, or give it the value as a parameter");
            // A call that lends such a name has to see who else changes it.
            for (auto const& [place, use]: captures)
                if (use == LentFor::Changing && _lent.contains(place.name))
                    error(expr.range,
                          std::format("this changes '{}', which the program also lends for a change",
                                      textOf(place)),
                          "call the function directly, or give it the value as a parameter with 'mut'");
        }

        /// Gives a function that is written or named here to a call, which lends what it uses.
        /// @param staysInCall Whether the called function does not keep it.
        /// @return Whether it is one.
        bool giveFunction(syntax::Expr const& argument, bool staysInCall)
        {
            auto const& expr = withoutParens(argument);
            auto const place = placeOf(expr);
            auto captures = std::optional<Captures> {};
            if (auto const* const lambda = std::get_if<syntax::Lambda>(&expr.node))
                captures = function(lambda->parameters, [&] { throughBody(lambda->clauses, *lambda->body); });
            else if (auto const* const short_ = std::get_if<syntax::PlaceholderLambda>(&expr.node))
                captures = function({}, [&] { through(*short_->body, Want::Keep); });
            else if (place && place->place.parts.empty() && _captured.contains(place->place.name))
                captures = capturesOf(place->place);
            if (!captures)
                return false;
            if (place)
                checkFunctionValue(expr);
            if (!staysInCall)
                checkKept(expr, *captures);
            lend(*captures, expr.range);
            return true;
        }

        /// @return Whether a function that a call gets is not there any more when the call has returned.
        [[nodiscard]] bool staysInCall(ResultSources const* sources,
                                       std::size_t argument,
                                       syntax::Expr const& whole)
        {
            if (onlyLooks(sources, argument))
                return true;
            // Whose the result is does not matter here, but whether a function can be in it.
            if (sources == nullptr || argument >= sources->stored.size()
                || sources->stored[argument].canBeStored)
                return false;
            auto const type = _file.typeOf.find(whole.id);
            return type != _file.typeOf.end() && !_code.canHold(type->second);
        }

        /// Reports a change of something that has another name here, or that the same call lends for a
        /// change: its value is taken in front of all arguments.
        /// @param argument The argument that the change is for; null for an assignment.
        void checkChange(LentPlace const& place, SourceRange const& range, syntax::Expr const* argument)
        {
            // Another file, or a later line of the prompt, can call a function of this one while the call
            // runs, and nothing says that it changes this.
            if (argument != nullptr && _file.resolved.kind != typedtree::FileKind::Script
                && std::holds_alternative<typedtree::BindingId>(place.name))
                error(range,
                      std::format("others can use '{}' at the same time, so it cannot be lent for a change",
                                  textOf(place)),
                      "have the value in a function, and give it to others as a parameter with 'mut'");
            if (std::ranges::any_of(_aliased, [&](LentPlace const& each) { return each.overlaps(place); }))
                error(range,
                      std::format("'{}' cannot be changed while a pattern has names for it", textOf(place)),
                      "change it behind the 'match' or 'for'");
            if (std::ranges::any_of(_reserved, [&](Reserved const& each) {
                    return each.argument != argument && each.place.overlaps(place);
                }))
                error(range,
                      std::format("nothing else can use '{}' while the same call lends it for a change",
                                  textOf(place)),
                      "put this into a 'let' in front of the call");
        }

        /// Goes through a condition or a measure. It only looks at values, and nothing closes a new one in
        /// it.
        void condition(syntax::Expr const& expr)
        {
            auto const outside = std::exchange(_isInCondition, true);
            through(expr, Want::Look);
            _isInCondition = outside;
        }

        /// Goes through the `old …` in a condition, which is computed when the function starts.
        void oldValuesIn(syntax::Expr const& expr)
        {
            if (auto const* const value = valueOfOld(expr))
            {
                condition(*value);
                if (canBeOwned(value->id))
                    error(expr.range,
                          "'old' does not copy a value with one owner, so this is what it has become",
                          "write what is needed of it, as in: old (Buffer.length b)");
                return;
            }
            std::visit(
                [&](auto const& node) {
                    syntax::forEachChild(node, [&](auto const& child) {
                        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Expr>)
                            oldValuesIn(child);
                    });
                },
                expr.node);
        }

        /// @return The value in `old value`, or null if an expression is something else.
        [[nodiscard]] syntax::Expr const* valueOfOld(syntax::Expr const& expr) const
        {
            auto const application = applicationOf(withoutParens(expr));
            if (!application || application->arguments.size() != 1)
                return nullptr;
            auto const target = _file.resolved.targets.find(withoutParens(*application->callee).id);
            auto const* const builtin = target == _file.resolved.targets.end()
                                            ? nullptr
                                            : std::get_if<typedtree::BuiltinRef>(&target->second);
            return builtin != nullptr && builtin->name == OldValue ? application->arguments.front() : nullptr;
        }

        /// Goes through the body of a function and its conditions, in the order in which they are computed.
        void throughBody(syntax::Clauses const& clauses, syntax::Expr const& body)
        {
            for (auto const& each: clauses.conditions)
                if (each.kind == syntax::ClauseKind::Ensures)
                    oldValuesIn(*each.condition);
                else
                    condition(*each.condition);
            through(body, Want::Keep);
            for (auto const& each: clauses.conditions)
                if (each.kind == syntax::ClauseKind::Ensures)
                    condition(*each.condition);
        }

        /// Gives an argument to a function.
        void give(syntax::Expr const& argument, Passing passing)
        {
            if (_isInCondition
                && (passing == Passing::Change || (passing == Passing::Take && canBeOwned(argument.id))))
            {
                error(argument.range,
                      "a condition only looks at values, and cannot change them or hand them over",
                      "put the call in front of it, and give its result a name");
                return;
            }
            auto const* const paren = std::get_if<syntax::Paren>(&argument.node);
            auto const isLent = paren != nullptr && paren->lending.has_value();
            if (isLent && passing != Passing::Change)
            {
                error(argument.range, "the function does not change this argument", "leave out the 'mut'");
                return;
            }
            if (!isLent && passing == Passing::Change)
            {
                error(argument.range,
                      "the function changes this argument",
                      "write (mut x), so that one can see it here too");
                return;
            }
            if (passing == Passing::Take)
            {
                throughPart(argument, Want::Keep);
                return;
            }
            auto const& expr = isLent ? *paren->inner : argument;
            auto const place = placeOf(expr);
            if (!place)
            {
                if (isLent)
                    error(expr.range,
                          "this cannot be lent for a change",
                          "only a 'let mut', a parameter with 'mut', and their fields with 'mut' can");
                through(expr, Want::Look);
                // A part of something with a name: then all of that is in use.
                if (auto const whole = placeOf(rootOf(expr)); whole && canBeOwned(expr.id))
                    report(_paths.lend(whole->place, LentFor::Looking, expr.range), expr);
                return;
            }
            lookAtIndices(*place);
            if (isLent)
                checkChange(place->place, expr.range, &argument);
            noteUse(*place, isLent ? LentFor::Changing : LentFor::Looking);
            if (isLent && (place->holder == nullptr || !place->holder->canChange || !canChangePart(expr)))
                error(expr.range,
                      std::format("'{}' cannot be changed", textOf(place->place)),
                      "only a 'let mut', a parameter with 'mut', and their fields with 'mut' can be lent for "
                      "that");
            else if (!isLent && !canBeOwned(expr.id))
                // The function gets the value that is there now, whatever happens to the variable.
                report(_paths.look(place->place), expr);
            else
                report(_paths.lend(place->place, isLent ? LentFor::Changing : LentFor::Looking, expr.range),
                       expr);
        }

        void assign(syntax::Expr const& whole, syntax::Binary const& node)
        {
            through(*node.right, Want::Keep);
            auto const place = placeOf(*node.left);
            if (!place)
            {
                if (isOwned(node.left->id))
                    error(node.left->range,
                          "this value with one owner was made elsewhere, so it can only be looked at here",
                          "write a function there that changes it");
                through(*node.left, Want::Look);
                return;
            }
            lookAtIndices(*place);
            checkChange(place->place, node.left->range, nullptr);
            if (_file.resolved.kind != typedtree::FileKind::Script && isOwned(node.left->id)
                && std::holds_alternative<typedtree::BindingId>(place->place.name))
                error(node.left->range,
                      std::format(
                          "others can use '{}' at the same time, and it has one owner, so it cannot change",
                          textOf(place->place)),
                      "have the value in a function, and give it to others as a parameter with 'mut'");
            report(_paths.put(place->place), *node.left);
            noteUse(*place, LentFor::Changing);
            if (place->holder != nullptr && place->holder->pattern && place->place.parts.empty())
                _ends.replaced.insert_or_assign(whole.id, *place->holder->pattern);
            else if (holdsClosing(node.left->id))
                error(node.left->range,
                      std::format("the value that '{}' has now has to be closed first", textOf(place->place)),
                      "give the field to a function that has a 'mut' parameter and assigns to that");
        }

        /// @return Whether a pattern has a name for something that has to be closed.
        [[nodiscard]] bool holdsNamesToClose(syntax::Pattern const& pattern)
        {
            auto isFound = false;
            syntax::forEachName(
                pattern, [&](syntax::Pattern const& name) { isFound = isFound || holdsClosing(name.id); });
            return isFound;
        }

        /// @param isNew Whether the arms take a new value apart.
        void throughArms(std::span<syntax::Arm const> arms, Want want, bool isNew, auto const& defineNames)
        {
            auto ways = Ways { _paths };
            for (auto const& arm: arms)
            {
                ways.begin();
                defineNames(*arm.pattern);
                if (arm.guard)
                {
                    if (isNew && holdsNamesToClose(*arm.pattern))
                        error(arm.guard->range,
                              "if this fails, nobody closes what the pattern has taken out",
                              "test it in the arm, with 'if'");
                    ++_region;
                    through(*arm.guard, Want::Look);
                    --_region;
                }
                through(*arm.body, want);
                ways.end();
            }
            ways.finish();
        }

        void through(syntax::Match const& node, Want want)
        {
            auto place = placeOf(*node.subject);
            auto const aliased = _aliased.size();
            if (place && place->holder != nullptr && place->holder->isClosing && place->place.parts.empty()
                && hasPartsToClose(node.subject->id))
            {
                // The function behind a `closed by` takes its value apart, so the arms own the parts.
                _isTakenApart = true;
                through(*node.subject, Want::Keep);
                _isTakenApart = false;
                place.reset();
                for (auto const& arm: node.arms)
                    if (std::holds_alternative<syntax::NamePattern>(arm.pattern->node))
                        error(arm.pattern->range,
                              "this function closes the value, so it cannot give it another name",
                              "name what is in it");
            }
            else if (place)
            {
                lookAtIndices(*place);
                // Only what has one owner changes in its place. All others keep the value that they have.
                if (hasOneOwner(node.subject->id, *place))
                    _aliased.push_back(place->place);
                report(_paths.look(place->place), *node.subject);
                noteUse(*place, LentFor::Looking);
            }
            else
            {
                through(*node.subject, Want::Keep);
            }
            throughArms(node.arms, want, !place, [&](syntax::Pattern const& pattern) {
                if (place)
                    defineParts(pattern, *place);
                else
                    defineOwner(pattern);
            });
            _aliased.resize(aliased);
        }

        void through(syntax::If const& node, Want want)
        {
            auto end = _paths;
            end.leave();
            for (auto const& branch: node.branches)
            {
                through(*branch.condition, Want::Look);
                auto const otherwise = _paths;
                through(*branch.body, want);
                std::ignore = end.join(_paths);
                _paths = otherwise;
            }
            if (node.otherwise)
                through(*node.otherwise, want);
            std::ignore = _paths.join(end);
        }

        void through(syntax::TryWith const& node, Want want)
        {
            auto failed = _paths;
            failed.leave();
            _failures.push_back(std::move(failed));
            through(*node.body, want);
            failed = std::move(_failures.back());
            _failures.pop_back();
            auto after = std::exchange(_paths, failed);
            throughArms(node.arms, want, true, [&](syntax::Pattern const& pattern) { defineOwner(pattern); });
            std::ignore = after.join(_paths);
            _paths = std::move(after);
        }

        void through(syntax::TryFinally const& node, Want want)
        {
            // It runs behind each way out of the body, so it can only use what none of them has handed over.
            _cleanups.push_back(_paths);
            through(*node.body, want);
            auto after = std::exchange(_paths, std::move(_cleanups.back()));
            _cleanups.pop_back();
            // Those around it would not learn that something is gone.
            ++_region;
            through(*node.cleanup, Want::Look);
            --_region;
            _paths = std::move(after);
        }

        /// One round for each element of a list.
        void throughRounds(syntax::Expr const& source, syntax::Pattern const& pattern, auto const& body)
        {
            auto const place = placeOf(source);
            if (place)
            {
                lookAtIndices(*place);
                report(_paths.look(place->place), source);
                noteUse(*place, LentFor::Looking);
            }
            else
            {
                through(source, Want::Keep);
                if (holdsClosing(source.id))
                    error(source.range,
                          "a loop cannot close what it takes out of a new list, if it ends early",
                          "go over the list with a function that calls itself, and takes it apart with "
                          "'match'");
            }
            auto const aliased = _aliased.size();
            if (place && hasOneOwner(source.id, *place))
                _aliased.push_back(place->place);
            loop([] {},
                 [&] {
                     if (place)
                     {
                         auto element = *place;
                         element.place.parts.emplace_back(LentPlace::Element);
                         defineParts(pattern, element);
                     }
                     else
                     {
                         defineOwner(pattern);
                     }
                     body();
                 });
            _aliased.resize(aliased);
        }

        void throughGenerators(syntax::Comprehension const& node, std::size_t next)
        {
            if (next == node.generators.size())
            {
                through(*node.body, Want::Keep);
                return;
            }
            auto const& generator = node.generators[next];
            throughRounds(*generator.source, *generator.pattern, [&] {
                if (generator.guard)
                    through(*generator.guard, Want::Look);
                throughGenerators(node, next + 1);
            });
        }

        /// Checks a function of a chain with `>>` or `<<`. Its arguments are used each time that the chain
        /// runs.
        void checkStage(syntax::Expr const& stage)
        {
            auto const application = applicationOf(stage);
            if (!application)
                return;
            auto const modes = _file.passing.find(withoutParens(*application->callee).id);
            auto const hasModes =
                modes != _file.passing.end()
                && std::ranges::any_of(modes->second, [](Passing mode) { return mode != Passing::Look; });
            if (hasModes || std::ranges::any_of(application->arguments, [&](syntax::Expr const* argument) {
                    return isOwned(argument->id);
                }))
                error(stage.range,
                      "a chain of functions can run more than once, so it cannot have a value with one owner",
                      "write a 'fun' with the calls");
        }

        /// @return Whether the `Error` of a result can hold something that has to be closed.
        [[nodiscard]] bool losesError(syntax::NodeId node)
        {
            auto const type = _file.typeOf.find(node);
            auto const* const result = type == _file.typeOf.end()
                                           ? nullptr
                                           : std::get_if<typedtree::ResultType>(&_file.types[type->second]);
            return result != nullptr && _closing.holds(result->error);
        }

        void through(syntax::Binary const& node, Want /*want*/)
        {
            using enum syntax::BinaryOp;
            switch (node.op)
            {
                case Assign: break; // See through() for all expressions.
                case And:
                case Or:
                    through(*node.left, Want::Look);
                    maybe([&] { through(*node.right, Want::Look); });
                    break;
                case Default:
                    if (losesError(node.left->id))
                        error(node.left->range,
                              "the 'Error' of this can hold a value that has to be closed, and it gets lost "
                              "here",
                              "write a 'match' with an arm for the 'Error'");
                    through(*node.left, Want::Keep);
                    maybe([&] { through(*node.right, Want::Keep); });
                    break;
                case ComposeForward:
                case ComposeBackward:
                    checkStage(*node.left);
                    checkStage(*node.right);
                    [[fallthrough]];
                case Cons:
                case Append:
                    parts([&] {
                        throughPart(*node.left, Want::Keep);
                        throughPart(*node.right, Want::Keep);
                    });
                    break;
                default:
                    through(*node.left, Want::Look);
                    through(*node.right, Want::Look);
                    break;
            }
        }

        template <typename Node>
        static constexpr bool StoresItsParts =
            std::is_same_v<Node, syntax::Tuple> || std::is_same_v<Node, syntax::List>
            || std::is_same_v<Node, syntax::Record>;

        /// Goes through an expression.
        void through(syntax::Expr const& whole, Want want)
        {
            auto const& expr = withoutParens(whole);
            if (auto const place = placeOf(expr))
            {
                lookAtIndices(*place);
                if (want == Want::Keep && hasOneOwner(expr.id, *place))
                    handOver(expr, *place);
                else
                    report(_paths.look(place->place), expr);
                noteUse(*place, LentFor::Looking);
                checkKept(expr, capturesOf(place->place));
                checkFunctionValue(expr);
                return;
            }
            // See oldValuesIn().
            if (_isInCondition && valueOfOld(expr) != nullptr)
                return;
            checkFunctionValue(expr);
            checkUnknown(expr, want);
            if (want == Want::Look)
                checkTemporary(expr);
            else
                checkForeign(expr);
            auto const isTakenApart = std::exchange(_isTakenApart, false);
            std::ignore = isTakenApart;
            if (auto const application = applicationOf(expr))
            {
                apply(*application, expr);
                return;
            }
            if (auto const* const binary = std::get_if<syntax::Binary>(&expr.node);
                binary != nullptr && binary->op == syntax::BinaryOp::Assign)
            {
                assign(expr, *binary);
                return;
            }
            std::visit(
                core::Overloaded {
                    [&](syntax::Paren const& /*node*/) {
                        error(expr.range,
                              "a value is lent with 'mut' only to a function that changes it",
                              "write: f (mut x)");
                    },
                    [&](syntax::Unary const& node) {
                        through(*node.operand, node.op == syntax::UnaryOp::Propagate ? want : Want::Look);
                        if (node.op == syntax::UnaryOp::Propagate)
                            canFail(expr.range);
                    },
                    [&](syntax::CommandExpr const& node) {
                        syntax::forEachChild(node, [&](auto const& child) { lookAt(child); });
                        canFail(expr.range);
                    },
                    [&](syntax::Lambda const& node) {
                        checkKept(expr,
                                  function(node.parameters, [&] { throughBody(node.clauses, *node.body); }));
                    },
                    [&](syntax::PlaceholderLambda const& node) {
                        checkKept(expr, function({}, [&] { through(*node.body, Want::Keep); }));
                    },
                    [&](syntax::Lazy const& node) {
                        checkKept(expr, function({}, [&] { through(*node.body, Want::Keep); }));
                    },
                    [&](syntax::Seq const& node) {
                        checkKept(expr, function({}, [&] {
                                      syntax::forEachChild(node, [&](auto const& child) { lookAt(child); });
                                  }));
                    },
                    [&](syntax::LetIn const& node) {
                        through(*node.definition, Want::Look);
                        through(*node.body, want);
                    },
                    [&](syntax::Block const& node) { through(std::span { node.statements }, want); },
                    [&](syntax::Comprehension const& node) { throughGenerators(node, 0); },
                    [&](syntax::Update const& node) {
                        parts([&] {
                            throughPart(*node.base, Want::Keep);
                            for (auto const& each: node.fields)
                            {
                                if (holdsClosing(each.value->id))
                                    error(each.range,
                                          "nobody closes what this field has now",
                                          "take the record apart, and make a new one");
                                throughPart(*each.value, Want::Keep);
                            }
                        });
                    },
                    [&](syntax::Unreachable const& /*node*/) { _paths.leave(); },
                    [&]<typename Node>(Node const& node) {
                        if constexpr (requires { this->through(node, want); })
                            through(node, want);
                        else
                            parts([&] {
                                syntax::forEachChild(node, [&](auto const& child) {
                                    lookAt(child, StoresItsParts<Node> ? Want::Keep : Want::Look);
                                });
                            });
                    },
                },
                expr.node);
        }

        /// Goes through a part of something, if it is an expression or statement.
        template <typename Part>
        void lookAt(Part const& part, Want want = Want::Look)
        {
            if constexpr (std::is_same_v<Part, syntax::Expr>)
                throughPart(part, want);
            else if constexpr (std::is_same_v<Part, syntax::Stmt>)
                through(part, want);
        }

        /// Goes through something whose parts are all computed before it gets them.
        void parts(auto const& go)
        {
            auto const outside = _isOnItsWay;
            go();
            _isOnItsWay = outside;
        }

        /// Goes through one of these parts.
        void throughPart(syntax::Expr const& part, Want want)
        {
            through(part, want);
            _isOnItsWay = _isOnItsWay || (want == Want::Keep && holdsClosing(part.id));
        }

        // }}}
        // {{{ Statements

        /// @param want What happens to the value of the last statement.
        void through(std::span<syntax::StmtPtr const> statements, Want want)
        {
            for (auto const& statement: statements)
                through(*statement, &statement == &statements.back() ? want : Want::Look);
        }

        /// @return Whether a definition is the function behind a `closed by`. It does not close its argument
        /// once
        ///         more.
        [[nodiscard]] bool isClosingFunction(syntax::NodeId name) const
        {
            auto const target = _file.resolved.targets.find(name);
            return target != _file.resolved.targets.end() && _file.ownedKinds.isFinishing(target->second);
        }

        /// Forgets what a function further up used, whose name had the same number.
        void forgetCapturesOf(syntax::Let const& let)
        {
            for (auto const& binding: let.bindings)
                if (auto const name = nameOf(binding.target->id))
                    _captured.erase(*name);
        }

        /// Finds out what functions that call each other use, before that is asked for. Each counts as using
        /// what any of them does.
        void findCapturesOf(syntax::Let const& let)
        {
            // Those further inside are part of the ones around them.
            if (std::exchange(_isFinding, true))
                return;
            for (auto const& binding: let.bindings)
                through(binding, let.kind);
            auto all = Captures {};
            auto names = std::vector<LentName> {};
            for (auto const& binding: let.bindings)
                if (auto const name = nameOf(binding.target->id); name && _captured.contains(*name))
                {
                    names.push_back(*name);
                    for (auto const& [place, use]: _captured.at(*name))
                    {
                        auto const known = all.try_emplace(place, use).first;
                        known->second = std::max(known->second, use);
                    }
                }
            for (auto const& name: names)
                _captured.insert_or_assign(name, all);
            _isFinding = false;
        }

        /// @return Whether a type of the file holds, besides itself, something that has to be closed.
        [[nodiscard]] bool hasPartsToClose(syntax::NodeId node)
        {
            auto const type = _file.typeOf.find(node);
            auto const* const named = type == _file.typeOf.end()
                                          ? nullptr
                                          : std::get_if<typedtree::NamedType>(&_file.types[type->second]);
            auto const parts = named == nullptr || !named->module.empty() ? _file.declared.end()
                                                                          : _file.declared.find(named->name);
            if (parts == _file.declared.end())
                return false;
            auto const isClosed = [&](TypePart const& part) {
                if (!part.type)
                    return false;
                auto const& scheme = *part.type;
                return _closing.holdsIn(scheme.types,
                                        std::get<typedtree::FunctionType>(scheme.types[scheme.type]).result);
            };
            return std::visit(core::Overloaded {
                                  [&](std::vector<TypePart> const& fields) {
                                      return std::ranges::any_of(fields, isClosed);
                                  },
                                  [&](std::vector<CaseParts> const& cases) {
                                      return std::ranges::any_of(cases, [&](CaseParts const& each) {
                                          return std::ranges::any_of(each.parts, isClosed);
                                      });
                                  },
                                  [](ConversionParts const& /*conversions*/) { return false; },
                              },
                              parts->second.definition);
        }

        /// @return Whether a statement is a `println` or `print` of texts, names and their fields: then no
        /// check can fail in it,
        ///         and it cannot leave the function.
        [[nodiscard]] bool onlyPrints(syntax::Stmt const& statement) const
        {
            auto const* const node = std::get_if<syntax::ExprStmt>(&statement.node);
            auto const application =
                node == nullptr ? std::nullopt : applicationOf(withoutParens(*node->expr));
            if (!application)
                return false;
            auto const target = _file.resolved.targets.find(withoutParens(*application->callee).id);
            auto const* const builtin = target == _file.resolved.targets.end()
                                            ? nullptr
                                            : std::get_if<typedtree::BuiltinRef>(&target->second);
            return builtin != nullptr && (builtin->name == "println" || builtin->name == "print")
                   && std::ranges::all_of(application->arguments,
                                          [&](syntax::Expr const* each) { return cannotFail(*each); });
        }

        /// @return Whether an expression has only texts, numbers, names and fields.
        [[nodiscard]] bool cannotFail(syntax::Expr const& expr) const
        {
            // `xs.length` is a call.
            if (_file.members.contains(expr.id))
                return false;
            return std::visit(
                [&]<typename Node>(Node const& node) {
                    auto isFine = std::is_same_v<Node, syntax::Paren> || std::is_same_v<Node, syntax::Name>
                                  || std::is_same_v<Node, syntax::Field>
                                  || std::is_same_v<Node, syntax::StringLit>
                                  || std::is_same_v<Node, syntax::NumberLit>
                                  || std::is_same_v<Node, syntax::Interpolation>;
                    syntax::forEachChild(node, [&](auto const& child) {
                        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Expr>)
                            isFine = isFine && cannotFail(child);
                    });
                    return isFine;
                },
                expr.node);
        }

        /// @return Whether a function takes its parameter apart before it does anything that could lose it.
        [[nodiscard]] bool beginsWithTakingApart(syntax::Expr const& body,
                                                 syntax::Pattern const& parameter) const
        {
            auto const name = nameOf(parameter.id);
            auto const isIt = [&](syntax::Expr const& expr) {
                return name && nameOf(withoutParens(expr).id) == name;
            };
            auto const takesApart = [&](syntax::Stmt const& statement) {
                auto const* const let = std::get_if<syntax::Let>(&statement.node);
                if (let != nullptr)
                    return let->bindings.front().parameters.empty()
                           && !std::holds_alternative<syntax::NamePattern>(let->bindings.front().target->node)
                           && isIt(*let->bindings.front().body);
                auto const* const first = std::get_if<syntax::ExprStmt>(&statement.node);
                return first != nullptr && beginsWithTakingApart(*first->expr, parameter);
            };
            auto const& expr = withoutParens(body);
            if (auto const* const match = std::get_if<syntax::Match>(&expr.node))
                return isIt(*match->subject);
            if (auto const* const block = std::get_if<syntax::Block>(&expr.node))
            {
                // Before that, it can say something, but not leave.
                auto const first = std::ranges::find_if(block->statements, [&](syntax::StmtPtr const& each) {
                    return takesApart(*each) || !onlyPrints(*each);
                });
                return first != block->statements.end() && takesApart(**first);
            }
            auto const* const letIn = std::get_if<syntax::LetIn>(&expr.node);
            return letIn != nullptr && takesApart(*letIn->definition);
        }

        void through(syntax::Binding const& binding, syntax::LetKind kind)
        {
            if (!binding.parameters.empty())
            {
                if (auto const name = nameOf(binding.target->id))
                {
                    // A function further up can have used the same number for something else.
                    _holders.erase(*name);
                    _texts.erase(*name);
                    if (auto const* const local = std::get_if<typedtree::LocalId>(&*name))
                        _functions.insert_or_assign(*local, binding.target->id);
                }
                auto const outside = std::exchange(
                    _closingDepth,
                    isClosingFunction(binding.target->id) ? std::optional { _depth + 1 } : std::nullopt);
                auto captures =
                    function(binding.parameters, [&] { throughBody(binding.clauses, *binding.body); });
                _closingDepth = outside;
                if (isClosingFunction(binding.target->id)
                    && hasPartsToClose(binding.parameters.front().pattern->id)
                    && !beginsWithTakingApart(*binding.body, *binding.parameters.front().pattern))
                    error(binding.target->range,
                          "nobody would close the values in what this function closes",
                          "begin with taking it apart: let { … } = …, or match … with");
                if (auto const name = nameOf(binding.target->id))
                    _captured.insert_or_assign(*name, std::move(captures));
                return;
            }
            if (isClosingFunction(binding.target->id))
                error(binding.target->range,
                      "a function that closes a value needs its parameter in front of the '='",
                      "write: let close (value: own …): unit = …");
            auto const isName = std::holds_alternative<syntax::NamePattern>(binding.target->node);
            _isTakenApart = !isName;
            through(*binding.body, Want::Keep);
            _isTakenApart = false;
            // Later, too, each time that a `let mut` gets another value.
            for (auto const& each: binding.clauses.conditions)
                ofType(*each.condition);
            auto const source = placeOf(*binding.body);
            auto captures = source ? capturesOf(source->place) : Captures {};
            defineOwner(*binding.target, kind);
            // Another name for a function
            if (auto const name = nameOf(binding.target->id); name && !captures.empty())
                _captured.insert_or_assign(*name, std::move(captures));
        }

        /// Goes through the condition of a type. It is computed wherever a value gets the type, also when
        /// what it uses has ended.
        void ofType(syntax::Expr const& expr)
        {
            auto const captures = function({}, [&] { condition(expr); });
            if (std::ranges::any_of(captures, [&](auto const& capture) {
                    auto const holder = _holders.find(capture.first.name);
                    return holder != _holders.end() && holder->second.isOwned;
                }))
                error(expr.range,
                      "the condition of a type cannot use a value with one owner, since that can have ended",
                      "give what it needs of the value a name in front of it");
        }

        /// Reading or setting a property looks like a use of a name, so nobody would see what it does to
        /// others.
        void checkAccessor(syntax::PropertyDecl const& property,
                           syntax::Accessor const& accessor,
                           Captures const& captures)
        {
            auto const isRefused = [&](auto const& capture) {
                auto const holder = _holders.find(capture.first.name);
                return holder != _holders.end()
                       && (holder->second.isOwned
                           || (capture.second == LentFor::Changing && _lent.contains(capture.first.name)));
            };
            auto const& body = *accessor.function.body;
            auto const isOfOwned =
                isOwned(body.id) || std::ranges::any_of(accessor.function.parameters, [&](auto const& each) {
                    return isOwned(each.pattern->id);
                });
            if (isOfOwned || std::ranges::any_of(captures, isRefused))
                error(property.name.range,
                      "a property cannot use a value with one owner, or change what the program lends for a "
                      "change",
                      "write functions for it");
        }

        /// Goes through what holds before and after each round of a loop.
        void throughClauses(syntax::Clauses const& clauses)
        {
            for (auto const& each: clauses.conditions)
                condition(*each.condition);
        }

        void through(syntax::Stmt const& statement, Want want)
        {
            std::visit(core::Overloaded {
                           [&](syntax::ExprStmt const& node) { through(*node.expr, want); },
                           [&](syntax::Let const& node) {
                               forgetCapturesOf(node);
                               if (node.recursion == syntax::Recursion::Recursive)
                                   findCapturesOf(node);
                               for (auto const& binding: node.bindings)
                                   through(binding, node.kind);
                           },
                           [&](syntax::PropertyDecl const& node) {
                               for (auto const& accessor: node.accessors)
                                   checkAccessor(node, accessor, function(accessor.function.parameters, [&] {
                                                     through(*accessor.function.body, Want::Keep);
                                                 }));
                           },
                           [&](syntax::ModuleDecl const& node) { through(statementsOf(node), Want::Look); },
                           [&](syntax::While const& node) {
                               loop(
                                   [&] {
                                       throughClauses(node.clauses);
                                       through(*node.condition, Want::Look);
                                   },
                                   [&] { through(*node.body, Want::Look); });
                           },
                           [&](syntax::For const& node) {
                               throughRounds(*node.source, *node.pattern, [&] {
                                   throughClauses(node.clauses);
                                   through(*node.body, Want::Look);
                                   throughClauses(node.clauses);
                               });
                           },
                           [&](syntax::Break const& /*node*/) {
                               leavesRound(statement.range);
                               if (!_loops.empty())
                                   std::ignore = _loops.back().broken.join(_paths);
                               _paths.leave();
                           },
                           [&](syntax::Continue const& /*node*/) {
                               leavesRound(statement.range);
                               if (!_loops.empty())
                                   std::ignore = _loops.back().continued.join(_paths);
                               _paths.leave();
                           },
                           [&](syntax::Yield const& node) { through(*node.value, Want::Keep); },
                           [&](syntax::Assert const& node) { condition(*node.condition); },
                           [&](syntax::Assume const& node) { condition(*node.condition); },
                           [&](syntax::TypeDecl const& node) {
                               if (node.condition)
                                   ofType(*node.condition);
                           },
                           [](auto const& /*node*/) {},
                       },
                       statement.node);
        }

        // }}}

        RuleInput const& _input;
        TypedFile const& _file;
        OwnTypes _ownTypes; ///< The types with `own type`.
        HeldTypes _owned;   ///< Finds values of an `own type`.
        HeldTypes _open;    ///< Finds values whose type is a variable.
        HeldTypes _code;    ///< Finds values that can hold a function, seen or not.
        HeldTypes _closing; ///< Finds values that a function of the program has to close.
        Reports& _reports;
        LendingPaths _paths; ///< The state at the current place.
        std::map<LentName, Holder> _holders;
        std::map<typedtree::LocalId, syntax::NodeId> _functions; ///< The local functions, by their patterns.
        std::map<LentName, std::string> _texts;                  ///< The names as they are written.
        std::vector<Loop> _loops;                                ///< The loops around the current place.
        std::vector<LendingPaths> _failures; ///< For each `try … with` around it, the ways that fail in it.
        std::vector<LendingPaths> _cleanups; ///< For each `try … finally`, all that is handed over in it.
        std::vector<Captures> _inside;       ///< For each function around the current place, what it uses.
        std::map<LentName, Captures> _captured; ///< What the functions with a name use.
        bool _isFinding = false;                ///< Whether findCapturesOf() is at work.
        /// Whether a value that has to be closed was handed over already in the current expression, but
        /// nobody has it yet.
        bool _isOnItsWay = false;
        bool _isInCondition = false; ///< Whether condition() is at work.

        /// What a call at hand lends for a change.
        struct Reserved
        {
            syntax::Expr const* argument {}; ///< The argument.
            LentPlace place;                 ///< Its place.
        };

        std::vector<Reserved> _reserved; ///< For all calls around the current place.
        std::vector<LentPlace> _aliased; ///< What patterns around the current place have names for.
        /// Rises in a `finally` and in the condition of an arm. What has its name from outside cannot be
        /// handed over there.
        std::size_t _region = 0;
        bool _isTakenApart = false; ///< Whether the current expression is what a pattern takes apart.
        ChangingFields _changing;   ///< The fields with `mut`.
        std::set<LentName> _lent;   ///< The names of the top level that the file lends for a change.
        bool _takesOpen =
            false; ///< Whether a function around has a parameter with `own` whose type is a variable.
        OwnerEnds _ends;
        std::optional<syntax::NodeId>
            _looksAt; ///< The argument at hand, if a complete call only looks at it.
        /// In how many functions the parameter of a function behind a `closed by` is. It does not close it
        /// once more.
        std::optional<std::size_t> _closingDepth;
        std::size_t _depth = 0; ///< In how many functions the current place is.
        std::set<std::pair<SourceRange, std::string>> _reported;
    };
} // namespace

bool mentionsLending(RuleInput const& input)
{
    return !input.file.passing.empty() || OwnTypes { input }.hasSome() || !lentValues(input).empty();
}

OwnerEnds findLendingMistakes(RuleInput const& input, Reports& reports)
{
    return LendingWalk { input, reports }.run();
}

} // namespace endo::frontend
