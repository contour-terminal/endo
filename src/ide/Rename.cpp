// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstdint>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <tuple>
#include <utility>
#include <variant>

#include <frontend/Fixes.hpp>
#include <frontend/Utf8.hpp>
#include <frontend/check/FileNames.hpp>
#include <frontend/syntax/TokenCursor.hpp>
#include <ide/OpenModules.hpp>
#include <ide/Rename.hpp>
#include <ide/TreeWalk.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
    /// Makes from the name of a type that of the function which tries to convert to it.
    constexpr auto TryPrefix = std::string_view { "try" };

    [[nodiscard]] std::string_view textIn(SourceLines const& lines, SourceRange const& range)
    {
        auto const start = lines.offsetOf(startOf(range));
        return std::string_view { lines.source() }.substr(start, lines.offsetOf(endOf(range)) - start);
    }

    // {{{ What cannot be renamed

    /// @return Whether something is a variable of the environment too, which others know by its name.
    [[nodiscard]] bool isExported(syntax::File const& file, SourceRange const& definition)
    {
        auto isFound = false;
        forEachNode(file, [&](auto const& node) {
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::Stmt>)
            {
                if (auto const* const let = std::get_if<syntax::Let>(&node.node);
                    let != nullptr && let->visibility == syntax::Visibility::Exported)
                    for (auto const& binding: let->bindings)
                        syntax::forEachName(*binding.target, [&](syntax::Pattern const& name) {
                            isFound = isFound || name.range == definition;
                        });
                if (auto const* const property = std::get_if<syntax::PropertyDecl>(&node.node);
                    property != nullptr && property->visibility == syntax::Visibility::Exported)
                    isFound = isFound || property->name.range == definition;
            }
        });
        return isFound;
    }

    /// @return The syntax tree of a file that an analysis knows; null if there is none.
    [[nodiscard]] syntax::File const* treeOf(Analysis const& analysis, std::filesystem::path const& file)
    {
        if (file == analysis.path())
            return &analysis.tree();
        auto const& modules = analysis.modules().modules;
        auto const found = std::ranges::find(modules, file, &ImportedModule::path);
        return found == modules.end() ? nullptr : &found->file;
    }

    /// @return Why a symbol cannot get another name; empty if it can.
    [[nodiscard]] std::string refusalOf(Analysis const& analysis, Symbol const& symbol)
    {
        if (symbol.kind == SymbolKind::Condition || symbol.name == "self" || !isWritten(symbol.name))
            return std::format("`{}` is a name of the language", symbol.name);
        if (!symbol.definition)
            return std::format("`{}` is built in", symbol.name);
        // An inline module has its name in the file.
        if (startOf(symbol.definition->range) == endOf(symbol.definition->range))
            return std::format("the module `{}` has the name of its file", symbol.name);
        auto const* const tree = treeOf(analysis, symbol.definition->file);
        if (tree != nullptr && isExported(*tree, symbol.definition->range))
            return std::format("`{}` is also a variable of the environment", symbol.name);
        return {};
    }

    /// @return Why something is no name that a program can define; empty if it is one.
    [[nodiscard]] std::string refusalOfName(std::string_view name)
    {
        auto const* const word = syntax::findWord(name);
        if (name.empty() || !syntax::isNameText(name))
            return std::format("`{}` is no name", printable(name, Tabs::Replace));
        if (word != nullptr && word->role != syntax::WordRole::Contextual)
            return std::format("`{}` is a word of the language", name);
        return {};
    }

    // }}}
    // {{{ Names that nobody knows

    /// @return Whether a name in the tree could stand for a symbol of a kind, if it is not known what it
    ///         stands for.
    [[nodiscard]] bool canStandFor(NodeRef const& node, SymbolKind kind)
    {
        if (auto const* const pattern = std::get_if<syntax::Pattern const*>(&node))
            return !std::holds_alternative<syntax::WildcardPattern>((*pattern)->node);
        if (std::holds_alternative<syntax::TypeExpr const*>(node))
            return kind == SymbolKind::Type || kind == SymbolKind::Module;
        if (auto const* const expr = std::get_if<syntax::Expr const*>(&node))
        {
            // The words of a command are only text.
            if (std::holds_alternative<syntax::CommandExpr>((*expr)->node))
                return false;
            return kind != SymbolKind::Local || !std::holds_alternative<syntax::Field>((*expr)->node);
        }
        return false;
    }

    /// Finds a place where a name stands of which it is not known what it means, so that it could be the one
    /// to be renamed. There are such names in conditions, and behind a mistake.
    [[nodiscard]] std::optional<SourceRange> unknownUseOf(Analysis const& analysis, Symbol const& symbol)
    {
        auto const isAround = [](SourceRange const& range, SourcePosition place) {
            return startOf(range) <= place && place < endOf(range);
        };
        auto const hasErrors =
            std::ranges::contains(analysis.diagnostics(), Severity::Error, &frontend::Diagnostic::severity);
        auto const& lines = analysis.lines();
        auto const text = std::string_view { lines.source() };
        auto const tried = std::string { TryPrefix }.append(symbol.name);
        auto offset = std::size_t { 0 };
        while (offset < text.size())
        {
            auto const start = offset;
            auto character = firstCharacterOf(text.substr(offset));
            offset += character.length;
            if (!syntax::isNameCharacter(character.value))
                continue;
            while (offset < text.size())
            {
                character = firstCharacterOf(text.substr(offset));
                if (!syntax::isNameCharacter(character.value))
                    break;
                offset += character.length;
            }
            auto const word = text.substr(start, offset - start);
            if (word != symbol.name && (symbol.kind != SymbolKind::Type || word != tried))
                continue;
            auto const place = lines.positionAt(start);
            auto const* const known = analysis.nameAt(place);
            if (known != nullptr && startOf(known->range) == place)
                continue;
            if (std::ranges::any_of(analysis.tree().comments,
                                    [&](auto const& comment) { return isAround(comment.range, place); }))
                continue;
            auto const nodes = analysis.nodesAt(place);
            auto const* const inner =
                nodes.empty() ? nullptr : std::get_if<syntax::Expr const*>(&nodes.back());
            if (inner != nullptr && std::holds_alternative<syntax::StringLit>((*inner)->node))
                continue;
            if (hasErrors || (!nodes.empty() && canStandFor(nodes.back(), symbol.kind)))
            {
                auto const end = lines.positionAt(offset);
                return SourceRange {
                    .line = place.line, .column = place.column, .endLine = end.line, .endColumn = end.column
                };
            }
        }
        return std::nullopt;
    }

    /// @return Whether a file imports another one, directly or not.
    [[nodiscard]] bool imports(Analysis const& analysis, std::optional<std::filesystem::path> const& file)
    {
        return file && std::ranges::contains(analysis.modules().modules, *file, &ImportedModule::path);
    }

    // }}}
    // {{{ The changes

    /// The changes in a file, and where its names are afterwards.
    struct ChangedFile
    {
        std::vector<TextEdit> edits; ///< The changes.
        std::string text;            ///< The new text.
        /// The byte where each name of NameAt starts in the new text, in the order of Analysis::names().
        std::vector<std::size_t> starts;
    };

    /// Changes one file.
    /// @param symbol The symbol of this file that gets the new name; null if the file does not mention it.
    /// @return The changes; nothing if a name is not written as expected.
    [[nodiscard]] std::optional<ChangedFile> changed(Analysis const& analysis,
                                                     Symbol const* symbol,
                                                     std::string const& newName)
    {
        auto const& lines = analysis.lines();
        auto const names = analysis.names();
        auto result = ChangedFile {};
        // What stands in front of the name in the text that replaces it.
        auto fronts = std::vector<std::size_t>(names.size());
        auto index = std::size_t { 0 };
        while (index < names.size())
        {
            auto const& name = names[index];
            // A bare field in braces is two names at one place, the variable first.
            auto const isBare = index + 1 < names.size() && names[index + 1].range == name.range;
            auto const* const field = isBare ? &names[index + 1] : nullptr;
            auto const count = std::size_t { isBare ? 2U : 1U };
            if (name.symbol == symbol || (field != nullptr && field->symbol == symbol))
            {
                auto const written = textIn(lines, name.range);
                auto const isTried = symbol->kind == SymbolKind::Type
                                     && written == std::string { TryPrefix }.append(symbol->name);
                if (written != symbol->name && !isTried)
                    return std::nullopt;
                auto text = isTried ? std::string { TryPrefix }.append(newName) : newName;
                if (field != nullptr && (name.symbol != symbol || field->symbol != symbol))
                {
                    auto const isField = field->symbol == symbol;
                    auto const& front = isField ? newName : symbol->name;
                    constexpr auto Equals = std::string_view { " = " };
                    text = std::format("{}{}{}", front, Equals, isField ? symbol->name : newName);
                    fronts[index] = front.size() + Equals.size();
                }
                result.edits.push_back({ .range = name.range, .text = std::move(text) });
            }
            index += count;
        }

        auto const whole = Diagnostic { .severity = {},
                                        .message = {},
                                        .file = {},
                                        .range = {},
                                        .hint = {},
                                        .cause = {},
                                        .fix = result.edits };
        auto corrected = correctText(lines.source(), std::span { &whole, 1 });
        result.text = std::move(corrected.text);
        for (auto const& [name, front]: std::views::zip(names, fronts))
            result.starts.push_back(movedOffset(corrected.parts, lines.offsetOf(startOf(name.range)))
                                    + front);
        return result;
    }

    // }}}
    // {{{ The proof that nothing else has changed

    /// @return The kinds of all nodes of a file with the number of those directly below each.
    [[nodiscard]] std::vector<std::tuple<std::size_t, std::size_t>> shapeOf(syntax::File const& file)
    {
        auto shape = std::vector<std::tuple<std::size_t, std::size_t>> {};
        forEachNode(file, [&](auto const& node) {
            auto below = std::size_t { 0 };
            syntax::forEachChild(node, [&](auto const& /*child*/) { ++below; });
            shape.emplace_back(node.node.index(), below);
        });
        return shape;
    }

    [[nodiscard]] std::size_t errorsIn(Analysis const& analysis)
    {
        return static_cast<std::size_t>(
            std::ranges::count(analysis.diagnostics(), Severity::Error, &frontend::Diagnostic::severity));
    }

    /// Compares a file with what it was before.
    class Comparison
    {
      public:
        /// @param renamed The symbol of the old file with the new name; null if the file does not mention it.
        /// @param kind What was renamed.
        Comparison(Analysis const& before, Analysis const& after, Symbol const* renamed, SymbolKind kind):
            _before { before }, _after { after }, _renamed { renamed }, _kind { kind }
        {
        }

        /// @param starts See ChangedFile::starts.
        /// @return Whether each name stands for the same thing as before.
        [[nodiscard]] bool isSame(std::span<std::size_t const> starts)
        {
            if (errorsIn(_before) != errorsIn(_after) || shapeOf(_before.tree()) != shapeOf(_after.tree())
                || _before.names().size() != _after.names().size())
                return false;
            auto const old = sorted(_before.names(), starts);
            auto const places = _after.names() | std::views::transform([&](NameAt const& name) {
                                    return _after.lines().offsetOf(startOf(name.range));
                                })
                                | std::ranges::to<std::vector>();
            auto const now = sorted(_after.names(), places);
            return std::ranges::all_of(std::views::zip(old, now), [this](auto const& pair) {
                auto const& [left, right] = pair;
                return left.start == right.start && left.name->role == right.name->role
                       && isPair(*left.name->symbol, *right.name->symbol);
            });
        }

      private:
        /// A name with the byte where it starts in the new text.
        struct Placed
        {
            std::size_t start = 0;
            NameAt const* name {}; ///< Never null.
        };

        [[nodiscard]] static std::vector<Placed> sorted(std::span<NameAt const> names,
                                                        std::span<std::size_t const> starts)
        {
            auto result = std::views::zip(starts, names) | std::views::transform([](auto const& each) {
                              return Placed { .start = std::get<0>(each), .name = &std::get<1>(each) };
                          })
                          | std::ranges::to<std::vector>();
            // The variable and the field of a bare name are at one place.
            std::ranges::stable_sort(result, {}, [](Placed const& each) {
                return std::pair { each.start, each.name->symbol->kind == SymbolKind::Field };
            });
            return result;
        }

        /// @return Whether two symbols are the same thing before and after, as at all places so far.
        [[nodiscard]] bool isPair(Symbol const& before, Symbol const& after)
        {
            auto const [found, isNew] = _now.try_emplace(&before, &after);
            auto const [back, isNewToo] = _then.try_emplace(&after, &before);
            if (!isNew || !isNewToo)
                return found->second == &after && back->second == &before;
            return before.kind == after.kind && (&before == _renamed || before.name == after.name)
                   && isSamePlace(before.definition, after.definition)
                   && isSameOwner(before.owner, after.owner) && isSameBuiltin(before.target, after.target);
        }

        [[nodiscard]] static bool isSamePlace(std::optional<DefinitionPlace> const& before,
                                              std::optional<DefinitionPlace> const& after)
        {
            // Where it is in the file has been compared there.
            return before.has_value() == after.has_value()
                   && (!before || (before->file == after->file && before->range.line == after->range.line));
        }

        /// The union or record can be what was renamed, or be in a module that was.
        [[nodiscard]] bool isSameOwner(std::optional<TypeRef> const& before,
                                       std::optional<TypeRef> const& after) const
        {
            if (before.has_value() != after.has_value())
                return false;
            return !before || *before == *after
                   || (before->module == after->module
                       && (_kind == SymbolKind::Type || _kind == SymbolKind::Module));
        }

        [[nodiscard]] static bool isSameBuiltin(std::optional<Target> const& before,
                                                std::optional<Target> const& after)
        {
            auto const* const builtin = before ? std::get_if<BuiltinRef>(&*before) : nullptr;
            auto const* const now = after ? std::get_if<BuiltinRef>(&*after) : nullptr;
            return builtin == nullptr || now == nullptr ? builtin == now : builtin->name == now->name;
        }

        Analysis const& _before;
        Analysis const& _after;
        Symbol const* _renamed;
        SymbolKind _kind;
        std::map<Symbol const*, Symbol const*> _now;  ///< The new symbol of each old one.
        std::map<Symbol const*, Symbol const*> _then; ///< The other way round.
    };

    // }}}
} // namespace

