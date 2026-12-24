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
#include <frontend/check/NameReporter.hpp>
#include <frontend/check/Scheme.hpp>
#include <frontend/prompt/PromptScope.hpp>
#include <frontend/syntax/Table.hpp>
#include <frontend/syntax/TokenCursor.hpp>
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

    /// @return The module of a target in the whole program; BuiltinModule for the library, and empty for a
    ///         place in the file itself.
    [[nodiscard]] std::string_view moduleOf(Target const& target)
    {
        return std::visit(
            []<typename Ref>(Ref const& ref) {
                if constexpr (std::is_same_v<Ref, BuiltinRef>)
                    return BuiltinModule;
                else if constexpr (requires { ref.module; })
                    return std::string_view { ref.module };
                else if constexpr (requires { ref.type.module; })
                    return std::string_view { ref.type.module };
                else
                    return std::string_view {};
            },
            target);
    }

    /// Visits a meaning and, if it is a module, all those in it.
    template <typename Visit>
    void forEachInside(NameEntry const& entry, Visit const& visit)
    {
        visit(entry);
        if (entry.kind == NameKind::Module)
            for (auto const& inner: entry.inside->all() | std::views::values | std::views::join)
                forEachInside(inner, visit);
    }

    /// @return The values of sessions that a meaning stands for, or that are in its module.
    [[nodiscard]] std::vector<ReleasedDefinition> exportsOf(NameEntry const& entry)
    {
        auto exports = std::set<ReleasedDefinition> {};
        forEachInside(entry, [&](NameEntry const& each) {
            for (auto const& target: { each.target, each.setter })
                if (auto const* const value = target ? std::get_if<ImportRef>(&*target) : nullptr;
                    value != nullptr && isSession(value->module))
                    exports.insert({ .session = value->module, .name = value->name });
        });
        return exports | std::ranges::to<std::vector>();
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

bool BroughtNames::opensUnknown() const
{
    return opened && opened->isUnknown();
}

std::vector<std::string> BroughtNames::names() const
{
    auto names = std::set<std::string> {};
    for (auto const& path: { imports | std::views::keys | std::ranges::to<std::vector>(), failedImports })
        for (auto const& name: path)
            names.emplace(partsOf(name).front());
    if (opened)
        for (auto const& [name, entries]: opened->all())
            if (std::ranges::any_of(entries, [](NameEntry const& entry) {
                    return isVisible(entry, Audience::Public) && !entry.isByPath;
                }))
                names.insert(name);
    return names | std::ranges::to<std::vector>();
}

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

/// @return What a name means now; or why there is nothing. If fields of a value follow in it, the name is
///         missing.
std::expected<NameEntry, LookupResult> PromptScope::find(std::string_view name) const
{
    constexpr auto Kinds = std::array { NameKind::Value, NameKind::Case, NameKind::Type, NameKind::Module };
    auto file = NameTable {};
    auto const later = std::deque<NameCounts> {};
    auto const parts = name | std::views::split('.')
                       | std::views::transform([](auto part) { return std::string_view { part }; })
                       | std::ranges::to<std::vector>();
    if (parts.empty())
        return std::unexpected { LookupResult::Missing };
    auto const found = NameLookup { _library, file, later, &_table }.find(parts, Kinds);
    if (found.result != LookupResult::Found)
        return std::unexpected { found.result };
    if (found.used != parts.size())
        return std::unexpected { LookupResult::Missing };
    return *found.entry;
}

WordMeaning PromptScope::meaningOf(std::string_view name) const
{
    auto const entry = find(name);
    // Its use has to be an error, so it must not be read as a command.
    if (!entry && entry.error() == LookupResult::Lost)
        return { .kind = !name.contains('.') && syntax::isCapitalized(name) ? WordKind::Module
                                                                            : WordKind::Function,
                 .origin = WordOrigin::User };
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
        if (target->module == meaning.origin->name)
            return &meaning.origin->values.at(target->name);
    return nullptr;
}

std::string_view PromptScope::whyUndefined(std::string_view name) const
{
    auto const found = _undefined.find(name);
    if (found == _undefined.end())
        return {};
    if (auto const meanings = _meanings.find(name); meanings != _meanings.end() && !meanings->second.empty())
        return {};
    return found->second.why;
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
    for (auto const& word: LanguageWords)
        if (word.name == name)
            return word.kind;
    auto const* const builtin = entry.target ? std::get_if<BuiltinRef>(&*entry.target) : nullptr;
    auto const* const function = builtin == nullptr ? nullptr : _catalogue.findFunction(builtin->name);
    if (function == nullptr)
        return std::holds_alternative<TryRef>(entry.target.value_or(Target {})) ? WordKind::Function
                                                                                : WordKind::Value;
    return kindOfType(function->type);
}

/// @param head The first part of the name.
/// @param entry A meaning that an earlier command defines, imports or opens.
WordKind PromptScope::kindOfSession(std::string_view head, NameEntry const& entry) const
{
    if (entry.kind == NameKind::Module)
        return WordKind::Module;
    if (entry.kind == NameKind::Type)
        return isCallable(entry.form) ? WordKind::Function : WordKind::Type;
    auto const& target = entry.target ? entry.target : entry.setter;
    if (!target || std::holds_alternative<TryRef>(*target))
        return WordKind::Function;
    if (moduleOf(*target) == BuiltinModule)
        return kindInLibrary(entry);
    auto const meanings = _meanings.find(head);
    if (meanings == _meanings.end())
        return WordKind::Value;
    for (auto const& meaning: meanings->second)
    {
        if (auto const* const value = std::get_if<ImportRef>(&*target);
            value != nullptr && value->module == meaning.origin->name)
            return kindOfValue(meaning.origin->values.at(value->name));
        if (auto const* const item = std::get_if<CaseRef>(&*target);
            item != nullptr && item->type.module == meaning.origin->name)
        {
            auto const type = caseType(*meaning.origin, *item);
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
                if (auto const& known = meaning->origin->values.at(value->name).type)
                    type = toString(*known);
            }
            else if (auto const* const builtin = target ? std::get_if<BuiltinRef>(&*target) : nullptr)
            {
                if (auto const* const function = _catalogue.findFunction(builtin->name))
                    type = toString(function->type);
            }
            else if (auto const* const item = target ? std::get_if<CaseRef>(&*target) : nullptr)
            {
                if (auto const known = caseType(*meaning->origin, *item))
                    type = toString(*known);
            }
            names.push_back({ .name = name,
                              .kind = meaning->entry.kind,
                              .type = std::move(type),
                              .layer = meaning->layer });
        }
    return names;
}

bool PromptScope::isDefined(std::string_view name, std::optional<Layer> besides) const
{
    if (_library.all().contains(name))
        return true;
    auto const known = _meanings.find(name);
    return known != _meanings.end() && std::ranges::any_of(known->second, [&](auto const& meaning) {
               return meaning.layer != besides;
           });
}

std::vector<ReleasedDefinition> PromptScope::define(std::shared_ptr<ModuleInterface const> const& session,
                                                    std::span<std::string const> counted,
                                                    SessionUses uses,
                                                    Layer layer,
                                                    BroughtNames const& brought)
{
    _used.merge(uses.imports);
    if (uses.nameChange == syntax::NameChange::Possible)
        _nameChangers.insert(session->name);
    _nameChangers.insert_range(brought.nameChangers);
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

    auto const early = Arrival { .order = ++_lastOrder, .layer = layer };
    import(brought.imports, early);
    for (auto const& path: brought.failedImports)
        add(std::string { partsOf(path).front() }, { .kind = NameKind::Lost }, session, {}, early);
    if (brought.opened)
        open(*brought.opened, session, early);

    auto const own = Arrival { .order = ++_lastOrder, .layer = layer };
    auto const table = namesOf(visible, {});
    for (auto const& [name, entries]: table->all())
        for (auto const& entry: entries)
            if (isVisible(entry, Audience::Public))
                add(name, entry, session, entry.kind == NameKind::Module ? name : std::string {}, own);
    tidy();
    return releaseUnused();
}

/// Adds the modules that a part imports.
void PromptScope::import(ModuleExports const& imports, Arrival arrival)
{
    for (auto const& [path, module]: imports)
    {
        // `import Tools.Text` makes a module `Tools` of its own, see NameTable::isOnlyPath().
        auto root = NameTable { {}, std::format("import {}", arrival.order) };
        auto const place = placeOf(root, path, ModuleReason::Path);
        place.table.addModule(place.name, namesOf(*module, path));
        for (auto const& [name, entries]: root.all())
            for (auto const& entry: entries)
                add(name, entry, module, path, arrival);
    }
}

/// Adds the names that a part opens.
/// @param session What the part exports itself; it can open one of its own modules.
void PromptScope::open(NameTable const& opened,
                       std::shared_ptr<ModuleInterface const> const& session,
                       Arrival arrival)
{
    for (auto const& [name, entries]: opened.all())
        for (auto const& entry: entries)
            if (isVisible(entry, Audience::Public) && !entry.isByPath)
                add(name,
                    entry,
                    originOf(entry, session),
                    entry.kind == NameKind::Module ? name : std::string {},
                    arrival);
}

/// @param entry A name that a part opens.
/// @param session What the part exports itself.
/// @return The session or module that defines it; one without a name for the library.
std::shared_ptr<ModuleInterface const> PromptScope::originOf(
    NameEntry const& entry, std::shared_ptr<ModuleInterface const> const& session) const
{
    auto module = std::string {};
    forEachInside(entry, [&](NameEntry const& each) {
        for (auto const& target: { each.target, each.setter })
            if (module.empty() && target)
                module = moduleOf(*target);
    });
    if (module == session->name)
        return session;
    for (auto const& meaning: _meanings | std::views::values | std::views::join)
        if (!module.empty() && meaning.origin->name == module)
            return meaning.origin;
    static auto const library = std::make_shared<ModuleInterface const>();
    return library;
}

/// Adds a meaning of a name. It counts after the next tidy().
void PromptScope::add(std::string const& name,
                      NameEntry entry,
                      std::shared_ptr<ModuleInterface const> origin,
                      std::string modulePath,
                      Arrival arrival)
{
    if (!didNotRun(origin->name))
        _undefined.erase(name);
    auto exports = exportsOf(entry);
    for (auto const& definition: exports)
        ++_named[definition];
    // The meanings of one name are in one place, also if several sessions define them.
    entry.home = SessionHome;
    _meanings[name].push_back({ .entry = std::move(entry),
                                .origin = std::move(origin),
                                .order = arrival.order,
                                .layer = arrival.layer,
                                .modulePath = std::move(modulePath),
                                .exports = std::move(exports) });
    _changed.insert(name);
}

/// Forgets what new meanings hide for good, and shows them.
void PromptScope::tidy()
{
    for (auto const& name: std::exchange(_changed, {}))
    {
        auto& meanings = _meanings.at(name);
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
    }
}

void PromptScope::noteUndefined(std::span<std::string const> names,
                                UndefinedReason reason,
                                Layer layer,
                                std::string_view file)
{
    /// What a message says, in parts. The file stands in front of the last one.
    struct ReasonText
    {
        UndefinedReason reason {};
        std::string_view start;
        std::string_view import; ///< Added to it for a name that can also be that of a module.
        std::string_view end;
    };

    static constexpr auto Texts = std::to_array<ReasonText>({
        { .reason = UndefinedReason::Mistake,
          .start = "its definition",
          .import = " or import",
          .end = " had a mistake" },
        { .reason = UndefinedReason::LineMistake,
          .start = "the line that defines",
          .import = " or imports",
          .end = " it had a mistake" },
        { .reason = UndefinedReason::Failure,
          .start = "its definition",
          .import = " or import",
          .end = " failed" },
        { .reason = UndefinedReason::InitStopped,
          .start = "init.endo stopped before it was defined",
          .import = " or imported",
          .end = "" },
        { .reason = UndefinedReason::FileStopped,
          .start = "its file stopped before it was defined",
          .import = " or imported",
          .end = "" },
    });
    if (reason == UndefinedReason::FileMistake)
    {
        for (auto const& name: names)
            _undefined.insert_or_assign(
                name, Undefined { .why = std::format("{} had a mistake", file), .layer = layer });
        return;
    }
    auto const& row = *syntax::findRow(Texts, reason, &ReasonText::reason);
    auto const place = file.empty() ? std::string {} : std::format(" in {}", file);
    for (auto const& name: names)
        _undefined.insert_or_assign(
            name,
            Undefined { .why = std::format("{}{}{}{}",
                                           row.start,
                                           syntax::isCapitalized(name) ? row.import : std::string_view {},
                                           place,
                                           row.end),
                        .layer = layer });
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
        if (!module.empty() && module != BuiltinModule)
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
            if (needed.contains(meaning.origin->name))
                exports.emplace(meaning.origin->name, meaning.origin);
    return exports;
}

bool PromptScope::isMissing(std::string_view name) const
{
    auto const known = _meanings.find(name);
    return known != _meanings.end()
           && std::ranges::any_of(visibleOf(known->second), [](Meaning const* meaning) {
                  return meaning->entry.kind == NameKind::Value && didNotRun(meaning->origin->name);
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
                shown.records.emplace(meaning.origin->name, meaning.origin);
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

/// @return Whether a meaning takes an older one of the same name out of scope.
bool PromptScope::hides(Meaning const& newer, Meaning const& older)
{
    if (newer.order == older.order || !std::ranges::contains(hiddenBy(newer.entry), older.entry.kind))
        return false;
    // `Tools` and `Tools.Text` are two modules, which can be there side by side.
    return newer.entry.kind != NameKind::Module || older.entry.kind != NameKind::Module
           || newer.modulePath == older.modulePath;
}

/// @return Whether a newer meaning hides this one for good, whatever layer is closed.
bool PromptScope::isHidden(std::vector<Meaning> const& meanings, std::size_t index)
{
    auto const& meaning = meanings[index];
    return std::ranges::any_of(meanings | std::views::drop(index + 1), [&](Meaning const& newer) {
        return (newer.layer == Layer::Prompt || newer.layer == meaning.layer) && hides(newer, meaning);
    });
}

/// @return Those of the meanings of a name that count now, the newest first.
std::vector<PromptScope::Meaning const*> PromptScope::visibleOf(std::vector<Meaning> const& meanings)
{
    auto visible = std::vector<Meaning const*> {};
    for (auto const& meaning: meanings | std::views::reverse)
        if (std::ranges::none_of(visible, [&](Meaning const* newer) { return hides(*newer, meaning); }))
            visible.push_back(&meaning);
    return visible;
}

/// Brings the meanings of a name in the table up to date.
void PromptScope::show(std::string const& name)
{
    auto entries = std::vector<NameEntry> {};
    auto modules = std::vector<Meaning const*> {};
    for (auto const* const meaning: visibleOf(_meanings.at(name)))
        if (meaning->entry.kind == NameKind::Module)
            modules.push_back(meaning);
        else
            entries.push_back(meaning->entry);
    if (modules.size() == 1)
        entries.push_back(modules.front()->entry);
    else if (!modules.empty())
        entries.push_back(joinedModule(name, modules));
    _table.assign(name, std::move(entries));
}

/// Makes one module of those that a name stands for, as a file does with `import Tools` and
/// `import Tools.Text`.
/// @param modules At least one. No two of them have the same path.
NameEntry PromptScope::joinedModule(std::string const& name, std::span<Meaning const* const> modules)
{
    auto root = NameTable { {}, "joined" };
    // The module itself comes first, since the others go into it.
    for (auto const* const module: modules)
        if (module->modulePath == name)
            root.addModule(name, module->entry.inside->copy());
    for (auto const* const module: modules)
    {
        if (module->modulePath == name)
            continue;
        auto const* inside = module->entry.inside.get();
        for (auto const part: partsOf(module->modulePath) | std::views::drop(1))
            inside = inside->all().find(part)->second.front().inside.get();
        auto const place = placeOf(root, module->modulePath, ModuleReason::Path);
        place.table.addModule(place.name, inside->copy());
    }
    auto entry = root.all().find(name)->second.front();
    entry.home = SessionHome;
    return entry;
}

/// Notes that a meaning of a name is gone. What has no other one can be released.
void PromptScope::drop(Meaning const& meaning)
{
    for (auto const& definition: meaning.exports)
    {
        auto const count = _named.find(definition);
        if (--count->second > 0)
            continue;
        _named.erase(count);
        dropDefinition(definition);
    }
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
