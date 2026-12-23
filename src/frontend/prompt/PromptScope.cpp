// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <deque>
#include <format>
#include <optional>
#include <ranges>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

#include <frontend/check/NameLookup.hpp>
#include <frontend/check/Scheme.hpp>
#include <frontend/prompt/PromptScope.hpp>
#include <frontend/syntax/Table.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

using syntax::WordExport;
using syntax::WordKind;
using syntax::WordMeaning;
using syntax::WordOrigin;

namespace
{
    // {{{ What a tree uses

    /// Collects what a tree holds on to.
    class UseCollector
    {
      public:
        explicit UseCollector(typedtree::Tree const& tree):
            _tree { tree }, _names { typedtree::exportNamesOf(tree) }
        {
        }

        [[nodiscard]] SessionUses run()
        {
            for (auto const& decl: _tree.typeDecls())
                addOptional(decl.closedBy);
            for (auto const& type: _tree.usedTypes())
                addOptional(type.closedBy);
            for (auto const& cleanup: _tree.main().cleanup)
            {
                add(typedtree::TopLevelRef { cleanup.binding });
                add(cleanup.close);
            }
            for (auto const statement: _tree.main().statements)
                collect(statement, When::Now);
            for (auto const& [index, binding]: std::views::enumerate(_tree.bindings()))
                if (auto const* const function = std::get_if<typedtree::Function>(&binding.definition))
                {
                    _owner = typedtree::BindingId { static_cast<uint32_t>(index) };
                    collect(function->body,
                            _names[std::to_underlying(*_owner)] ? When::InFunction : When::Later);
                }
            return std::move(_uses);
        }

      private:
        /// When an expression runs.
        enum class When : uint8_t
        {
            Now,        ///< It has run when the tree has.
            InFunction, ///< Whenever something calls the function `_owner`.
            Later,      ///< Whenever something uses a value, such as a lambda.
        };

        void add(typedtree::TopLevelRef const& ref)
        {
            auto const& name = _names[std::to_underlying(ref.binding)];
            if (!name || ref.binding == _owner)
                return;
            if (_ownUses != nullptr)
                _ownUses->insert({ .session = std::string { _tree.sessionName() }, .name = *name });
            else
                _uses.kept.insert(*name);
        }

        void add(typedtree::ImportRef const& ref)
        {
            if (isSession(ref.module))
                (_ownUses != nullptr ? *_ownUses : _uses.imports)
                    .insert({ .session = ref.module, .name = ref.name });
        }

        void add(typedtree::BuiltinRef const& /*ref*/) {}

        void add(typedtree::LocalRef const& /*ref*/) {}

        template <typename... Refs>
        void add(std::variant<Refs...> const& target)
        {
            std::visit([&](auto const& ref) { add(ref); }, target);
        }

        void addOptional(std::optional<typedtree::Target> const& target)
        {
            if (target)
                add(*target);
        }

        /// Collects what an expression and those in it use.
        void collect(typedtree::ExprId root, When when)
        {
            auto pending = std::vector { std::pair { root, when } };
            while (!pending.empty())
            {
                auto const [id, time] = pending.back();
                pending.pop_back();
                auto const& expr = _tree.expr(id);
                auto const isLater = std::holds_alternative<typedtree::LambdaExpr>(expr.kind)
                                     || std::holds_alternative<typedtree::LazyExpr>(expr.kind)
                                     || std::holds_alternative<typedtree::SeqExpr>(expr.kind);
                auto const inner = isLater ? When::Later : time;
                addUses(expr, time);
                for (auto const child: expr.children)
                    pending.emplace_back(child, inner);
                for (auto const& arm: typedtree::armsOf(expr))
                {
                    if (arm.guard)
                        pending.emplace_back(*arm.guard, inner);
                    pending.emplace_back(arm.body, inner);
                }
                if (auto const* const command = std::get_if<typedtree::CommandExpr>(&expr.kind))
                    for (auto const operand: typedtree::operandsOf(*command))
                        pending.emplace_back(operand, inner);
            }
        }

