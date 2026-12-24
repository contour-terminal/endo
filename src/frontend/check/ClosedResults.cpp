// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <type_traits>
#include <utility>
#include <variant>

#include <frontend/check/ClosedResults.hpp>
#include <frontend/check/ValueParts.hpp>

namespace endo::frontend
{

namespace
{
    template <typename... Visitors>
    struct Overloaded: Visitors...
    {
        using Visitors::operator()...;
    };

    /// The work behind closedResultsOf().
    class Finder
    {
      public:
        Finder(TypedFile const& file, ClosedNames const& closed, ExprTest const& canHold):
            _file { file }, _closed { closed }, _canHold { canHold }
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
        /// function computes from it is no such value.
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
                if (std::holds_alternative<syntax::Field>(next.node)
                    || std::holds_alternative<syntax::Index>(next.node))
                {
                    // Only of what the arm names it is sure that the type is known.
                    auto const* const local = rootLocalOf(_file, next);
                    if (local != nullptr && _closed.contains(local->local) && _canHold(next))
                        add(next, GivenAs::Part);
                    continue;
                }
                if (auto const* const list = std::get_if<syntax::Comprehension>(&next.node))
                    left.push_back(list->body.get());
                else
                    left.append_range(valuesIn(_file, next, CallResult::New));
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
                        local != nullptr && (!binding.parameters.empty() || runsLater(plain(*binding.body))))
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

        [[nodiscard]] static syntax::Expr const& plain(syntax::Expr const& expr)
        {
            auto const* source = &expr;
            while (auto const* const paren = std::get_if<syntax::Paren>(&source->node))
                source = paren->inner.get();
            return *source;
        }

