// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <optional>
#include <ranges>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include <frontend/check/ClosedResults.hpp>
#include <frontend/check/ValueParts.hpp>
#include <frontend/syntax/LostNames.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend
{

namespace
{
    [[nodiscard]] syntax::Expr const& withoutParens(syntax::Expr const& expr)
    {
        auto const* source = &expr;
        while (auto const* const paren = std::get_if<syntax::Paren>(&source->node))
            source = paren->inner.get();
        return *source;
    }

    /// @return Whether an expression is a name, or a field or element of something.
    [[nodiscard]] bool isPartOfName(TypedFile const& file, syntax::Expr const& expr)
    {
        return std::holds_alternative<syntax::Name>(expr.node)
               || std::holds_alternative<syntax::Index>(expr.node)
               || (std::holds_alternative<syntax::Field>(expr.node) && !file.members.contains(expr.id));
    }

    /// A name for the first parts of a tuple.
    struct PartName
    {
        std::string_view name;
        std::string_view number;
    };

    constexpr auto PartNames = std::to_array<PartName>({
        { .name = "fst", .number = "0" },
        { .name = "snd", .number = "1" },
        { .name = "trd", .number = "2" },
    });

    /// @return Whether a condition holds for an expression or statement in a part of a program.
    template <typename Part, typename Condition>
    [[nodiscard]] bool anyIn(Part const& part, Condition const& condition)
    {
        if constexpr (std::is_same_v<Part, syntax::Expr> || std::is_same_v<Part, syntax::Stmt>)
            if (condition(part))
                return true;
        auto isFound = false;
        syntax::forEachChild(part, [&](auto const& child) { isFound = isFound || anyIn(child, condition); });
        return isFound;
    }

    /// What is asked about the values in an expression.
    class Values
    {
      public:
        Values(TypedFile const& file, ValueTests const& tests): _file { file }, _tests { tests } {}

        /// @return The expressions inside of one that can give its value or a part of it. Of a call, that is
        ///         what the function is given if it passes that on.
        [[nodiscard]] std::vector<syntax::Expr const*> in(syntax::Expr const& expr) const
        {
            auto const* const callee = calleeOf(_file, expr);
            return callee == nullptr || caseOf(_file, *callee) != nullptr
                       ? valuesIn(_file, expr, CallResult::New)
                       : _tests.givenOnBy(expr);
        }

        /// @param names Those of some values.
        /// @return What is known about the name that an expression is, or that it is a part of; null if it is
        ///         none of them, or if it is a part without one of the values.
        [[nodiscard]] ClosedName const* find(syntax::Expr const& expr, ClosedNames const& names) const
        {
            auto const* const local = rootLocalOf(_file, expr);
            auto const known = local == nullptr ? names.end() : names.find(local->local);
            if (known == names.end())
                return nullptr;
            auto const part = firstPartOf(expr);
            return part && known->second.part && *part != *known->second.part ? nullptr : &known->second;
        }

      private:
        TypedFile const& _file;
        ValueTests const& _tests;
    };

    /// The work behind withOtherNames().
    class OtherNames
    {
      public:
        OtherNames(TypedFile const& file, ClosedNames names, ValueTests const& tests):
            _file { file }, _names { std::move(names) }, _tests { tests }, _values { file, tests }
        {
        }

        [[nodiscard]] ClosedNames find(syntax::Expr const& expr) &&
        {
            visit(expr);
            return std::move(_names);
        }

      private:
        /// Visits a part of a program, and all that uses a name behind its definition.
        template <typename Part>
        void visit(Part const& part)
        {
            if constexpr (std::is_same_v<Part, syntax::Expr>)
            {
                if (auto const* const match = std::get_if<syntax::Match>(&part.node))
                    for (auto const& arm: match->arms)
                        add(*arm.pattern, *match->subject);
                else if (auto const* const list = std::get_if<syntax::Comprehension>(&part.node))
                    for (auto const& generator: list->generators)
                        addElements(*generator.pattern, *generator.source);
            }
            else if constexpr (std::is_same_v<Part, syntax::Stmt>)
            {
                if (auto const* const loop = std::get_if<syntax::For>(&part.node))
                    addElements(*loop->pattern, *loop->source);
                else if (auto const* const let = std::get_if<syntax::Let>(&part.node))
                    for (auto const& binding: let->bindings)
                        if (binding.parameters.empty())
                            add(*binding.target, *binding.body);
            }
            syntax::forEachChild(part, [&](auto const& child) { visit(child); });
        }

        /// Adds the names that a pattern gives to one of the values.
        void add(syntax::Pattern const& pattern, syntax::Expr const& subject)
        {
            auto const& value = withoutParens(subject);
            if (std::holds_alternative<syntax::NamePattern>(pattern.node))
            {
                if (auto const name = heldIn(value))
                    note(pattern, *name);
                return;
            }
            if (auto const* const named = std::get_if<syntax::AsPattern>(&pattern.node))
            {
                add(*named->name, value);
                add(*named->pattern, value);
                return;
            }
            auto const* const parts = std::get_if<syntax::TuplePattern>(&pattern.node);
            auto const* const tuple = std::get_if<syntax::Tuple>(&value.node);
            if (parts != nullptr && tuple != nullptr)
            {
                for (auto const& [part, each]: std::views::zip(parts->elements, tuple->elements))
                    add(*part, *each);
                return;
            }
            if (auto const* const name = onlyIn(value))
                noteAll(pattern, *name);
        }

        /// The same for a name that each element of a list gets.
        void addElements(syntax::Pattern const& pattern, syntax::Expr const& list)
        {
            if (auto const* const name = onlyIn(list))
                noteAll(pattern, *name);
        }

        void note(syntax::Pattern const& pattern, ClosedName const& name)
        {
            auto const target = _file.resolved.targets.find(pattern.id);
            auto const* const local =
                target == _file.resolved.targets.end() ? nullptr : std::get_if<LocalRef>(&target->second);
            if (local != nullptr && _tests.isKnownToHold(pattern.id))
                _names.emplace(local->local, name);
        }

        void noteAll(syntax::Pattern const& pattern, ClosedName const& name)
        {
            syntax::forEachName(pattern, [&](syntax::Pattern const& each) {
                note(each, { .text = name.text, .part = {}, .holds = ClosedName::Holds::OnlyThis });
            });
        }

        /// @return What is known about the value that an expression gives or holds in each path; nothing if
        ///         there may be none.
        [[nodiscard]] std::optional<ClosedName> heldIn(syntax::Expr const& expr) const
        {
            if (isPartOfName(_file, expr))
            {
                auto const* const name = _values.find(expr, _names);
                if (name == nullptr || std::holds_alternative<syntax::Name>(expr.node))
                    return name == nullptr ? std::nullopt : std::optional { *name };
                auto const isSure = name->part || name->holds == ClosedName::Holds::OnlyThis;
                return isSure ? std::optional { ClosedName { .text = name->text, .holds = name->holds } }
                              : std::nullopt;
            }
            auto const* const choice = std::get_if<syntax::If>(&expr.node);
            if (choice != nullptr && choice->otherwise == nullptr)
                return std::nullopt;
            auto const isChoice = choice != nullptr || std::holds_alternative<syntax::Match>(expr.node);
            auto found = std::optional<ClosedName> {};
            for (auto const* const value: _values.in(expr))
            {
                auto name = heldIn(*value);
                if (!name && isChoice)
                    return std::nullopt;
                if (name)
                    found = std::move(name);
            }
            return found;
        }

        /// @return What is known about the only value in an expression that must be closed; null if there can
        ///         be others.
        [[nodiscard]] ClosedName const* onlyIn(syntax::Expr const& expr) const
        {
            auto const* found = static_cast<ClosedName const*>(nullptr);
            auto left = std::vector { &expr };
            while (!left.empty())
            {
                auto const& next = *left.back();
                left.pop_back();
                if (!_tests.canHold(next.id) || caseOf(_file, next) != nullptr)
                    continue; // `None` holds nothing.
                auto const* const name = isPartOfName(_file, next) ? _values.find(next, _names) : nullptr;
                if (name != nullptr && (name->holds == ClosedName::Holds::OnlyThis))
                {
                    found = name;
                    continue;
                }
                auto const inside = _values.in(next);
                if (inside.empty() || isPartOfName(_file, next))
                    return nullptr;
                left.append_range(inside);
            }
            return found;
        }

        TypedFile const& _file;
        ClosedNames _names;
        ValueTests const& _tests;
        Values _values;
    };

    /// The work behind closedResultsOf().
    class Finder
    {
      public:
        Finder(TypedFile const& file, ClosedNames const& closed, ValueTests const& tests):
            _file { file }, _closed { closed }, _tests { tests }, _values { file, tests }
        {
        }

        [[nodiscard]] std::vector<ClosedResult> find(syntax::Expr const& expr) &&
        {
            checkValue(expr);
            checkExits(expr);
            return std::move(_found);
        }

      private:
        /// Finds each closed value that an expression gives, alone or as a part of something new. What a
        /// function computes from it is no such value, unless the function passes it on.
        void checkValue(syntax::Expr const& value)
        {
            auto left = std::vector { &value };
            while (!left.empty())
            {
                auto const& next = *left.back();
                left.pop_back();
                if (std::holds_alternative<syntax::Name>(next.node))
                {
                    add(next, GivenAs::Whole);
                    checkFunction(next);
                }
                noteFunctions(next);
                if (runsLater(next))
                {
                    checkUses(next);
                    continue;
                }
                if (isPartOfName(_file, next) && !std::holds_alternative<syntax::Name>(next.node))
                {
                    // Only of what the arm names it is sure that the type is known.
                    if (_values.find(next, _closed) != nullptr && _tests.isKnownToHold(next.id))
                        add(next, GivenAs::Part);
                    continue;
                }
                if (auto const* const list = std::get_if<syntax::Comprehension>(&next.node))
                    left.push_back(list->body.get());
                else
                    left.append_range(_values.in(next));
            }
        }

        /// Remembers the names that a block or `let … in` gives to code which runs later.
        void noteFunctions(syntax::Expr const& expr)
        {
            auto const note = [&](syntax::Stmt const& statement) {
                auto const* const let = std::get_if<syntax::Let>(&statement.node);
                if (let == nullptr)
                    return;
                for (auto const& binding: let->bindings)
                    if (auto const* const local = localOf(binding.target->id);
                        local != nullptr
                        && (!binding.parameters.empty() || runsLater(withoutParens(*binding.body))))
                        _functions.insert_or_assign(local->local, binding.body.get());
            };
            if (auto const* const block = std::get_if<syntax::Block>(&expr.node))
                for (auto const& statement: block->statements)
                    note(*statement);
            else if (auto const* const let = std::get_if<syntax::LetIn>(&expr.node))
                note(*let->definition);
        }

        /// Finds what the code uses that a name stands for, if there is such code.
        void checkFunction(syntax::Expr const& name)
        {
            if (auto const* const local = localOf(name.id))
                if (auto const code = _functions.find(local->local); code != _functions.end())
                    checkUses(*code->second);
        }

        [[nodiscard]] LocalRef const* localOf(syntax::NodeId node) const
        {
            auto const target = _file.resolved.targets.find(node);
            return target == _file.resolved.targets.end() ? nullptr : std::get_if<LocalRef>(&target->second);
        }

        /// @param use Names a closed value, if it is one.
        void add(syntax::Expr const& use, GivenAs how)
        {
            if (auto const* const name = _values.find(use, _closed))
                _found.push_back({ .range = use.range, .name = name->text, .how = how, .node = use.id });
        }

        /// @return Whether an expression gives code that runs only when what gets it asks for that.
        [[nodiscard]] bool runsLater(syntax::Expr const& expr) const
        {
            if (std::holds_alternative<syntax::Lambda>(expr.node)
                || std::holds_alternative<syntax::PlaceholderLambda>(expr.node)
                || std::holds_alternative<syntax::Lazy>(expr.node)
                || std::holds_alternative<syntax::Seq>(expr.node))
                return true;
            // A function that has some of its arguments.
            auto const type = _file.typeOf.find(expr.id);
            return calleeOf(_file, expr) != nullptr && type != _file.typeOf.end()
                   && std::holds_alternative<typedtree::FunctionType>(_file.types[type->second]);
        }

        /// Finds each closed value that some code uses which runs later.
        template <typename Part>
        void checkUses(Part const& part)
        {
            if constexpr (std::is_same_v<Part, syntax::Expr>)
                if (std::holds_alternative<syntax::Name>(part.node))
                    add(part, GivenAs::Later);
            syntax::forEachChild(part, [&](auto const& child) { checkUses(child); });
        }

        /// Finds each closed value that a `?` passes on to what is around the block.
        template <typename Part>
        void checkExits(Part const& part)
        {
            std::visit(
                [&](auto const& node) {
                    using Node = std::remove_cvref_t<decltype(node)>;
                    auto const visit = [&](auto const& child) {
                        checkExits(child);
                    };
                    if constexpr (std::is_same_v<Node, syntax::Lambda>
                                  || std::is_same_v<Node, syntax::PlaceholderLambda>
                                  || std::is_same_v<Node, syntax::Lazy> || std::is_same_v<Node, syntax::Seq>)
                    {
                        return; // A `?` in it leaves only that.
                    }
                    else if constexpr (std::is_same_v<Node, syntax::TryWith>)
                    {
                        for (auto const& arm: node.arms) // They take what the body passes on.
                            syntax::forEachChild(arm, visit);
                    }
                    else if constexpr (std::is_same_v<Node, syntax::Let>)
                    {
                        for (auto const& binding: node.bindings)
                            if (binding.parameters.empty())
                                syntax::forEachChild(binding, visit);
                    }
                    else
                    {
                        syntax::forEachChild(node, visit);
                    }
                    if constexpr (std::is_same_v<Node, syntax::Unary>)
                        if (node.op == syntax::UnaryOp::Propagate)
                            checkErrors(*node.operand);
                },
                part.node);
        }

        /// Finds each closed value in an `Error` that an expression gives.
        void checkErrors(syntax::Expr const& result)
        {
            auto left = std::vector { &result };
            while (!left.empty())
            {
                auto const& next = *left.back();
                left.pop_back();
                auto const* const made = madeCase(next);
                if (made == nullptr)
                    left.append_range(_values.in(next));
                else if (made->name == "Error")
                    for (auto const* const argument: givenIn(_file, next))
                        checkValue(*argument);
            }
        }

        /// @return The case that a call makes a value of, or null.
        [[nodiscard]] CaseRef const* madeCase(syntax::Expr const& expr) const
        {
            if (auto const* const call = std::get_if<syntax::Call>(&expr.node))
                return caseOf(_file, *call->callee);
            auto const* const pipe = std::get_if<syntax::Binary>(&expr.node);
            return pipe == nullptr || pipe->op != syntax::BinaryOp::Pipe ? nullptr
                                                                         : caseOf(_file, *pipe->right);
        }

        TypedFile const& _file;
        ClosedNames const& _closed;
        ValueTests const& _tests;
        Values _values;
        /// The code that runs later, by the names that it has in the block.
        std::unordered_map<typedtree::LocalId, syntax::Expr const*> _functions;
        std::vector<ClosedResult> _found;
    };
} // namespace

std::optional<std::string> firstPartOf(syntax::Expr const& access)
{
    auto part = std::optional<std::string> {};
    auto const* source = &access;
    while (true)
    {
        if (auto const* const paren = std::get_if<syntax::Paren>(&source->node))
        {
            source = paren->inner.get();
        }
        else if (auto const* const field = std::get_if<syntax::Field>(&source->node))
        {
            auto const* const row = syntax::findRow(PartNames, field->name, &PartName::name);
            part = row == nullptr ? field->name : std::string { row->number };
            source = field->base.get();
        }
        else if (auto const* const index = std::get_if<syntax::Index>(&source->node))
        {
            part.reset();
            source = index->base.get();
        }
        else
        {
            return part;
        }
    }
}

ClosedNames withOtherNames(TypedFile const& file,
                           syntax::Expr const& expr,
                           ClosedNames names,
                           ValueTests const& tests)
{
    return names.empty() ? names : OtherNames { file, std::move(names), tests }.find(expr);
}

std::vector<ClosedResult> closedResultsOf(TypedFile const& file,
                                          syntax::Expr const& expr,
                                          ClosedNames const& closed,
                                          ValueTests const& tests)
{
    return closed.empty() ? std::vector<ClosedResult> {} : Finder { file, closed, tests }.find(expr);
}

bool canBeUsedLater(TypedFile const& file,
                    syntax::Expr const& expr,
                    ClosedNames const& closed,
                    std::span<typedtree::LocalId const> code,
                    ValueTests const& tests)
{
    auto locals = closed | std::views::keys | std::ranges::to<std::vector>();
    locals.append_range(code);
    if (tests.canStay(expr, locals))
        return true;
    // Whether code can leave the expression, as its result or by an assignment.
    auto const canLeave = [&](NodeTest const& isCode) {
        return isCode(expr.id) || anyIn(expr, [&]<typename Part>(Part const& part) {
                   if constexpr (std::is_same_v<Part, syntax::Expr>)
                   {
                       auto const* const assignment = std::get_if<syntax::Binary>(&part.node);
                       return assignment != nullptr && assignment->op == syntax::BinaryOp::Assign
                              && isCode(assignment->right->id);
                   }
                   return false;
               });
    };
    auto const isNameIn = [&]<typename Part>(Part const& part, auto const& isWanted) {
        if constexpr (std::is_same_v<Part, syntax::Expr>)
        {
            auto const* const local =
                std::holds_alternative<syntax::Name>(part.node) ? rootLocalOf(file, part) : nullptr;
            return local != nullptr && isWanted(local->local);
        }
        return false;
    };
    auto const isCodeUse = [&](auto const& part) {
        return isNameIn(part, [&](typedtree::LocalId local) { return std::ranges::contains(code, local); });
    };
    // It can also be in what a `?` passes on.
    auto const isPassedOn = [&]<typename Part>(Part const& part) {
        if constexpr (std::is_same_v<Part, syntax::Expr>)
        {
            auto const* const exit = std::get_if<syntax::Unary>(&part.node);
            return exit != nullptr && exit->op == syntax::UnaryOp::Propagate
                   && tests.canHoldCode(exit->operand->id);
        }
        return false;
    };
    if (!code.empty() && (canLeave(tests.canHoldCode) || anyIn(expr, isPassedOn)) && anyIn(expr, isCodeUse))
        return true;
    if (closed.empty() || !canLeave(tests.holdsCode))
        return false;
    auto const isUse = [&](auto const& part) {
        return isNameIn(part, [&](typedtree::LocalId local) { return closed.contains(local); });
    };
    auto const isCode = [&]<typename Part>(Part const& part) {
        if constexpr (std::is_same_v<Part, syntax::Expr>)
        {
            auto const isWritten = std::holds_alternative<syntax::Lambda>(part.node)
                                   || std::holds_alternative<syntax::PlaceholderLambda>(part.node)
                                   || std::holds_alternative<syntax::Lazy>(part.node)
                                   || std::holds_alternative<syntax::Seq>(part.node);
            return (isWritten || (calleeOf(file, part) != nullptr && tests.holdsCode(part.id)))
                   && anyIn(part, isUse);
        }
        else
        {
            auto const* const let = std::get_if<syntax::Let>(&part.node);
            return let != nullptr && std::ranges::any_of(let->bindings, [&](syntax::Binding const& binding) {
                       return !binding.parameters.empty() && anyIn(*binding.body, isUse);
                   });
        }
    };
    return anyIn(expr, isCode);
}

} // namespace endo::frontend