        /// Adds what an expression itself uses, if that matters after it has run.
        void addUses(typedtree::Expr const& expr, When when)
        {
            // A function that is put somewhere can be called later.
            auto const isFunction = std::holds_alternative<typedtree::FunctionType>(_tree.types()[expr.type]);
            auto const isValue = isFunction && !std::holds_alternative<typedtree::CallDirectExpr>(expr.kind);
            auto const isOwn = when == When::InFunction && !isValue;
            _ownUses = isOwn ? &_uses.byFunction[*_names[std::to_underlying(*_owner)]] : nullptr;
            std::visit(
                [&]<typename Kind>(Kind const& kind) {
                    if constexpr (std::is_same_v<Kind, typedtree::BlockExpr>)
                    {
                        if (when != When::Now)
                            for (auto const& cleanup: kind.cleanup)
                                add(cleanup.close);
                    }
                    else if constexpr (requires { add(kind.target); })
                    {
                        if (when != When::Now || isValue)
                            add(kind.target);
                    }
                },
                expr.kind);
            _ownUses = nullptr;
        }

        typedtree::Tree const& _tree;
        std::vector<std::optional<std::string>> _names;
        std::optional<typedtree::BindingId> _owner;       ///< The function whose body is looked at.
        std::set<ReleasedDefinition>* _ownUses = nullptr; ///< Where the uses of a running function belong.
        SessionUses _uses;
    };

    // }}}
    // {{{ What hides what

    /// @return The kinds of older meanings that a meaning of the same name takes out of scope. A type and a
    ///         value can have the same name, but in an expression the newer of two meanings has to count.
    [[nodiscard]] std::span<NameKind const> hiddenBy(NameEntry const& entry)
    {
        static constexpr auto ByValue = std::array { NameKind::Value, NameKind::Case };
        static constexpr auto ByType = std::array { NameKind::Type };
        static constexpr auto ByFunctionType = std::array { NameKind::Type, NameKind::Value, NameKind::Case };
        static constexpr auto ByModule = std::array { NameKind::Module, NameKind::Value };
        static constexpr auto ByLost =
            std::array { NameKind::Value, NameKind::Case, NameKind::Type, NameKind::Module, NameKind::Lost };
        switch (entry.kind)
        {
            case NameKind::Value:
            case NameKind::Case: return ByValue;
            case NameKind::Type:
                return isCallable(entry.form) ? std::span<NameKind const> { ByFunctionType } : ByType;
            case NameKind::Module: return ByModule;
            case NameKind::Lost: return ByLost;
        }
        return {};
    }

    /// @param exported A name such as `x:2`.
    /// @return Its number; 1 if it has none.
    [[nodiscard]] uint32_t numberOf(std::string_view exported)
    {
        auto number = uint32_t { 1 };
        auto const digits = exported.substr(std::min(writtenName(exported).size() + 1, exported.size()));
        std::ignore = std::from_chars(digits.data(), digits.data() + digits.size(), number);
        return number;
    }

    // }}}
    // {{{ What a name can be used for

    [[nodiscard]] WordKind kindOfType(Scheme const& scheme)
    {
        auto const& types = scheme.types;
        auto const& type = types[scheme.type];
        if (std::holds_alternative<typedtree::ListType>(type))
            return WordKind::List;
        auto const* const function = std::get_if<typedtree::FunctionType>(&type);
        if (function == nullptr)
            return WordKind::Value;
        auto const* const parameter = std::get_if<typedtree::PrimitiveType>(&types[function->parameter]);
        return parameter != nullptr && parameter->primitive == typedtree::Primitive::Unit
                   ? WordKind::UnitFunction
                   : WordKind::Function;
    }

    [[nodiscard]] WordKind kindOfValue(ModuleValue const& value)
    {
        if (value.fixedArguments)
            return WordKind::VariadicFunction;
        if (!value.type)
            return value.arity > 0 ? WordKind::Function : WordKind::Value;
        return kindOfType(*value.type);
    }

    /// @return The type of a case as a function or value; nothing if its declaration has an error.
    [[nodiscard]] std::optional<Scheme> caseType(ModuleInterface const& session, CaseRef const& item)
    {
        auto const type = session.types.find(item.type.name);
        if (type == session.types.end() || !type->second.parts)
            return std::nullopt;
        auto const* const cases = std::get_if<std::vector<CaseParts>>(&type->second.parts->definition);
        if (cases == nullptr)
            return std::nullopt;
        auto const found = std::ranges::find(*cases, item.name, &CaseParts::name);
        return found == cases->end() ? std::nullopt : found->make;
    }

