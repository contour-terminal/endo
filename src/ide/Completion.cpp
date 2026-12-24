// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>

#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/check/NameTable.hpp>
#include <ide/Completion.hpp>
#include <ide/Members.hpp>
#include <ide/Occurrences.hpp>
#include <ide/Words.hpp>
#include <typedtree/Tree.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
    // {{{ How likely a candidate is meant

    constexpr auto RankLocal = uint8_t { 0 };
    constexpr auto RankOwn = uint8_t { 1 };
    constexpr auto RankOpened = uint8_t { 2 };
    constexpr auto RankBuiltin = uint8_t { 3 };
    constexpr auto RankModule = uint8_t { 4 };
    constexpr auto RankKeyword = uint8_t { 5 };
    /// Added for a function behind a `|>` that does not take the value in front of it.
    constexpr auto RankUnfit = uint8_t { 10 };

    // }}}

    [[nodiscard]] CandidateKind kindOf(MemberKind kind)
    {
        switch (kind)
        {
            case MemberKind::Value: return CandidateKind::Value;
            case MemberKind::Function: return CandidateKind::Function;
            case MemberKind::Property: return CandidateKind::Property;
            case MemberKind::Type: return CandidateKind::Type;
            case MemberKind::Case: return CandidateKind::Case;
            case MemberKind::Field: return CandidateKind::Field;
            case MemberKind::Module: return CandidateKind::Module;
        }
        return CandidateKind::Value;
    }

    [[nodiscard]] CandidateKind kindOf(SymbolKind kind)
    {
        switch (kind)
        {
            case SymbolKind::Local:
            case SymbolKind::Condition: return CandidateKind::Local;
            case SymbolKind::Value: return CandidateKind::Value;
            case SymbolKind::Function: return CandidateKind::Function;
            case SymbolKind::Property: return CandidateKind::Property;
            case SymbolKind::Type: return CandidateKind::Type;
            case SymbolKind::Case: return CandidateKind::Case;
            case SymbolKind::Field: return CandidateKind::Field;
            case SymbolKind::Module: return CandidateKind::Module;
        }
        return CandidateKind::Value;
    }

    /// Gathers what can stand at one place.
    class Completer
    {
      public:
        Completer(CompletionSpot const& spot,
                  Analysis const& analysis,
                  Catalogue const& catalogue,
                  SourcePosition position,
                  ModuleLister const& modulesIn):
            _spot { spot },
            _analysis { analysis },
            _catalogue { catalogue },
            _position { position },
            _modulesIn { modulesIn },
            _around { modulesAround(analysis, position) }
        {
        }

        /// @return The candidates by rank and then by text.
        [[nodiscard]] std::vector<Candidate> run() &&
        {
            switch (_spot.place)
            {
                case CompletionPlace::None:
                case CompletionPlace::Argument:
                case CompletionPlace::Path:
                case CompletionPlace::Variable: break;
                case CompletionPlace::Program: addCommands(); break;
                case CompletionPlace::Value:
                    if (_spot.fieldNames == FieldNames::Possible)
                        addFieldsOfRecords();
                    addNames();
                    break;
                case CompletionPlace::Function: addFunctions(); break;
                case CompletionPlace::Member: addMembers(); break;
                case CompletionPlace::Field:
                    if (!addFieldsOfType())
                        addFieldsOfRecords();
                    break;
                case CompletionPlace::Case: addPatterns(); break;
                case CompletionPlace::Type: addTypes(); break;
                case CompletionPlace::Import:
                    for (auto& name: _modulesIn(_spot.base))
                        add(std::move(name), CandidateKind::Module, RankOwn);
                    break;
                case CompletionPlace::Open: addModulesToOpen(); break;
            }
            std::ranges::sort(
                _candidates, {}, [](Candidate const& each) { return std::tie(each.rank, each.text); });
            return std::move(_candidates);
        }

      private:
        // {{{ What fits at each kind of place

        void addCommands()
        {
            for (auto const& builtin: BuiltinCommands)
                if (builtin.use == CommandUse::Files)
                    add(std::string { builtin.name }, CandidateKind::Command, RankBuiltin);
        }

        void addMembers()
        {
            if (!_spot.type)
            {
                if (!_spot.base.empty())
                    addMembersOf(_spot.base, [](MemberKind) { return true; });
                return;
            }
            for (auto& member: membersOfValue(_analysis, _catalogue, *_spot.type))
            {
                auto const rank = member.kind == MemberKind::Field ? RankOwn : RankBuiltin;
                add(std::move(member), rank);
            }
        }

        void addPatterns()
        {
            if (!_spot.base.empty())
            {
                addMembersOf(_spot.base, [](MemberKind kind) { return kind == MemberKind::Case; });
                return;
            }
            addCases();
            for (auto const* const word: { "true", "false" })
                add(word, CandidateKind::Keyword, RankKeyword);
        }

        void addModulesToOpen()
        {
            if (!_spot.base.empty())
            {
                addMembersOf(_spot.base, [](MemberKind kind) { return kind == MemberKind::Module; });
                return;
            }
            for (auto const& [name, interface]: _analysis.imported())
                add(name, CandidateKind::Module, RankOwn);
            for (auto const& symbol: _analysis.symbols())
                if (symbol.kind == SymbolKind::Module && isOwn(symbol))
                    add(symbol.name, CandidateKind::Module, RankOwn);
            for (auto const& function: _catalogue.functions() | std::views::filter(isForPrograms))
                if (auto const dot = function.name.find('.'); dot != std::string::npos)
                    add(function.name.substr(0, dot), CandidateKind::Module, RankOwn);
        }

        /// Adds members of a module or union.
        /// @param path What stands in front of the dot.
        /// @param isWanted Whether a kind of member fits.
        template <typename IsWanted>
        void addMembersOf(std::string_view path, IsWanted const& isWanted)
        {
            for (auto& member: membersOfModule(_analysis, _catalogue, path, _around))
                if (isWanted(member.kind))
                    add(std::move(member), RankOwn);
        }

        // }}}
        // {{{ Parts of that

        void add(Candidate candidate)
        {
            // An earlier line of the prompt is imported by a name that nobody can write.
            if (isWritten(candidate.text) && !candidate.text.contains(CompletionName)
                && !typedtree::isSessionName(candidate.text) && _texts.insert(candidate.text).second)
                _candidates.push_back(std::move(candidate));
        }

        void add(std::string text, CandidateKind kind, uint8_t rank)
        {
            add({ .text = std::move(text), .kind = kind, .type = {}, .builtin = {}, .rank = rank });
        }

        void add(Member member, uint8_t rank)
        {
            add({ .text = std::move(member.name),
                  .kind = kindOf(member.kind),
                  .type = member.type ? toString(*member.type) : std::string {},
                  .builtin = std::move(member.builtin),
                  .rank = rank });
        }

        void addSymbol(Symbol const& symbol, uint8_t rank)
        {
            auto const type = _analysis.typeOf(symbol);
            add({ .text = symbol.name,
                  .kind = kindOf(symbol.kind),
                  .type = type ? toString(*type) : std::string {},
                  .builtin = {},
                  .rank = rank });
        }

        /// @return The functions and values of the file that are visible here; of those with the same name
        /// the
        ///         innermost.
        [[nodiscard]] std::vector<Symbol const*> visibleSymbols() const
        {
            auto visible = std::map<std::string_view, Symbol const*> {};
            for (auto const& symbol: _analysis.symbols())
            {
                if (!symbol.visibleIn || _position < startOf(*symbol.visibleIn)
                    || endOf(*symbol.visibleIn) < _position)
                    continue;
                auto& known = visible[symbol.name];
                if (known == nullptr || startOf(*known->visibleIn) < startOf(*symbol.visibleIn))
                    known = &symbol;
            }
            return visible | std::views::values | std::ranges::to<std::vector>();
        }

        [[nodiscard]] bool isOwn(Symbol const& symbol) const
        {
            return symbol.definition && symbol.definition->file == _analysis.path();
        }

        /// Calls a function with each member of a module that is opened in front of the place.
        template <typename Visit>
        void forEachOpened(Visit const& visit) const
        {
            for (auto const& statement: _analysis.tree().statements)
            {
                auto const* const open = std::get_if<syntax::OpenStmt>(&statement->node);
                if (open == nullptr || _position < startOf(statement->range))
                    continue;
                for (auto& member: membersOfModule(_analysis, _catalogue, open->module.name, {}))
                    if (open->names.empty()
                        || std::ranges::contains(open->names, member.name, &syntax::Identifier::name))
                        visit(std::move(member));
            }
        }

        /// Everything that an expression or statement can start with.
        void addNames()
        {
            for (auto const* const symbol: visibleSymbols())
                addSymbol(*symbol, symbol->kind == SymbolKind::Local ? RankLocal : RankOwn);
            addCases();
            forEachOpened([&](Member member) { add(std::move(member), RankOpened); });
            for (auto const& function: _catalogue.functions() | std::views::filter(isForPrograms))
                if (!function.name.contains('.'))
                    add({ .text = function.name,
                          .kind = function.arity > 0 ? CandidateKind::Function : CandidateKind::Value,
                          .type = toString(function.type),
                          .builtin = function.name,
                          .rank = RankBuiltin });
            addModules();
            for (auto const& word: words())
                if (word.kind == WordKind::Keyword)
                    add(std::string { word.text }, CandidateKind::Keyword, RankKeyword);
        }

        /// Adds the functions, first those that take the value of the place.
        void addFunctions()
        {
            auto const& value = _spot.type;
            auto const rankFor = [&](std::optional<Scheme> const& type,
                                     uint8_t rank) -> std::optional<uint8_t> {
                if (!type)
                    return rank;
                auto const parameters = parametersOf(*type);
                if (parameters.empty())
                    return std::nullopt;
                // `xs |> map f` gives the value as the last argument.
                auto const isFit = !value || std::ranges::any_of(parameters, [&](Scheme const& parameter) {
                    return fits(parameter, *value);
                });
                return isFit ? rank : static_cast<uint8_t>(rank + RankUnfit);
            };
            for (auto const* const symbol: visibleSymbols())
                if (auto const rank = rankFor(_analysis.typeOf(*symbol),
                                              symbol->kind == SymbolKind::Local ? RankLocal : RankOwn))
                    addSymbol(*symbol, *rank);
            forEachOpened([&](Member member) {
                if (auto const rank = rankFor(member.type, RankOpened); rank && member.type)
                    add(std::move(member), *rank);
            });
            for (auto const& function: _catalogue.functions() | std::views::filter(isForPrograms))
                if (!function.name.contains('.'))
                    if (auto const rank = rankFor(function.type, RankBuiltin))
                        add({ .text = function.name,
                              .kind = CandidateKind::Function,
                              .type = toString(function.type),
                              .builtin = function.name,
                              .rank = *rank });
            addModules();
        }

        void addModules()
        {
            auto const firstPart = [](std::string_view name) {
                return std::string { name.substr(0, name.find('.')) };
            };
            for (auto const& symbol: _analysis.symbols())
                if (symbol.kind == SymbolKind::Module && isOwn(symbol))
                    add(symbol.name, CandidateKind::Module, RankModule);
            for (auto const& [name, interface]: _analysis.imported())
                add(firstPart(name), CandidateKind::Module, RankModule);
            for (auto const& function: _catalogue.functions() | std::views::filter(isForPrograms))
                if (function.name.contains('.'))
                    add(firstPart(function.name), CandidateKind::Module, RankModule);
            for (auto const& [property, type]: _catalogue.properties())
                add(firstPart(property.name), CandidateKind::Module, RankModule);
        }

        void addCases()
        {
            for (auto const& symbol: _analysis.symbols())
                if (symbol.kind == SymbolKind::Case && isOwn(symbol) && !symbol.owner->name.contains('.'))
                    addSymbol(symbol, RankOwn);
            forEachOpened([&](Member member) {
                if (member.kind == MemberKind::Case)
                    add(std::move(member), RankOpened);
            });
            for (auto const* const name: { "Some", "None", "Ok", "Error" })
                add(name, CandidateKind::Case, RankBuiltin);
        }

        void addTypes()
        {
            if (!_spot.base.empty())
            {
                addMembersOf(_spot.base, [](MemberKind kind) {
                    return kind == MemberKind::Type || kind == MemberKind::Module;
                });
                return;
            }
            for (auto const& symbol: _analysis.symbols())
                if (symbol.kind == SymbolKind::Type && isOwn(symbol)
                    && !std::get<TypeRef>(*symbol.target).name.contains('.'))
                    add(symbol.name, CandidateKind::Type, RankOwn);
            forEachOpened([&](Member member) {
                if (member.kind == MemberKind::Type)
                    add(std::move(member), RankOpened);
            });
            for (auto const name: languageTypes())
                add(std::string { name }, CandidateKind::Type, RankBuiltin);
            for (auto const& type: _catalogue.types())
                add(type.name, CandidateKind::Type, RankBuiltin);
            for (auto const& [name, interface]: _analysis.imported())
                add(name.substr(0, name.find('.')), CandidateKind::Module, RankModule);
        }

        /// Adds the fields of the record of the place.
        /// @return Whether it is known to have any.
        bool addFieldsOfType()
        {
            if (!_spot.type)
                return false;
            auto const count = _candidates.size();
            for (auto& member: membersOfValue(_analysis, _catalogue, *_spot.type))
                if (member.kind == MemberKind::Field)
                    add(std::move(member), RankOwn);
            return _candidates.size() > count;
        }

        /// Adds the fields of all records of the file, for one whose type is not known yet.
        void addFieldsOfRecords()
        {
            for (auto const& symbol: _analysis.symbols())
                if (symbol.kind == SymbolKind::Field && isOwn(symbol))
                    addSymbol(symbol, RankLocal);
        }

        // }}}

        CompletionSpot const& _spot;
        Analysis const& _analysis;
        Catalogue const& _catalogue;
        SourcePosition _position;
        ModuleLister const& _modulesIn;
        std::string _around; ///< The inline modules around the place.
        std::vector<Candidate> _candidates;
        std::set<std::string, std::less<>>
            _texts; ///< Those that are there, since the first one of a name counts.
    };
} // namespace

std::vector<Candidate> candidatesAt(CompletionSpot const& spot,
                                    Analysis const& analysis,
                                    Catalogue const& catalogue,
                                    SourcePosition position,
                                    ModuleLister const& modulesIn)
{
    return Completer { spot, analysis, catalogue, position, modulesIn }.run();
}

Completions completionsAt(Analyzer& analyzer,
                          Catalogue const& catalogue,
                          std::filesystem::path const& path,
                          SourceLines const& lines,
                          SourcePosition position)
{
    // A place that the source does not have is moved to the nearest one.
    position = lines.positionAt(lines.offsetOf(position));
    auto [spot, analysis] = completionSpotAt(lines, position, [&](std::string text) {
        return std::optional { analyzer.analyze(path, std::move(text)) };
    });
    auto candidates = candidatesAt(spot, *analysis, catalogue, position, [&](std::string_view folder) {
        return analyzer.modulesIn(folder, path);
    });
    return { .spot = std::move(spot), .candidates = std::move(candidates) };
}

} // namespace endo::ide