std::expected<RenameTarget, std::string> renameTargetAt(Analysis const& analysis, SourcePosition position)
{
    auto const* const name = analysis.nameAt(position);
    if (name == nullptr)
        return std::unexpected { "there is no name here" };
    auto const& symbol = *name->symbol;
    if (auto refusal = refusalOf(analysis, symbol); !refusal.empty())
        return std::unexpected { std::move(refusal) };
    auto target = RenameTarget { .range = name->range, .name = symbol.name };
    if (symbol.kind == SymbolKind::Type && textIn(analysis.lines(), name->range) != symbol.name)
        target.range.column += static_cast<uint32_t>(TryPrefix.size());
    return target;
}

std::expected<std::vector<FileEdits>, std::string> rename(RenameScope const& scope,
                                                          std::size_t file,
                                                          SourcePosition position,
                                                          std::string_view newName)
{
    auto const& analysis = *scope.files[file].analysis;
    auto const target = renameTargetAt(analysis, position);
    if (!target)
        return std::unexpected { target.error() };
    if (auto refusal = refusalOfName(newName); !refusal.empty())
        return std::unexpected { std::move(refusal) };
    auto result = std::vector<FileEdits> {};
    if (newName == target->name)
        return result;

    auto const& symbol = *analysis.nameAt(position)->symbol;
    auto const key = SymbolKey { symbol, scope.modules };
    if (!std::ranges::contains(
            scope.files, key.file(), [](ProjectFile const& each) { return std::optional { each.path }; }))
        return std::unexpected { std::format(
            "`{}` is defined in {}, which does not belong to the open folder",
            target->name,
            pathForMessage(symbol.definition->file)) };

    auto texts = OpenModules { scope.modules };
    auto changes = std::vector<ChangedFile> {};
    auto symbols = std::vector<Symbol const*> {};
    auto const isElsewhere = isSeenByOthers(symbol, analysis.path());
    for (auto const index: std::views::iota(std::size_t { 0 }, scope.files.size()))
    {
        auto const& each = scope.files[index];
        // A local is no matter of other files, whatever they have at that place.
        auto const* const other = isElsewhere ? key.findIn(*each.analysis) : nullptr;
        symbols.push_back(index == file ? &symbol : other);
        // Another file can have something of that name and nothing to do with this one.
        if (symbols.back() != nullptr || (isElsewhere && imports(*each.analysis, key.file())))
            if (auto const unknown = unknownUseOf(*each.analysis, symbol))
                return std::unexpected { std::format("{}:{}: it is not known whether this `{}` is the same",
                                                     pathForMessage(each.path),
                                                     unknown->line,
                                                     target->name) };
        auto change = changed(*each.analysis, symbols.back(), std::string { newName });
        if (!change)
            return std::unexpected { std::format(
                "`{}` is written in another way in {}", target->name, pathForMessage(each.path)) };
        if (!change->edits.empty())
        {
            texts.set(each.path, change->text);
            result.push_back({ .file = index, .edits = change->edits });
        }
        changes.push_back(*std::move(change));
    }

    auto analyzer = Analyzer { scope.catalogue, texts, scope.effects };
    for (auto const& [each, change, own]: std::views::zip(scope.files, changes, symbols))
    {
        auto const after = analyzer.analyze(each.analysis->path(), change.text);
        if (!Comparison { *each.analysis, after, own, symbol.kind }.isSame(change.starts))
            return std::unexpected { std::format(
                "with the name `{}`, {} would mean something else", newName, pathForMessage(each.path)) };
    }
    return result;
}

} // namespace endo::ide
