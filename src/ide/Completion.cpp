// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <map>
#include <ranges>
#include <set>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

#include <frontend/Utf8.hpp>
#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/syntax/TokenCursor.hpp>
#include <ide/Completion.hpp>
#include <ide/Members.hpp>
#include <ide/Words.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
    /// What is put at the place. No program has such a name.
    constexpr auto Inserted = std::string_view { "completionIsAskedForHere" };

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

    /// Finds the word around a place.
    [[nodiscard]] SourceRange wordAt(SourceLines const& lines, SourcePosition position)
    {
        auto const line = lines.line(position.line);
        auto start = uint32_t { 1 };
        auto column = uint32_t { 1 };
        auto rest = line;
        while (!rest.empty())
        {
            auto const character = firstCharacterOf(rest);
            auto const isPart = syntax::isNameCharacter(character.value);
            if (!isPart && column >= position.column)
                break;
            rest.remove_prefix(character.length);
            ++column;
            if (!isPart)
                start = column;
        }
        return { .line = position.line, .column = start, .endLine = position.line, .endColumn = column };
    }

    /// @param word The word around a place.
    /// @return Whether a number is written there, as `12`, `2MB` or `1.`, and not the part of a tuple.
    [[nodiscard]] bool isInNumber(SourceLines const& lines, SourceRange const& word, SourcePosition position)
    {
        auto const start = lines.offsetOf(startOf(word));
        auto const& source = lines.source();
        if (startOf(word) < position)
            return isDigit(source[start]);
        if (start == 0 || source[start - 1] != '.')
            return false;
        auto const number = wordAt(lines, lines.positionAt(start - 1));
        auto const first = lines.offsetOf(startOf(number));
        return isDigit(source[first]) && (first == 0 || source[first - 1] != '.');
    }

    /// Gathers what can stand at one place.
    class Completer
    {
      public:
        /// @param analysis The source with the inserted name.
        /// @param position Where that stands.
        Completer(Analysis const& analysis, Catalogue const& catalogue, SourcePosition position):
            _analysis { analysis },
            _catalogue { catalogue },
            _position { position },
            _nodes { analysis.nodesAt(position) },
            _around { modulesAround(analysis, position) }
        {
        }

        /// @return Whether the place is in a comment, or in a string that is no argument of a command.
        [[nodiscard]] bool isInText() const
        {
            return std::ranges::any_of(_analysis.tree().comments,
                                       [&](syntax::Comment const& each) { return isAround(each.range); })
                   || (parentAs<syntax::StringLit>(0) != nullptr && commandAround() == nullptr);
        }

        /// @return The command if the place is in one of its words, or null.
        [[nodiscard]] syntax::CommandExpr const* commandAround() const
        {
            if (auto const* const command = parentAs<syntax::CommandExpr>(0))
                return command;
            // The text in quotes is a node, with one more around it if it has holes.
            if (parentAs<syntax::StringLit>(0) == nullptr)
                return nullptr;
            return parentAs<syntax::CommandExpr>(parentAs<syntax::Interpolation>(1) == nullptr ? 1 : 2);
        }

        /// @param before The character in front of the word; 0 if there is none.
        void run(char before, Completions& result) &&
        {
            if (!_nodes.empty())
                std::visit([&](auto const* node) { complete(*node); }, _nodes.back());
            // In what the parser gave up, a word behind a dot belongs to something that is not known.
            else if (before != '.')
                addNames();
            std::ranges::sort(
                _candidates, {}, [](Candidate const& each) { return std::tie(each.rank, each.text); });
            result.candidates = std::move(_candidates);
        }

      private:
        // {{{ What the place is

        void complete(syntax::Expr const& expr)
        {
            std::visit([&](auto const& node) { complete(expr, node); }, expr.node);
        }

        /// For all expressions without a rule of their own.
        template <typename Node>
        void complete(syntax::Expr const& /*expr*/, Node const& /*node*/)
        {
            addNames();
        }

        void complete(syntax::Expr const& /*expr*/, syntax::StringLit const& /*node*/) {}

        void complete(syntax::Expr const& /*expr*/, syntax::NumberLit const& /*node*/) {}

        void complete(syntax::Expr const& /*expr*/, syntax::ValueParameter const& /*node*/) {}

        void complete(syntax::Expr const& expr, syntax::Name const& /*node*/)
        {
            if (auto const* const update = parentAs<syntax::Update>(1))
                if (!isAround(update->base->range) && isFieldName(update->fields)
                    && addFieldsOf(update->base->id))
                    return;
            if (auto const* const record = parentAs<syntax::Record>(1);
                record != nullptr && isFieldName(record->fields))
                addFieldsOfRecords();
            if (isAloneInBraces())
                addFieldsOfRecords();
            if (auto const* const piped = pipedInto(expr))
            {
                addFunctionsFor(*piped);
                return;
            }
            addNames();
        }

        void complete(syntax::Expr const& /*expr*/, syntax::Field const& field)
        {
            if (auto type = _analysis.typeOf(field.base->id))
            {
                auto const* const option = std::get_if<typedtree::OptionType>(&type->types[type->type]);
                if (field.access == syntax::FieldAccess::Optional && option != nullptr)
                    type->type = option->value;
                for (auto& member: membersOfValue(_analysis, _catalogue, *type))
                {
                    auto const rank = member.kind == MemberKind::Field ? RankOwn : RankBuiltin;
                    add(std::move(member), rank);
                }
                return;
            }
            if (auto const path = pathOf(*field.base))
                addMembers(membersOfModule(_analysis, _catalogue, *path, _around));
        }

        /// Its words are looked at before, see completeCommand().
        void complete(syntax::Expr const& /*expr*/, syntax::CommandExpr const& /*node*/) {}

        void complete(syntax::TypeExpr const& type)
        {
            auto const* const named = std::get_if<syntax::NamedType>(&type.node);
            if (named == nullptr)
                return;
            auto const dot = named->name.rfind('.');
            if (dot != std::string::npos)
            {
                for (auto& member:
                     membersOfModule(_analysis, _catalogue, named->name.substr(0, dot), _around))
                    if (member.kind == MemberKind::Type || member.kind == MemberKind::Module)
                        add(std::move(member), RankOwn);
                return;
            }
            addTypes();
        }

        void complete(syntax::Pattern const& pattern)
        {
            // In a definition, a parameter or a loop, a new name is made up here.
            auto const isInArm = std::ranges::any_of(
                _nodes | std::views::reverse | std::views::drop_while(isPattern) | std::views::take(1),
                [](NodeRef const& node) {
                    auto const* const expr = std::get_if<syntax::Expr const*>(&node);
                    return expr != nullptr
                           && (holds<syntax::Match>(**expr) || holds<syntax::TryWith>(**expr));
                });
            if (std::holds_alternative<syntax::RecordPattern>(pattern.node) || isInRecordPattern())
            {
                addFieldsOfPattern();
                return;
            }
            auto const* const constructor = std::get_if<syntax::ConstructorPattern>(&pattern.node);
            if (constructor != nullptr && constructor->name.contains('.'))
            {
                auto const path = constructor->name.substr(0, constructor->name.rfind('.'));
                for (auto& member: membersOfModule(_analysis, _catalogue, path, _around))
                    if (member.kind == MemberKind::Case)
                        add(std::move(member), RankOwn);
                return;
            }
            if (!isInArm)
                return;
            addCases();
            for (auto const* const word: { "true", "false" })
                add(word, CandidateKind::Keyword, RankKeyword);
        }

        /// Behind a word such as `type`, a new name is made up. An ErrorStmt has nothing in it.
        void complete(syntax::Stmt const& statement)
        {
            if (std::holds_alternative<syntax::ErrorStmt>(statement.node))
                addNames();
        }

        // }}}
        // {{{ What is around the place

        template <typename Node>
        [[nodiscard]] static bool holds(syntax::Expr const& expr)
        {
            return std::holds_alternative<Node>(expr.node);
        }

        [[nodiscard]] static bool isPattern(NodeRef const& node)
        {
            return std::holds_alternative<syntax::Pattern const*>(node);
        }

        [[nodiscard]] bool isAround(SourceRange const& range) const
        {
            return startOf(range) <= _position && _position < endOf(range);
        }

        /// @param distance How many levels to go up.
        /// @return The expression there if it is of a kind, or null.
        template <typename Node>
        [[nodiscard]] Node const* parentAs(std::size_t distance) const
        {
            if (_nodes.size() <= distance)
                return nullptr;
            auto const* const expr = std::get_if<syntax::Expr const*>(&_nodes[_nodes.size() - 1 - distance]);
            return expr == nullptr ? nullptr : std::get_if<Node>(&(*expr)->node);
        }

        [[nodiscard]] bool isFieldName(std::span<syntax::FieldInit const> fields) const
        {
            return std::ranges::any_of(fields, [&](syntax::FieldInit const& field) {
                return field.form == syntax::FieldForm::Bare && isAround(field.range);
            });
        }

        /// @return Whether the place is `{ name }`, which is read as a block but can become a record.
        [[nodiscard]] bool isAloneInBraces() const
        {
            auto const* const block = parentAs<syntax::Block>(2);
            return block != nullptr && block->style == syntax::BlockStyle::Braces
                   && block->statements.size() == 1 && parentAs<syntax::Seq>(3) == nullptr;
        }

        [[nodiscard]] bool isInRecordPattern() const
        {
            if (_nodes.size() < 2)
                return false;
            auto const* const pattern = std::get_if<syntax::Pattern const*>(&_nodes[_nodes.size() - 2]);
            auto const* const record =
                pattern == nullptr ? nullptr : std::get_if<syntax::RecordPattern>(&(*pattern)->node);
            return record != nullptr && std::ranges::any_of(record->fields, [&](auto const& field) {
                       return field.form == syntax::FieldForm::Bare && isAround(field.range);
                   });
        }

        /// @param name The innermost expression.
        /// @return What stands in front of a `|>` if the name is the function behind it, or null.
        [[nodiscard]] syntax::Expr const* pipedInto(syntax::Expr const& name) const
        {
            auto const* const call = parentAs<syntax::Call>(1);
            if (call != nullptr && call->callee.get() != &name)
                return nullptr;
            auto const* const pipe = parentAs<syntax::Binary>(call == nullptr ? 1 : 2);
            auto const isPiped =
                pipe != nullptr && pipe->op == syntax::BinaryOp::Pipe && isAround(pipe->right->range);
            return isPiped ? pipe->left.get() : nullptr;
        }

        /// @return The name of a module or type that an expression could be; nothing if it is something else.
        [[nodiscard]] static std::optional<std::string> pathOf(syntax::Expr const& expr)
        {
            if (auto const* const name = std::get_if<syntax::Name>(&expr.node))
                return name->name;
            auto const* const field = std::get_if<syntax::Field>(&expr.node);
            if (field == nullptr)
                return std::nullopt;
            return pathOf(*field->base).transform([&](std::string const& base) {
                return base + "." + field->name;
            });
        }

        // }}}
        // {{{ What can stand there

        void add(Candidate candidate)
        {
            if (candidate.text != Inserted && !candidate.text.contains(Inserted)
                && _texts.insert(candidate.text).second)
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

        void addMembers(std::vector<Member> members)
        {
            for (auto& member: members)
                add(std::move(member), RankOwn);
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
                for (auto& member: membersOfModule(_analysis, _catalogue, open->module.name, _around))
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
            for (auto const& function: _catalogue.functions())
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

        /// @param piped The value that the function gets.
        void addFunctionsFor(syntax::Expr const& piped)
        {
            auto const value = _analysis.typeOf(piped.id);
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
            for (auto const& function: _catalogue.functions())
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
            for (auto const& function: _catalogue.functions())
                if (function.name.contains('.'))
                    add(firstPart(function.name), CandidateKind::Module, RankModule);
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

        /// Adds the fields of the value of an expression or pattern.
        /// @return Whether it is known to have any.
        bool addFieldsOf(syntax::NodeId node)
        {
            auto const type = _analysis.typeOf(node);
            if (!type)
                return false;
            auto const count = _candidates.size();
            for (auto& member: membersOfValue(_analysis, _catalogue, *type))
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

        void addFieldsOfPattern()
        {
            for (auto const& node: _nodes | std::views::reverse)
                if (auto const* const pattern = std::get_if<syntax::Pattern const*>(&node);
                    pattern != nullptr && std::holds_alternative<syntax::RecordPattern>((*pattern)->node)
                    && addFieldsOf((*pattern)->id))
                    return;
            addFieldsOfRecords();
        }

        // }}}

        Analysis const& _analysis;
        Catalogue const& _catalogue;
        SourcePosition _position;
        std::vector<NodeRef> _nodes; ///< Those around the place, the outermost first.
        std::string _around;         ///< The inline modules around the place.
        std::vector<Candidate> _candidates;
        std::set<std::string, std::less<>>
            _texts; ///< Those that are there, since the first one of a name counts.
    };

    /// Finds out where in a command a place is.
    /// @param command The command, with the inserted name.
    /// @param lines The source without it.
    /// @param position The place.
    /// @return What is written there; nothing between the words.
    [[nodiscard]] std::optional<CommandPlace> placeIn(syntax::CommandExpr const& command,
                                                      SourceLines const& lines,
                                                      SourcePosition position)
    {
        auto const isAround = [&](SourceRange const& range) {
            return startOf(range) <= position && position < endOf(range);
        };
        auto const placeOf =
            [&](CommandPart part, std::string program, std::size_t argument, SourceRange range) {
                if (range.endLine == position.line)
                    range.endColumn -= static_cast<uint32_t>(Inserted.size());
                auto const start = lines.offsetOf(startOf(range));
                return CommandPlace { .part = part,
                                      .program = std::move(program),
                                      .argument = argument,
                                      .range = range,
                                      .text =
                                          lines.source().substr(start, lines.offsetOf(position) - start) };
            };
        for (auto const& stage: command.stages)
        {
            auto const* const program = std::get_if<syntax::ProgramStage>(&stage);
            if (program == nullptr || !isAround(program->range))
                continue;
            if (isAround(program->program.range))
                return placeOf(CommandPart::Program, {}, 0, program->program.range);
            auto name = std::string {};
            for (auto const& part: program->program.parts)
                name += part.text;
            for (auto const index: std::views::iota(std::size_t { 0 }, program->arguments.size()))
                if (auto const& range = program->arguments[index].range; isAround(range))
                    return placeOf(CommandPart::Argument, std::move(name), index + 1, range);
            for (auto const& redirect: program->redirects)
                if (redirect.target && isAround(redirect.target->range))
                    return placeOf(CommandPart::File, std::move(name), 0, redirect.target->range);
        }
        return std::nullopt;
    }

    /// The words that a line with the name of a module starts with.
    constexpr auto ModuleLines = std::to_array<std::string_view>({ "import", "open" });

    /// Completes the name in an `import` or `open`, which the parser reads as a whole or not at all.
    /// @param front The line in front of the word.
    /// @param around The inline modules around it.
    /// @return Whether it is such a line.
    [[nodiscard]] bool completeModuleLine(Analyzer& analyzer,
                                          Analysis const& analysis,
                                          Catalogue const& catalogue,
                                          std::string_view front,
                                          std::string_view around,
                                          Completions& result)
    {
        front.remove_prefix(std::min(front.find_first_not_of(" \t"), front.size()));
        auto const word = front.substr(0, front.find_first_of(" \t"));
        if (!std::ranges::contains(ModuleLines, word) || word.size() == front.size())
            return false;
        front.remove_prefix(word.size());
        front.remove_prefix(std::min(front.find_first_not_of(" \t"), front.size()));
        auto const add = [&](std::string text, CandidateKind kind, std::string type) {
            result.candidates.push_back({ .text = std::move(text),
                                          .kind = kind,
                                          .type = std::move(type),
                                          .builtin = {},
                                          .rank = RankOwn });
        };

        // `open Tools with (twice, ` lists members.
        if (auto const list = front.find('('); list != std::string_view::npos)
        {
            if (front.contains(')'))
                return false;
            for (auto& member:
                 membersOfModule(analysis, catalogue, front.substr(0, front.find_first_of(" \t(")), around))
                add(std::move(member.name), kindOf(member.kind), member.type ? toString(*member.type) : "");
            return true;
        }
        if (front.contains(' ') || (!front.empty() && !front.ends_with('.')))
            return front.contains(' ');
        auto const path = front.empty() ? front : front.substr(0, front.size() - 1);
        if (path.empty() && !front.empty())
            return true; // only a dot, with no module in front of it
        if (word == "import")
        {
            for (auto& name: analyzer.modulesIn(path, analysis.path()))
                add(std::move(name), CandidateKind::Module, {});
            return true;
        }
        if (!path.empty())
        {
            for (auto& member: membersOfModule(analysis, catalogue, path, around))
                if (member.kind == MemberKind::Module)
                    add(std::move(member.name), CandidateKind::Module, {});
            return true;
        }
        auto names = std::set<std::string> {};
        for (auto const& [name, interface]: analysis.imported())
            names.insert(name);
        for (auto const& symbol: analysis.symbols())
            if (symbol.kind == SymbolKind::Module && symbol.definition
                && symbol.definition->file == analysis.path())
                names.insert(symbol.name);
        for (auto const& function: catalogue.functions())
            if (auto const dot = function.name.find('.'); dot != std::string::npos)
                names.insert(function.name.substr(0, dot));
        for (auto const& name: names)
            add(name, CandidateKind::Module, {});
        return true;
    }
} // namespace

Completions completionsAt(Analyzer& analyzer,
                          Catalogue const& catalogue,
                          std::filesystem::path const& path,
                          SourceLines const& lines,
                          SourcePosition position)
{
    // A place that the source does not have is moved to the nearest one.
    position = lines.positionAt(lines.offsetOf(position));
    auto result = Completions { .word = wordAt(lines, position), .candidates = {}, .command = {} };
    auto const start = lines.offsetOf(startOf(result.word));
    auto const at = lines.offsetOf(position);
    auto source = lines.source();
    source.insert(at, Inserted);
    auto const analysis = analyzer.analyze(path, std::move(source));
    auto completer = Completer { analysis, catalogue, position };
    if (auto const* const command = completer.commandAround())
    {
        result.command = placeIn(*command, lines, position);
        if (result.command && result.command->part == CommandPart::Program)
            for (auto const& builtin: BuiltinCommands)
                if (builtin.use == CommandUse::Files)
                    result.candidates.push_back({ .text = std::string { builtin.name },
                                                  .kind = CandidateKind::Command,
                                                  .type = {},
                                                  .builtin = {},
                                                  .rank = RankBuiltin });
        return result;
    }
    if (completer.isInText() || isInNumber(lines, result.word, position))
        return result;

    auto const lineStart = lines.offsetOf({ .line = position.line, .column = 1 });
    auto const front = std::string_view { lines.source() }.substr(lineStart, start - lineStart);
    auto const around = modulesAround(analysis, position);
    if (!completeModuleLine(analyzer, analysis, catalogue, front, around, result))
        std::move(completer).run(front.empty() ? '\0' : front.back(), result);
    return result;
}

} // namespace endo::ide
