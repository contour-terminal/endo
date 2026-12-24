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

#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/ClosestName.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/NameReporter.hpp>
#include <frontend/check/PropertyHints.hpp>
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

    /// What the names of the properties of the AI features start with.
    constexpr auto AgentPrefix = std::string_view { "agent_" };

    /// Modules that functions have in other languages, and which here stand without a module.
    constexpr auto UnneededModules = std::to_array<std::string_view>({ "Array", "List", "String" });

    /// What to write instead of a type that cannot be called.
    struct TypeHint
    {
        TypeForm form;         ///< What the type is.
        std::string_view name; ///< Its name; empty for all others of this form.
        std::string_view text; ///< The hint.
    };

    constexpr auto TypeHints = std::to_array<TypeHint>({
        { .form = TypeForm::Other, .name = "str", .text = "convert a value with 'toText'" },
        { .form = TypeForm::Record, .name = {}, .text = "it is a record, write its fields in braces" },
        { .form = TypeForm::Union, .name = {}, .text = "it is a union, write one of its cases" },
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

    /// @return The file that defines a name, for a message.
    [[nodiscard]] std::string fileOf(NameEntry const& entry)
    {
        auto const end = entry.home.find(':');
        return end == std::string::npos ? "this file" : fileOfModule(entry.home.substr(0, end));
    }

    /// @return A name with a capital first letter.
    [[nodiscard]] std::string capitalized(std::string name)
    {
        auto& first = name.front();
        first = static_cast<char>(std::toupper(static_cast<unsigned char>(first)));
        return name;
    }

    /// The hint for a removed function; `{}` stands for what replaces it.
    constexpr std::string_view hintFor(ReplacementKind kind)
    {
        switch (kind)
        {
            case ReplacementKind::Function: return "write {}";
            case ReplacementKind::Field: return "write it as in {}";
            case ReplacementKind::Advice: return "{}";
        }
        return "{}";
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

bool NameReporter::takeSearch()
{
    return _searches++ < MaxSearches;
}

std::string NameReporter::closestTo(std::string_view name, std::span<NameKind const> kinds)
{
    auto const [position, isNew] = _closest.try_emplace({ std::string { name }, kinds.front() });
    if (!isNew || !takeSearch())
        return position->second;
    auto closest = ClosestName { name };
    if (std::ranges::contains(kinds, NameKind::Value))
        for (auto const local: _locals.names())
            closest.consider(local);
    _lookup.consider(closest, kinds);
    position->second = closest.best();
    return position->second;
}

bool NameReporter::isKnown(std::string_view name) const
{
    return _locals.find(name) != nullptr
           || _lookup.find(std::array { name }, Values).result == LookupResult::Found;
}

void NameReporter::reportTypeAsValue(SourceRange range,
                                     std::span<std::string_view const> parts,
                                     NameEntry const& type,
                                     IsCalled isCalled)
{
    auto const name = joined(parts);
    auto const rows = std::span { TypeHints };
    auto const row = std::ranges::find_if(rows, [&](TypeHint const& hint) {
        return hint.form == type.form && (hint.name.empty() || hint.name == name);
    });
    _errors.add(
        range,
        parts.front(),
        std::format("'{}' is a type, not a {}", name, isCalled == IsCalled::Yes ? "function" : "value"),
        row == rows.end() ? std::string_view {} : row->text);
}

bool NameReporter::canBeProgram(std::string_view name) const
{
    auto const isRemoved = syntax::findRow(removedFunctions(), name, &RemovedFunction::name) != nullptr;
    auto const isRenamed = syntax::findRow(RenamedTypes, name, &RenamedType::before) != nullptr;
    auto const isUpper = [](char letter) {
        return letter >= 'A' && letter <= 'Z';
    };
    auto const isProperty = syntax::findRow(ShellProperties, name, &ShellProperty::before) != nullptr
                            || name.starts_with(AgentPrefix);
    if (isRemoved || isRenamed || isProperty || std::ranges::any_of(name, isUpper)
        || std::ranges::contains(ClauseWords, name) || knownStart(name) > 0)
        return false;
    return true;
}

bool NameReporter::isLikelyProgram(std::string_view name)
{
    return canBeProgram(name) && (findBuiltinCommand(name) != nullptr || closestTo(name, Values).empty());
}

std::size_t NameReporter::knownStart(std::string_view name) const
{
    constexpr auto MaxDashes = 16;
    auto end = name.size();
    for ([[maybe_unused]] auto const attempt: std::views::iota(0, MaxDashes))
    {
        if (isKnown(name.substr(0, end)))
            return end;
        end = name.substr(0, end).rfind('-');
        if (end == std::string_view::npos)
            break;
    }
    return 0;
}

/// @return A name such as `a-b-c` as a subtraction, `a - b - c`; with `a-b - c` if there is an `a-b`.
std::string NameReporter::separated(std::string_view name) const
{
    auto text = std::string {};
    while (!name.empty())
    {
        auto const known = knownStart(name);
        auto const end = known > 0 ? known : std::min(name.find('-'), name.size());
        std::format_to(std::back_inserter(text), "{}{}", text.empty() ? "" : " - ", name.substr(0, end));
        name.remove_prefix(std::min(end + 1, name.size()));
    }
    return text;
}

/// @param module A module that is not known.
/// @param name The name that was looked for in it.
/// @param isMember Whether `name` can be a function; else it is the module.
std::string NameReporter::moduleHint(std::string const& module, std::string_view name, bool isMember)
{
    constexpr auto Modules = std::array { NameKind::Module };
    constexpr auto Functions = std::array { NameKind::Value };
    auto const last = partsOf(module).back();
    if (auto const closest = closestTo(last, Modules); !closest.empty())
        return didYouMean(closest);
    if (isMember && std::ranges::contains(UnneededModules, last))
    {
        auto lower = std::string { last };
        std::ranges::transform(lower, lower.begin(), [](unsigned char letter) {
            return static_cast<char>(std::tolower(letter));
        });
        // `String.length` is what was `string_length`.
        auto const* const removed =
            syntax::findRow(removedFunctions(), std::format("{}_{}", lower, name), &RemovedFunction::name);
        if (removed != nullptr)
            return std::format("write {}", removed->replacement);
        auto const found = _lookup.find(std::array { name }, Functions);
        if (found.result == LookupResult::Found && found.entry->target
            && std::holds_alternative<BuiltinRef>(*found.entry->target))
            return std::format("write {}", name);
    }
    return std::format("write import {} first", module);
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
                    name,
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
        name,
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
    if (found->kind == DefinitionKind::Property)
    {
        _errors.add(range,
                    name,
                    std::format("'{}' is used in its own definition", name),
                    "a 'set' can read it if the 'get' stands in front of it");
        return true;
    }
    auto const isFunction = found->kind == DefinitionKind::Function;
    if (!found->isCurrent)
        _errors.add(range,
                    name,
                    std::format("'{}' cannot be used in the 'let' that defines it", name),
                    isFunction ? "to let the functions use each other, write let rec"
                               : "write a definition of its own for it, above this line");
    else if (isFunction)
        _errors.add(range,
                    name,
                    std::format("unknown name '{}'", name),
                    std::format("to use a function in its own definition, write let rec {}", name));
    else
        _errors.add(range, name, std::format("'{}' is used in its own definition", name));
    return true;
}

bool NameReporter::isAgentSetting(std::string_view name) const noexcept
{
    return _access != PropertyAccess::None && name.starts_with(AgentPrefix);
}

bool NameReporter::reportFormerProperty(SourceRange range, std::string_view name, syntax::Expr const* value)
{
    auto const* const property = syntax::findRow(ShellProperties, name, &ShellProperty::before);
    if (property == nullptr)
        return false;
    _errors.add(range, name, std::format("'{}' has another name now", name), [&] {
        return hintForFormerName(*property, _catalogue, value, _access);
    });
    return true;
}

bool NameReporter::reportCase(SourceRange range, std::string_view property, std::string_view name)
{
    auto const* const row = findShellProperty(property);
    auto const hint = row == nullptr ? std::string {} : hintForCase(*row, _catalogue, name);
    if (hint.empty())
        return false;
    _errors.add(range, name, std::format("unknown name '{}'", name), hint);
    return true;
}

bool NameReporter::reportShellName(SourceRange range, NameEntry const& entry, IsAssigned isAssigned)
{
    auto const& target = entry.target ? entry.target : entry.setter;
    if (!target || !std::holds_alternative<BuiltinRef>(*target))
        return false;
    auto const isFunction = std::ranges::contains(SessionFunctions, std::string_view { entry.path });
    if (!isFunction && !entry.isProperty)
        return false;
    // The name of its module, as in NameErrors::add().
    auto const name = std::string_view { entry.path }.substr(0, entry.path.find('.'));
    if (_access == PropertyAccess::None)
        _errors.add(range,
                    name,
                    std::format("'{}' belongs to the shell and can only be used in init.endo", entry.path),
                    "move it there");
    else if (isFunction && _access == PropertyAccess::ReadOnly)
        _errors.add(
            range, name, std::format("a completer cannot use '{}'", entry.path), "call it in init.endo");
    else if (isFunction)
        return false;
    else if (isAssigned == IsAssigned::Yes && !entry.setter)
        _errors.add(range, name, std::format("'{}' can only be read", entry.path));
    else if (isAssigned == IsAssigned::Yes && _access == PropertyAccess::ReadOnly)
        _errors.add(
            range, name, std::format("a completer cannot set '{}'", entry.path), "set it in init.endo");
    else if (isAssigned == IsAssigned::No && !entry.target)
        _errors.add(range,
                    name,
                    std::format("'{}' can only be set", entry.path),
                    "define the function with 'let', and call it here");
    else
        return false;
    return true;
}

bool NameReporter::reportSpecial(SourceRange range, std::string const& name)
{
    if (reportFormerProperty(range, name, nullptr))
        return true;
    if (name.starts_with(AgentPrefix))
    {
        _errors.add(range, name, std::format("unknown name '{}'", name), NoAgent);
        return true;
    }
    if (auto const* const removed = syntax::findRow(removedFunctions(), name, &RemovedFunction::name))
    {
        _errors.add(range,
                    name,
                    std::format("'{}' was removed", name),
                    syntax::filled(hintFor(removed->kind), removed->replacement));
        return true;
    }
    if (auto const* const renamed = syntax::findRow(RenamedTypes, name, &RenamedType::before))
    {
        _errors.add(
            range, name, std::format("unknown name '{}'", name), std::format("write {}", renamed->name));
        return true;
    }
    if (std::ranges::contains(ClauseWords, name))
    {
        _errors.add(range,
                    name,
                    std::format("unknown name '{}'", name),
                    "write the clause on a line of its own, in front of the '='");
        _errors.mute(); // The rest of the clause has names that are only known in a clause.
        return true;
    }
    if (knownStart(name) > 0)
    {
        _errors.add(
            range, name, std::format("unknown name '{}'", name), std::format("write {}", separated(name)));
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
        _errors.add(
            range,
            parts.front(),
            std::format("the {} '{}' has no {}'{}'",
                        textOf(lookup.container),
                        lookup.module->path(),
                        lookup.container == NameKind::Type && syntax::isCapitalized(name) ? "case " : "",
                        name),
            [&] {
                auto closest = ClosestName { name };
                if (takeSearch())
                    considerNames(closest, *lookup.module, kinds, Audience::Public, PartPlace::Behind);
                auto const* const property =
                    syntax::findRow(ShellProperties, lookup.module->path(), &ShellProperty::type);
                return closest.best().empty() && property != nullptr ? casesHint(*property, _catalogue)
                                                                     : didYouMean(closest.best());
            });
        return;
    }
    if (kinds.front() == NameKind::Module || (parts.size() > 1 && syntax::isCapitalized(name)))
    {
        auto const isModule = kinds.front() == NameKind::Module;
        auto const module = joined(isModule ? parts : parts.first(parts.size() - 1));
        _errors.add(range, name, std::format("unknown module '{}'", module), [&] {
            return moduleHint(module, parts.back(), isValue);
        });
        return;
    }
    _errors.add(range, name, std::format("unknown {} '{}'", textOf(kinds.front()), name), [&] {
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
    // A later definition of the name that is just being defined is another one.
    auto const innermost =
        std::ranges::find(open | std::views::reverse, parts[lookup.used - 1], &OpenDefinition::name);
    auto const isPartner = innermost != open.rend() && !innermost->isCurrent;
    auto const isUndefined =
        lookup.result == LookupResult::Missing || (lookup.result == LookupResult::Later && isPartner);
    auto const isInCurrent = lookup.module == nullptr || lookup.module == &_lookup.current();
    if (isUndefined && isInCurrent && std::ranges::contains(kinds, NameKind::Value)
        && reportOpen(range, parts[lookup.used - 1], open))
        return;
    switch (lookup.result)
    {
        case LookupResult::Found: return;
        case LookupResult::Lost:
            _lost.push_back({ .range = range, .name = joined(parts.first(lookup.used)) });
            return;
        case LookupResult::Missing: reportMissing(range, parts, kinds, lookup); return;
        case LookupResult::Later:
            _errors.add(range,
                        parts.front(),
                        std::format("'{}' is defined further down", joined(parts.first(lookup.used))),
                        "move its definition above this line");
            return;
        case LookupResult::Private: {
            auto const path = std::string_view { lookup.entry->path };
            auto const dot = path.rfind('.');
            _errors.add(range,
                        parts.front(),
                        std::format("'{}' is private in the module '{}'",
                                    path.substr(dot + 1),
                                    path.substr(0, std::min(dot, path.size()))));
            return;
        }
        case LookupResult::Ambiguous:
            if (isTryFunction(*lookup.entry) && lookup.other->kind == NameKind::Type)
            {
                auto const path = std::string_view { lookup.other->path };
                _errors.add(
                    range,
                    parts.front(),
                    std::format("'{}' is in more than one opened module", path.substr(path.rfind('.') + 1)),
                    std::format("write {}", lookup.entry->path));
                return;
            }
            if (lookup.entry->path == lookup.other->path)
            {
                _errors.add(range,
                            parts.front(),
                            std::format("'{}' is defined in {} and in {}",
                                        parts[lookup.used - 1],
                                        fileOf(*lookup.entry),
                                        fileOf(*lookup.other)),
                            "rename one of them");
                return;
            }
            _errors.add(
                range,
                parts.front(),
                syntax::filled(lookup.entry->kind == NameKind::Case && lookup.other->kind == NameKind::Case
                                   ? "more than one type has a case '{}'"
                                   : "'{}' is in more than one opened module",
                               parts[lookup.used - 1]),
                std::format("write {} or {}", lookup.entry->path, lookup.other->path));
            return;
    }
}

} // namespace endo::frontend