        /// @param use Names a closed value, if it is one.
        void add(syntax::Expr const& use, GivenAs how)
        {
            auto const* const local = rootLocalOf(_file, use);
            if (local == nullptr)
                return;
            if (auto const name = _closed.find(local->local); name != _closed.end())
                _found.push_back({ .range = use.range, .name = name->second, .how = how });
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
                    left.append_range(valuesIn(_file, next, CallResult::New));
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
        ExprTest const& _canHold;
        /// The code that runs later, by the names that it has in the block.
        std::unordered_map<typedtree::LocalId, syntax::Expr const*> _functions;
        std::vector<ClosedResult> _found;
    };
} // namespace

std::vector<ClosedResult> closedResultsOf(TypedFile const& file,
                                          syntax::Expr const& expr,
                                          ClosedNames const& closed,
                                          ExprTest const& canHold)
{
    return closed.empty() ? std::vector<ClosedResult> {} : Finder { file, closed, canHold }.find(expr);
}

bool ArmPaths::closes(syntax::Expr const& expr, ArmValue const& value) const
{
    if (auto const* const paren = std::get_if<syntax::Paren>(&expr.node))
        return closes(*paren->inner, value);
    auto const* const callee = calleeOf(_file, expr);
    return callee != nullptr && _isClosing(*callee)
           && std::ranges::any_of(givenIn(_file, expr),
                                  [&](syntax::Expr const* argument) { return isHandled(*argument, value); });
}

bool ArmPaths::closes(syntax::Stmt const& statement, ArmValue const& value) const
{
    auto const* const expr = std::get_if<syntax::ExprStmt>(&statement.node);
    return expr != nullptr && closes(*expr->expr, value);
}

bool ArmPaths::isExitCall(syntax::Expr const& expr) const
{
    auto const* const callee = calleeOf(_file, expr);
    if (callee == nullptr)
        return false;
    auto const& function = functionIn(*callee);
    if (auto const member = _file.members.find(function.id); member != _file.members.end())
        return isExit(member->second.function);
    auto const target = _file.resolved.targets.find(function.id);
    return target != _file.resolved.targets.end() && isExit(target->second);
}

bool ArmPaths::isHandled(syntax::Expr const& expr, ArmValue const& value) const
{
    auto const isPart = [&](syntax::Expr const* part) {
        return isHandled(*part, value);
    };
    auto const isInOne = [&](auto const& /*node*/) {
        return std::ranges::any_of(valuesIn(_file, expr, CallResult::New), isPart);
    };
    auto const isInAll = [&](auto const& /*node*/) {
        return std::ranges::all_of(valuesIn(_file, expr, CallResult::New), isPart);
    };
    auto const ofCall = [&](syntax::Expr const& function) {
        // `exit` does not get to the end.
        return closes(expr, value) || isExitCall(expr)
               || (caseOf(_file, function) != nullptr && std::ranges::any_of(givenIn(_file, expr), isPart));
    };
    auto const ofPart = [&](auto const& /*node*/) {
        auto const* const local = rootLocalOf(_file, expr);
        return local != nullptr && value.onlyHolders.contains(local->local) && _canHold(expr);
    };
    return std::visit(
        Overloaded {
            [&](syntax::Name const& /*node*/) {
                auto const* const local = rootLocalOf(_file, expr);
                return local != nullptr && value.names.contains(local->local);
            },
            [&](syntax::Field const& node) { return ofPart(node); },
            [&](syntax::Index const& node) { return ofPart(node); },
            [&](syntax::Paren const& node) { return isInOne(node); },
            [&](syntax::Tuple const& node) { return isInOne(node); },
            [&](syntax::List const& node) { return isInOne(node); },
            [&](syntax::Record const& node) { return isInOne(node); },
            [&](syntax::Update const& node) {
                return std::ranges::any_of(node.fields, [&](syntax::FieldInit const& field) {
                    return isHandled(*field.value, value);
                });
            },
            [&](syntax::Call const& node) { return ofCall(*node.callee); },
            [&](syntax::Binary const& node) {
                if (node.op == syntax::BinaryOp::Pipe)
                    return ofCall(*node.right);
                return (node.op == syntax::BinaryOp::Cons || node.op == syntax::BinaryOp::Append)
                       && isInOne(node);
            },
            [&](syntax::If const& node) { return node.otherwise != nullptr && isInAll(node); },
            [&](syntax::Match const& node) { return isInAll(node); },
            [&](syntax::LetIn const& node) { return isInOne(node); },
            [&](syntax::Block const& node) {
                return isInOne(node)
                       || std::ranges::any_of(node.statements, [&](syntax::StmtPtr const& statement) {
                              return closes(*statement, value);
                          });
            },
            [](syntax::Unreachable const& /*node*/) { return true; },
            [](auto const& /*node*/) { return false; },
        },
        expr.node);
}

template <typename Part>
bool ArmPaths::canPartLeave(Part const& part, ArmValue const& value) const
{
    if constexpr (std::is_same_v<Part, syntax::Expr>)
        if (isExitCall(part))
            return true;
    return std::visit(
        [&](auto const& node) {
            using Node = std::remove_cvref_t<decltype(node)>;
            auto result = false;
            auto const visit = [&](auto const& child) {
                result = result || canPartLeave(child, value);
            };
            if constexpr (std::is_same_v<Node, syntax::Break> || std::is_same_v<Node, syntax::Continue>
                          || std::is_same_v<Node, syntax::CommandExpr>)
            {
                return true;
            }
            else if constexpr (std::is_same_v<Node, syntax::Lambda>
                               || std::is_same_v<Node, syntax::PlaceholderLambda>
                               || std::is_same_v<Node, syntax::Lazy> || std::is_same_v<Node, syntax::Seq>)
            {
                return false;
            }
            else if constexpr (std::is_same_v<Node, syntax::Block>)
            {
                for (auto const& statement: node.statements)
                {
                    if (closes(*statement, value))
                        break; // Nothing is open behind it.
                    visit(*statement);
                }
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
                result = result || node.op == syntax::UnaryOp::Propagate;
            return result;
        },
        part.node);
}

bool ArmPaths::canLeave(syntax::Expr const& body, ArmValue const& value) const
{
    return canPartLeave(body, value);
}

} // namespace endo::frontend
