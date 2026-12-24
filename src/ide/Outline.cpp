// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <map>
#include <span>
#include <utility>
#include <variant>

#include <frontend/check/FileNames.hpp>
#include <frontend/syntax/LostNames.hpp>
#include <ide/Occurrences.hpp>
#include <ide/Outline.hpp>
#include <ide/SymbolType.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
    /// Makes the outline of a file.
    class OutlineMaker
    {
      public:
        explicit OutlineMaker(Analysis const& analysis): _analysis { analysis }
        {
            for (auto const& name: analysis.names())
                if (name.role == NameRole::Definition)
                    _symbols.emplace(startOf(name.range), name.symbol);
        }

        [[nodiscard]] std::vector<OutlineEntry> run(std::span<syntax::StmtPtr const> statements)
        {
            auto entries = std::vector<OutlineEntry> {};
            auto* const outside = std::exchange(_entries, &entries);
            for (auto const& statement: statements)
                add(*statement);
            _entries = outside;
            return entries;
        }

      private:
        void add(syntax::Stmt const& statement)
        {
            std::visit([&](auto const& node) { add(statement, node); }, statement.node);
        }

        void add(syntax::Stmt const& statement, syntax::Let const& let)
        {
            for (auto const& binding: let.bindings)
            {
                auto const& range = let.bindings.size() == 1 ? statement.range : binding.range;
                auto const kind = binding.parameters.empty() ? OutlineKind::Value : OutlineKind::Function;
                syntax::forEachName(*binding.target, [&](syntax::Pattern const& name) {
                    auto const& text = std::get<syntax::NamePattern>(name.node).name;
                    if (auto* const entry = add(text, kind, range, name.range);
                        entry != nullptr && kind == OutlineKind::Function)
                        entry->children = functionsIn(*binding.body);
                });
            }
        }

        void add(syntax::Stmt const& statement, syntax::PropertyDecl const& property)
        {
            add(property.name.name, OutlineKind::Property, statement.range, property.name.range);
        }

        void add(syntax::Stmt const& statement, syntax::ModuleDecl const& module)
        {
            if (auto* const entry =
                    add(module.name.name, OutlineKind::Module, statement.range, module.name.range))
                entry->children = run(statementsOf(module));
        }

        void add(syntax::Stmt const& statement, syntax::TypeDecl const& type)
        {
            auto const* const record = std::get_if<syntax::RecordDecl>(&type.definition);
            auto const* const choice = std::get_if<syntax::UnionDecl>(&type.definition);
            auto kind = OutlineKind::Alias;
            if (record != nullptr)
                kind = OutlineKind::Record;
            else if (choice != nullptr)
                kind = OutlineKind::Union;
            auto* const entry = add(type.name.name, kind, statement.range, type.name.range);
            if (entry == nullptr)
                return;
            auto* const outside = std::exchange(_entries, &entry->children);
            if (record != nullptr)
                for (auto const& field: record->fields)
                    add(field.name, OutlineKind::Field, field.range, nameAtStart(field.range, field.name));
            if (choice != nullptr)
                for (auto const& each: choice->cases)
                    add(each.name.name, OutlineKind::Case, each.range, each.name.range);
            _entries = outside;
        }

        /// All others define nothing.
        template <typename Node>
        void add(syntax::Stmt const& /*statement*/, Node const& /*node*/)
        {
        }

        /// @return The new entry, up to the next one; null if the name is none that is written.
        OutlineEntry* add(std::string const& name,
                          OutlineKind kind,
                          SourceRange const& range,
                          SourceRange const& nameRange)
        {
            if (!isWritten(name))
                return nullptr;
            auto const symbol = _symbols.find(startOf(nameRange));
            auto const type =
                symbol == _symbols.end() ? std::nullopt : shownTypeOf(_analysis, *symbol->second);
            _entries->push_back({ .name = name,
                                  .kind = kind,
                                  .type = type ? toString(*type) : std::string {},
                                  .range = range,
                                  .nameRange = nameRange,
                                  .children = {} });
            return &_entries->back();
        }

        /// @return The functions with a name that are defined in an expression, but not those inside of them.
        [[nodiscard]] std::vector<OutlineEntry> functionsIn(syntax::Expr const& expr)
        {
            auto entries = std::vector<OutlineEntry> {};
            auto* const outside = std::exchange(_entries, &entries);
            collectFrom(expr);
            _entries = outside;
            return entries;
        }

        template <typename Node>
        void collectFrom(Node const& node)
        {
            if constexpr (std::is_same_v<Node, syntax::Stmt>)
                if (auto const* const let = std::get_if<syntax::Let>(&node.node);
                    let != nullptr && !let->bindings.front().parameters.empty())
                {
                    add(node, *let);
                    return;
                }
            syntax::forEachChild(node, [&](auto const& child) { collectFrom(child); });
        }

        Analysis const& _analysis;
        std::map<SourcePosition, Symbol const*> _symbols; ///< By the places where they are defined.
        std::vector<OutlineEntry>* _entries {};           ///< Receives the entries.
    };

    /// Letters beyond ASCII are compared as they are.
    [[nodiscard]] constexpr char lowered(char letter) noexcept
    {
        return letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter - 'A' + 'a') : letter;
    }
} // namespace

std::vector<OutlineEntry> outlineOf(Analysis const& analysis)
{
    return OutlineMaker { analysis }.run(analysis.tree().statements);
}

bool isFoundBy(std::string_view name, std::string_view query)
{
    for (auto const letter: name)
        if (!query.empty() && lowered(letter) == lowered(query.front()))
            query.remove_prefix(1);
    return query.empty();
}

} // namespace endo::ide