    /// The home of all names of earlier commands.
    constexpr auto SessionHome = std::string_view { "earlier" };

    /// The names of the language that the catalogue does not have.
    struct LanguageWord
    {
        std::string_view name;
        WordKind kind {};
    };

    constexpr auto LanguageWords = std::to_array<LanguageWord>({
        { .name = "Error", .kind = WordKind::Function },
        { .name = "None", .kind = WordKind::Value },
        { .name = "Ok", .kind = WordKind::Function },
        { .name = "Some", .kind = WordKind::Function },
        { .name = "args", .kind = WordKind::List },
        { .name = "force", .kind = WordKind::Function },
        { .name = "ref", .kind = WordKind::Function },
    });

    // }}}
} // namespace

std::vector<std::string> definedNamesOf(ModuleInterface const& interface)
{
    return namesOf(interface, {})->all() | std::views::keys | std::ranges::to<std::vector>();
}

SessionUses usesOf(typedtree::Tree const& tree)
{
    return UseCollector { tree }.run();
}

PromptScope::PromptScope(Catalogue const& catalogue):
    _catalogue { catalogue }, _library { namesOf(catalogue) }
{
}

/// @return What a name means now; nothing if it has no meaning, or if fields of a value follow in it.
std::optional<NameEntry> PromptScope::find(std::string_view name) const
{
    constexpr auto Kinds = std::array { NameKind::Value, NameKind::Case, NameKind::Type, NameKind::Module };
    auto file = NameTable {};
    auto const later = std::deque<NameCounts> {};
    auto const parts = name | std::views::split('.')
                       | std::views::transform([](auto part) { return std::string_view { part }; })
                       | std::ranges::to<std::vector>();
    if (parts.empty())
        return std::nullopt;
    auto const found = NameLookup { _library, file, later, &_table }.find(parts, Kinds);
    if (found.result != LookupResult::Found || found.used != parts.size())
        return std::nullopt;
    return *found.entry;
}

WordMeaning PromptScope::meaningOf(std::string_view name) const
{
    auto const entry = find(name);
    if (!entry)
        return {};
    auto const isLibrary = entry->home.starts_with(BuiltinModule);
    auto const kind =
        isLibrary ? kindInLibrary(*entry) : kindOfSession(name.substr(0, name.find('.')), *entry);
    auto const* const value = isLibrary ? nullptr : valueOf(name, *entry);
    return { .kind = kind,
             .origin = isLibrary ? WordOrigin::Library : WordOrigin::User,
             .exported = entry->visibility == syntax::Visibility::Exported ? WordExport::Yes : WordExport::No,
             .fixedArguments = value == nullptr ? 0 : value->fixedArguments.value_or(0) };
}

std::string PromptScope::commandOf(std::string_view name) const
{
    auto const entry = find(name);
    auto const* const value = entry ? valueOf(name, *entry) : nullptr;
    return value == nullptr ? std::string {} : value->command;
}

/// @param name A name, with its module if it has one.
/// @param entry What it means.
/// @return The function or value of an earlier command that it is, or null.
ModuleValue const* PromptScope::valueOf(std::string_view name, NameEntry const& entry) const
{
    auto const* const target = entry.target ? std::get_if<ImportRef>(&*entry.target) : nullptr;
    auto const meanings = _meanings.find(name.substr(0, name.find('.')));
    if (target == nullptr || meanings == _meanings.end())
        return nullptr;
    for (auto const& meaning: meanings->second)
        if (target->module == meaning.session->name)
            return &meaning.session->values.at(target->name);
    return nullptr;
}

std::string_view PromptScope::whyUndefined(std::string_view name) const
{
    /// What a message says.
    struct ReasonText
    {
        UndefinedReason reason {};
        std::string_view text;
    };

    static constexpr auto Texts = std::to_array<ReasonText>({
        { .reason = UndefinedReason::Mistake, .text = "its definition had a mistake" },
        { .reason = UndefinedReason::LineMistake, .text = "the line that defines it had a mistake" },
        { .reason = UndefinedReason::Failure, .text = "its definition failed" },
    });
    auto const found = _undefined.find(name);
    if (found == _undefined.end())
        return {};
    if (auto const meanings = _meanings.find(name); meanings != _meanings.end() && !meanings->second.empty())
        return {};
    return syntax::findRow(Texts, found->second.reason, &ReasonText::reason)->text;
}

