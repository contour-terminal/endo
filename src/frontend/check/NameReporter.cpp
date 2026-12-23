// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <iterator>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/ClosestName.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/NameReporter.hpp>
#include <frontend/syntax/Table.hpp>
#include <frontend/syntax/TokenCursor.hpp>

namespace endo::frontend
{

namespace
{
    constexpr auto Values = std::array { NameKind::Value, NameKind::Case, NameKind::Type };

    /// The words that start a clause.
    constexpr auto ClauseWords =
        std::to_array<std::string_view>({ "decreases", "ensures", "invariant", "requires", "uses" });

    /// A type that has another name than before.
    struct RenamedType
    {
        std::string_view before; ///< The name that people know.
        std::string_view name;   ///< The name here.
    };

    constexpr auto RenamedTypes = std::to_array<RenamedType>({
        { .before = "float", .name = "f64" },
        { .before = "int", .name = "i64" },
        { .before = "string", .name = "str" },
    });

    /// What a file with the name of a script is.
    struct FileText
    {
        typedtree::FileKind kind; ///< The kind of the file.
        std::string_view text;    ///< What the message calls it.
    };

    constexpr auto FileTexts = std::to_array<FileText>({
        { .kind = typedtree::FileKind::Script, .text = "a script" },
        { .kind = typedtree::FileKind::Session, .text = "a session file" },
    });

    /// @return What an unknown name could have been.
    [[nodiscard]] std::string_view textOf(NameKind kind)
    {
        constexpr auto Texts = std::to_array<std::string_view>({ "name", "case", "type", "module", "name" });
        return std::span { Texts }[static_cast<std::size_t>(kind)];
    }

    [[nodiscard]] std::string didYouMean(std::string const& name)
    {
        return name.empty() ? std::string {} : std::format("did you mean '{}'?", name);
    }

    /// @return The name of the module in `import name`, also with dots; empty if it is something else.
    [[nodiscard]] std::string moduleNameIn(syntax::Expr const& expr)
    {
        if (auto const* const name = std::get_if<syntax::Name>(&expr.node))
            return name->name;
        auto const* const field = std::get_if<syntax::Field>(&expr.node);
        if (field == nullptr)
            return {};
        auto const base = moduleNameIn(*field->base);
        return base.empty() ? base : std::format("{}.{}", base, field->name);
    }

