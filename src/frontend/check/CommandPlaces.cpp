// SPDX-License-Identifier: Apache-2.0
#include <span>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/CommandPlaces.hpp>

namespace endo::frontend
{

namespace
{
    using Places = std::unordered_map<syntax::NodeId, CommandPlace>;

    /// Finds out whether a command can be the last thing that an expression does.
    class LastFinder
    {
      public:
        /// @return Whether one of the lines that end the expression is a command.
        [[nodiscard]] static bool hasCommand(syntax::Expr const& expr)
        {
            auto finder = LastFinder {};
            finder._todo.push_back(&expr);
            while (!finder._todo.empty() && !finder._isFound)
            {
                auto const* const next = finder._todo.back();
                finder._todo.pop_back();
                std::visit([&](auto const& node) { finder.look(node); }, next->node);
            }
            return finder._isFound;
        }

      private:
        void look(syntax::CommandExpr const& /*node*/) { _isFound = true; }

        void look(syntax::LetIn const& node) { _todo.push_back(node.body.get()); }

        void look(syntax::Block const& node)
        {
            if (node.statements.empty())
                return;
            if (auto const* const last = std::get_if<syntax::ExprStmt>(&node.statements.back()->node))
                _todo.push_back(last->expr.get());
        }

        void look(syntax::If const& node)
        {
            for (auto const& branch: node.branches)
                _todo.push_back(branch.body.get());
            if (node.otherwise)
                _todo.push_back(node.otherwise.get());
        }

        void look(syntax::Match const& node) { lookAtArms(node.arms); }

        void look(syntax::TryWith const& node)
        {
            _todo.push_back(node.body.get());
            lookAtArms(node.arms);
        }

        void look(syntax::TryFinally const& node) { _todo.push_back(node.body.get()); }

        /// Everything else gives a value.
        template <typename Node>
        void look(Node const& /*node*/)
        {
        }

        void lookAtArms(std::span<syntax::Arm const> arms)
        {
            for (auto const& arm: arms)
                _todo.push_back(arm.body.get());
        }

        std::vector<syntax::Expr const*> _todo;
        bool _isFound = false;
    };

    /// Goes through a file, from the outside to the inside, with the place of each expression.
    class PlaceFinder
    {
      public:
        void visit(syntax::Stmt const& statement, CommandPlace /*place*/ = CommandPlace::Statement)
        {
            std::visit([&](auto const& node) { look(node); }, statement.node);
        }

        [[nodiscard]] Places take() && { return std::move(_places); }

      private:
        void visit(syntax::Expr const& expr, CommandPlace place)
        {
            if (std::holds_alternative<syntax::CommandExpr>(expr.node))
                _places.emplace(expr.id, place);
            std::visit([&](auto const& node) { lookInside(node, place); }, expr.node);
        }

        /// Patterns and types can have expressions in them, such as conditions.
        void visit(syntax::Pattern const& pattern, CommandPlace place) { visitParts(pattern, place); }

        void visit(syntax::TypeExpr const& type, CommandPlace place) { visitParts(type, place); }

        template <typename Part>
        void visitParts(Part const& part, CommandPlace place)
        {
            syntax::forEachChild(part, [&](auto const& child) { visit(child, place); });
        }

        /// Visits a node that has one part with another place than the rest, which are values.
        template <typename Part>
        void visitWithBody(Part const& part, syntax::Expr const& body, CommandPlace place)
        {
            syntax::forEachChild(part, [&](auto const& child) {
                visit(child, child.id == body.id ? place : CommandPlace::Value);
            });
        }

        // {{{ Statements

        void look(syntax::ExprStmt const& node) { visit(*node.expr, CommandPlace::Statement); }

        void look(syntax::Let const& node)
        {
            for (auto const& binding: node.bindings)
                look(binding);
        }

        void look(syntax::PropertyDecl const& node)
        {
            for (auto const& accessor: node.accessors)
                look(accessor.function);
        }

        void look(syntax::Binding const& binding)
        {
            visitWithBody(binding,
                          *binding.body,
                          binding.parameters.empty() ? CommandPlace::Value : CommandPlace::Result);
        }

        void look(syntax::ModuleDecl const& node) { visit(*node.body, CommandPlace::Statement); }

        void look(syntax::While const& node) { visitWithBody(node, *node.body, CommandPlace::Statement); }

        void look(syntax::For const& node) { visitWithBody(node, *node.body, CommandPlace::Statement); }

        template <typename Node>
        void look(Node const& node)
        {
            visitParts(node, CommandPlace::Value);
        }

        // }}}
        // {{{ Expressions

        void lookInside(syntax::Lambda const& node, CommandPlace /*place*/)
        {
            visitWithBody(node, *node.body, CommandPlace::Result);
        }

        void lookInside(syntax::LetIn const& node, CommandPlace place)
        {
            visitWithBody(node, *node.body, place);
        }

        void lookInside(syntax::Block const& node, CommandPlace place)
        {
            auto const statements = std::span { node.statements };
            for (auto const& statement: statements)
            {
                auto const* const last = &statement == &statements.back()
                                             ? std::get_if<syntax::ExprStmt>(&statement->node)
                                             : nullptr;
                if (last != nullptr)
                    visit(*last->expr, place);
                else
                    visit(*statement);
            }
        }

        void lookInside(syntax::If const& node, CommandPlace place)
        {
            // Without an `else` it has no value.
            auto const placeOfBranches = node.otherwise ? place : CommandPlace::Statement;
            for (auto const& branch: node.branches)
                visitWithBody(branch, *branch.body, placeOfBranches);
            if (node.otherwise)
                visit(*node.otherwise, place);
        }

        void lookInside(syntax::Match const& node, CommandPlace place)
        {
            visit(*node.subject, CommandPlace::Value);
            for (auto const& arm: node.arms)
                visitWithBody(arm, *arm.body, place);
        }

        void lookInside(syntax::TryWith const& node, CommandPlace place)
        {
            visit(*node.body, place == CommandPlace::Value ? place : CommandPlace::Statement);
            // The arms give what the body gives, and a command as a statement gives nothing.
            auto const placeOfArms = place == CommandPlace::Result && LastFinder::hasCommand(*node.body)
                                         ? CommandPlace::Statement
                                         : place;
            for (auto const& arm: node.arms)
                visitWithBody(arm, *arm.body, placeOfArms);
        }

        void lookInside(syntax::TryFinally const& node, CommandPlace place)
        {
            visit(*node.body, place);
            visit(*node.cleanup, CommandPlace::Statement);
        }

        void lookInside(syntax::Seq const& node, CommandPlace /*place*/)
        {
            visit(*node.body, CommandPlace::Statement);
        }

        template <typename Node>
        void lookInside(Node const& node, CommandPlace /*place*/)
        {
            visitParts(node, CommandPlace::Value);
        }

        // }}}

        Places _places;
    };
} // namespace

Places commandPlacesIn(syntax::File const& file)
{
    auto finder = PlaceFinder {};
    for (auto const& statement: file.statements)
        finder.visit(*statement);
    return std::move(finder).take();
}

BuiltinCommand const* builtinCommandOf(syntax::ProgramStage const& stage) noexcept
{
    auto const& parts = stage.program.parts;
    auto const isBare = stage.kind == syntax::ProgramKind::Name && parts.size() == 1
                        && parts.front().kind == syntax::WordPartKind::Text;
    return isBare ? findBuiltinCommand(parts.front().text) : nullptr;
}

} // namespace endo::frontend