/// @param entry A meaning of the library.
WordKind PromptScope::kindInLibrary(NameEntry const& entry) const
{
    if (entry.kind == NameKind::Module)
        return WordKind::Module;
    if (entry.kind == NameKind::Type)
        return isCallable(entry.form) ? WordKind::Function : WordKind::Type;
    auto const* const item = entry.target ? std::get_if<CaseRef>(&*entry.target) : nullptr;
    // The path of a case starts with its type.
    auto const name = std::string_view { item == nullptr ? entry.path : item->name };
    if (auto const word = std::ranges::find(LanguageWords, name, &LanguageWord::name);
        word != LanguageWords.end())
        return word->kind;
    auto const* const builtin = entry.target ? std::get_if<BuiltinRef>(&*entry.target) : nullptr;
    auto const* const function = builtin == nullptr ? nullptr : _catalogue.findFunction(builtin->name);
    if (function == nullptr)
        return std::holds_alternative<TryRef>(entry.target.value_or(Target {})) ? WordKind::Function
                                                                                : WordKind::Value;
    return kindOfType(function->type);
}

/// @param head The first part of the name.
/// @param entry A meaning that an earlier command defines.
WordKind PromptScope::kindOfSession(std::string_view head, NameEntry const& entry) const
{
    if (entry.kind == NameKind::Module)
        return WordKind::Module;
    if (entry.kind == NameKind::Type)
        return isCallable(entry.form) ? WordKind::Function : WordKind::Type;
    auto const& target = entry.target ? entry.target : entry.setter;
    if (!target || std::holds_alternative<TryRef>(*target))
        return WordKind::Function;
    auto const meanings = _meanings.find(head);
    if (meanings == _meanings.end())
        return WordKind::Value;
    for (auto const& meaning: meanings->second)
    {
        if (auto const* const value = std::get_if<ImportRef>(&*target);
            value != nullptr && value->module == meaning.session->name)
            return kindOfValue(meaning.session->values.at(value->name));
        if (auto const* const item = std::get_if<CaseRef>(&*target);
            item != nullptr && item->type.module == meaning.session->name)
        {
            auto const type = caseType(*meaning.session, *item);
            return type ? kindOfType(*type) : WordKind::Value;
        }
    }
    return WordKind::Value;
}

std::vector<VisibleName> PromptScope::names() const
{
    auto names = std::vector<VisibleName> {};
    for (auto const& [name, meanings]: _meanings)
        for (auto const* const meaning: visibleOf(meanings))
        {
            auto type = std::string {};
            auto const& target = meaning->entry.target;
            if (auto const* const value = target ? std::get_if<ImportRef>(&*target) : nullptr)
            {
                if (auto const& known = meaning->session->values.at(value->name).type)
                    type = toString(*known);
            }
            else if (auto const* const item = target ? std::get_if<CaseRef>(&*target) : nullptr)
            {
                if (auto const known = caseType(*meaning->session, *item))
                    type = toString(*known);
            }
            names.push_back({ .name = name,
                              .kind = meaning->entry.kind,
                              .type = std::move(type),
                              .layer = meaning->layer });
        }
    return names;
}