    /// @return A name with a capital first letter.
    [[nodiscard]] std::string capitalized(std::string name)
    {
        auto& first = name.front();
        first = static_cast<char>(std::toupper(static_cast<unsigned char>(first)));
        return name;
    }
} // namespace

std::string joined(std::span<std::string_view const> parts)
{
    auto text = std::string { parts.front() };
    for (auto const part: parts.subspan(1))
        std::format_to(std::back_inserter(text), ".{}", part);
    return text;
}

std::vector<std::string_view> partsOf(std::string_view name)
{
    auto parts = std::vector<std::string_view> {};
    for (auto dot = name.find('.'); dot != std::string_view::npos; dot = name.find('.'))
    {
        parts.push_back(name.substr(0, dot));
        name.remove_prefix(dot + 1);
    }
    parts.push_back(name);
    return parts;
}

std::string NameReporter::closestTo(std::string_view name, std::span<NameKind const> kinds) const
{
    auto closest = ClosestName { name };
    if (!_errors.shouldSuggest())
        return {};
    if (std::ranges::contains(kinds, NameKind::Value))
        for (auto const local: _locals.names())
            closest.consider(local);
    _lookup.consider(closest, kinds);
    return closest.best();
}

bool NameReporter::isKnown(std::string_view name) const
{
    return _locals.find(name) != nullptr
           || _lookup.find(std::array { name }, Values).result == LookupResult::Found;
}

bool NameReporter::isLikelyProgram(std::string_view name) const
{
    auto const isRemoved = syntax::findRow(removedFunctions(), name, &RemovedFunction::name) != nullptr;
    auto const isUpper = [](char letter) {
        return letter >= 'A' && letter <= 'Z';
    };
    auto const dash = name.find('-');
    return !isRemoved && std::ranges::none_of(name, isUpper) && !std::ranges::contains(ClauseWords, name)
           && (dash == std::string_view::npos || !isKnown(name.substr(0, dash)))
           && closestTo(name, Values).empty();
}

bool NameReporter::reportModuleWord(syntax::Call const& call)
{
    auto const* const word = std::get_if<syntax::Name>(&call.callee->node);
    auto const& argument = *call.arguments.front();
    auto const name = moduleNameIn(argument);
    if (word == nullptr || name.empty())
        return false;
    if (word->name == "open")
    {
        _errors.add(argument.range,
                    std::format("'{}' is not the name of a module", name),
                    "the name of a module starts with a capital letter");
        return true;
    }
    if (word->name != "import")
        return false;
    auto const kind = fileKindOf(std::format("{}{}", name, EndoExtension));
    auto const* const text = syntax::findRow(FileTexts, kind, &FileText::kind);
    _errors.add(
        argument.range,
        std::format("'{}' is {} and cannot be imported", name, text == nullptr ? "no module" : text->text),
        std::format("the file of a module has a name with a capital first letter, such as {}{}",
                    capitalized(name),
                    EndoExtension));
    return true;
}

bool NameReporter::reportOpen(SourceRange range, std::string_view name, std::span<OpenDefinition const> open)
{
    auto const innermostFirst = open | std::views::reverse;
    auto const found = std::ranges::find(innermostFirst, name, &OpenDefinition::name);
    if (found == innermostFirst.end())
        return false;
    auto const isFunction = found->kind == DefinitionKind::Function;
    if (!found->isCurrent)
        _errors.add(range,
                    std::format("'{}' cannot be used in the 'let' that defines it", name),
                    isFunction ? "to let the functions use each other, write let rec"
                               : "write a definition of its own for it, above this line");
    else if (isFunction)
        _errors.add(range,
                    std::format("unknown name '{}'", name),
                    std::format("to use a function in its own definition, write let rec {}", name));
    else
        _errors.add(range, std::format("'{}' is used in its own definition", name));
    return true;
}

bool NameReporter::reportSpecial(SourceRange range, std::string const& name)
{
    if (auto const* const removed = syntax::findRow(removedFunctions(), name, &RemovedFunction::name))
    {
        _errors.add(
            range,
            std::format("'{}' was removed", name),
            syntax::filled(removed->kind == ReplacementKind::Function ? "write {}" : "write it as in {}",
                           removed->replacement));
        return true;
    }
    if (std::ranges::contains(ClauseWords, name))
    {
        _errors.add(range,
                    std::format("unknown name '{}'", name),
                    "write the clause on a line of its own, in front of the '='");
        _errors.mute(); // The rest of the clause has names that are only known in a clause.
        return true;
    }
    if (auto const dash = name.find('-'); dash != std::string::npos && isKnown(name.substr(0, dash)))
    {
        _errors.add(range,
                    std::format("unknown name '{}'", name),
                    std::format("write {} - {}", name.substr(0, dash), name.substr(dash + 1)));
        return true;
    }
    return false;
}

void NameReporter::reportMissing(SourceRange range,
                                 std::span<std::string_view const> parts,
                                 std::span<NameKind const> kinds,
                                 Lookup const& lookup)
{
    auto const isValue = std::ranges::contains(kinds, NameKind::Value);
    if (isValue && reportSpecial(range, joined(parts)))
        return;
    auto const name = parts[lookup.used - 1];
    if (lookup.module != nullptr)
    {
        _errors.add(range,
                    std::format("the {} '{}' has no {}'{}'",
                                textOf(lookup.container),
                                lookup.module->path(),
                                lookup.container == NameKind::Type ? "case " : "",
                                name),
                    [&] {
                        auto closest = ClosestName { name };
                        if (_errors.shouldSuggest())
                            considerNames(closest, *lookup.module, kinds, Audience::Public);
                        return didYouMean(closest.best());
                    });
        return;
    }
    if (kinds.front() == NameKind::Module || (parts.size() > 1 && syntax::isCapitalized(name)))
    {
        constexpr auto Modules = std::array { NameKind::Module };
        auto const module = joined(kinds.front() == NameKind::Module ? parts : parts.first(parts.size() - 1));
        _errors.add(range, std::format("unknown module '{}'", module), [&] {
            auto const closest = closestTo(name, Modules);
            return closest.empty() ? std::format("write import {} first", module) : didYouMean(closest);
        });
        return;
    }
    _errors.add(range, std::format("unknown {} '{}'", textOf(kinds.front()), name), [&] {
        if (auto const* const renamed = syntax::findRow(RenamedTypes, name, &RenamedType::before);
            renamed != nullptr && kinds.front() == NameKind::Type)
            return std::format("write {}", renamed->name);
        return didYouMean(closestTo(name, kinds));
    });
}

void NameReporter::report(SourceRange range,
                          std::span<std::string_view const> parts,
                          std::span<NameKind const> kinds,
                          Lookup const& lookup,
                          std::span<OpenDefinition const> open)
{
    auto const isUndefined = lookup.result == LookupResult::Missing || lookup.result == LookupResult::Later;
    if (isUndefined && lookup.module == nullptr && std::ranges::contains(kinds, NameKind::Value)
        && reportOpen(range, parts.front(), open))
        return;
    switch (lookup.result)
    {
        case LookupResult::Found:
        case LookupResult::Lost: return;
        case LookupResult::Missing: reportMissing(range, parts, kinds, lookup); return;
        case LookupResult::Later:
            _errors.add(range,
                        std::format("'{}' is defined further down", joined(parts.first(lookup.used))),
                        "move its definition above this line");
            return;
        case LookupResult::Private: {
            auto const path = std::string_view { lookup.entry->path };
            auto const dot = path.rfind('.');
            _errors.add(range,
                        std::format("'{}' is private in the module '{}'",
                                    path.substr(dot + 1),
                                    path.substr(0, std::min(dot, path.size()))));
            return;
        }
        case LookupResult::Ambiguous:
            _errors.add(range,
                        syntax::filled(lookup.entry->kind == NameKind::Case
                                           ? "more than one type has a case '{}'"
                                           : "'{}' is in more than one opened module",
                                       parts[lookup.used - 1]),
                        std::format("write {} or {}", lookup.entry->path, lookup.other->path));
            return;
    }
}

} // namespace endo::frontend