std::vector<ReleasedDefinition> PromptScope::define(std::shared_ptr<ModuleInterface const> const& session,
                                                    std::span<std::string const> counted,
                                                    SessionUses uses,
                                                    Layer layer)
{
    _used.merge(uses.imports);
    if (uses.nameChange == syntax::NameChange::Possible)
        _nameChangers.insert(session->name);
    for (auto const& name: uses.kept)
        _used.insert({ .session = session->name, .name = name });
    for (auto& [name, used]: uses.byFunction)
        if (!used.empty())
            _usedByFunction.insert_or_assign({ .session = session->name, .name = name }, std::move(used));

    // Of several values with one name, only the last one can ever be used by name.
    auto newest = std::map<std::string_view, std::string_view> {};
    for (std::string_view const name: counted)
    {
        auto const [known, isNew] = newest.emplace(writtenName(name), name);
        if (isNew)
            continue;
        auto const older =
            numberOf(name) > numberOf(known->second) ? std::exchange(known->second, name) : name;
        dropDefinition({ .session = session->name, .name = std::string { older } });
    }

    auto visible = ModuleInterface { .name = session->name,
                                     .values = {},
                                     .types = session->types,
                                     .lostNames = session->lostNames,
                                     .imports = {} };
    for (auto const name: newest | std::views::values)
        if (auto const value = session->values.find(name); value != session->values.end())
            visible.values.insert(*value);

    auto const table = namesOf(visible, {});
    for (auto const& [name, entries]: table->all())
    {
        auto& meanings = _meanings[name];
        for (auto entry: entries)
        {
            if (!isVisible(entry, Audience::Public))
                continue;
            auto exports = std::vector<std::string> {};
            auto const isExport = [&](std::string const& value) {
                return entry.kind == NameKind::Module ? value.starts_with(std::format("{}.", name))
                                                      : writtenName(value) == name;
            };
            auto const* const type = entry.target ? std::get_if<TryRef>(&*entry.target) : nullptr;
            if ((entry.kind == NameKind::Value && type == nullptr) || entry.kind == NameKind::Module)
                std::ranges::copy_if(
                    visible.values | std::views::keys, std::back_inserter(exports), isExport);
            // The meanings of one name are in one place, also if several sessions define them.
            entry.home = SessionHome;
            meanings.push_back({ .entry = std::move(entry),
                                 .session = session,
                                 .layer = layer,
                                 .exports = std::move(exports) });
        }
        auto kept = std::vector<Meaning> {};
        for (auto const& [index, meaning]: std::views::enumerate(meanings))
        {
            if (isHidden(meanings, static_cast<std::size_t>(index)))
                drop(meaning);
            else
                kept.push_back(meaning);
        }
        meanings = std::move(kept);
        show(name);
        if (!didNotRun(session->name))
            _undefined.erase(name);
    }
    return releaseUnused();
}

void PromptScope::noteUndefined(std::span<std::string const> names, UndefinedReason reason, Layer layer)
{
    for (auto const& name: names)
        _undefined.insert_or_assign(name, Undefined { .reason = reason, .layer = layer });
}

std::vector<ReleasedDefinition> PromptScope::close(Layer layer)
{
    for (auto& [name, meanings]: _meanings)
    {
        auto const isOfLayer = [&](Meaning const& meaning) {
            return meaning.layer == layer;
        };
        for (auto const& meaning: meanings | std::views::filter(isOfLayer))
            drop(meaning);
        if (std::erase_if(meanings, isOfLayer) > 0)
            show(name);
    }
    std::erase_if(_undefined, [&](auto const& entry) { return entry.second.layer == layer; });
    std::erase_if(_meanings, [](auto const& entry) { return entry.second.empty(); });
    return releaseUnused();
}

ModuleExports PromptScope::exportsFor(ResolvedFile const& file) const
{
    auto needed = std::set<std::string, std::less<>> {};
    auto const need = [&](std::string const& module) {
        if (isSession(module))
            needed.insert(module);
    };
    for (auto const& target: file.targets | std::views::values)
        std::visit(
            [&]<typename Ref>(Ref const& ref) {
                if constexpr (requires { ref.module; })
                    need(ref.module);
                else if constexpr (requires { ref.type.module; })
                    need(ref.type.module);
            },
            target);
    auto exports = ModuleExports {};
    for (auto const& meanings: _meanings | std::views::values)
        for (auto const& meaning: meanings)
            if (needed.contains(meaning.session->name))
                exports.emplace(meaning.session->name, meaning.session);
    return exports;
}

bool PromptScope::isMissing(std::string_view name) const
{
    auto const known = _meanings.find(name);
    return known != _meanings.end()
           && std::ranges::any_of(visibleOf(known->second), [](Meaning const* meaning) {
                  return meaning->entry.kind == NameKind::Value && didNotRun(meaning->session->name);
              });
}

syntax::NameChange PromptScope::nameChangeOf(typedtree::Tree const& tree) const
{
    auto const isChanger = [&](typedtree::UsedFunction const& used) {
        auto const* const import = std::get_if<typedtree::ImportRef>(&used.target);
        return import != nullptr && _nameChangers.contains(import->module);
    };
    return std::ranges::any_of(tree.usedFunctions(), isChanger) ? syntax::NameChange::Possible
                                                                : syntax::NameChange::None;
}

PromptScope::ShownTypes PromptScope::shownTypes() const
{
    auto shown = ShownTypes {};
    auto const add = [&](this auto const& self, NameEntry const& entry, Meaning const& meaning) -> void {
        auto const* const type =
            entry.kind == NameKind::Type && entry.target ? std::get_if<TypeRef>(&*entry.target) : nullptr;
        if (type != nullptr && !didNotRun(type->module))
        {
            shown.names.insert({ .module = type->module, .name = type->name });
            if (entry.form == TypeForm::Record)
                shown.records.emplace(meaning.session->name, meaning.session);
        }
        if (entry.kind == NameKind::Module && entry.inside)
            for (auto const& inner: entry.inside->all() | std::views::values | std::views::join)
                if (isVisible(inner, Audience::Public))
                    self(inner, meaning);
    };
    for (auto const& meanings: _meanings | std::views::values)
        for (auto const* const meaning: visibleOf(meanings))
            add(meaning->entry, *meaning);
    return shown;
}

/// @return Whether a newer meaning hides this one for good, whatever layer is closed.
bool PromptScope::isHidden(std::vector<Meaning> const& meanings, std::size_t index)
{
    auto const& meaning = meanings[index];
    return std::ranges::any_of(meanings | std::views::drop(index + 1), [&](Meaning const& newer) {
        return newer.session != meaning.session
               && (newer.layer == Layer::Prompt || newer.layer == meaning.layer)
               && std::ranges::contains(hiddenBy(newer.entry), meaning.entry.kind);
    });
}

/// @return Those of the meanings of a name that count now, the newest first.
std::vector<PromptScope::Meaning const*> PromptScope::visibleOf(std::vector<Meaning> const& meanings)
{
    auto visible = std::vector<Meaning const*> {};
    for (auto const& meaning: meanings | std::views::reverse)
    {
        auto const isBehind = [&](Meaning const* newer) {
            return newer->session != meaning.session
                   && std::ranges::contains(hiddenBy(newer->entry), meaning.entry.kind);
        };
        if (std::ranges::none_of(visible, isBehind))
            visible.push_back(&meaning);
    }
    return visible;
}

/// Brings the meanings of a name in the table up to date.
void PromptScope::show(std::string const& name)
{
    auto entries = std::vector<NameEntry> {};
    for (auto const* const meaning: visibleOf(_meanings.at(name)))
        entries.push_back(meaning->entry);
    _table.assign(name, std::move(entries));
}

/// Notes that nothing can use a meaning by its name any more.
void PromptScope::drop(Meaning const& meaning)
{
    for (auto const& name: meaning.exports)
        dropDefinition({ .session = meaning.session->name, .name = name });
}

/// Notes that a definition has no name any more, unless it never ran.
void PromptScope::dropDefinition(ReleasedDefinition definition)
{
    if (didNotRun(definition.session))
        return;
    _nameless.insert(std::move(definition));
    _hasDropped = true;
}

/// Takes out the definitions without a name that nothing holds on to: no value, and no function that itself
/// is still in use. Functions that only use each other can go.
/// @return These definitions.
std::vector<ReleasedDefinition> PromptScope::releaseUnused()
{
    // Without a name less, there is nothing new to release.
    if (!std::exchange(_hasDropped, false))
        return {};
    auto unused = std::move(_nameless);
    _nameless.clear();
    auto pending = std::vector<ReleasedDefinition> {};
    auto const keep = [&](ReleasedDefinition const& definition) {
        if (auto node = unused.extract(definition))
            pending.push_back(*_nameless.insert(std::move(node)).position);
    };
    for (auto const& definition: _used)
        keep(definition);
    for (auto const& [function, used]: _usedByFunction)
        if (!unused.contains(function))
            std::ranges::for_each(used, keep);
    while (!pending.empty())
    {
        auto const function = std::move(pending.back());
        pending.pop_back();
        if (auto const used = _usedByFunction.find(function); used != _usedByFunction.end())
            std::ranges::for_each(used->second, keep);
    }
    for (auto const& definition: unused)
        _usedByFunction.erase(definition);
    return unused | std::ranges::to<std::vector>();
}

} // namespace endo::frontend
