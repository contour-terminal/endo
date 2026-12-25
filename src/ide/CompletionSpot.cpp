// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <variant>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/CommandWord.hpp>
#include <frontend/syntax/TokenCursor.hpp>
#include <ide/CompletionSpot.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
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

    /// The text of a word that is not finished.
    struct Unquoted
    {
        std::string text;     ///< It, without quotes and backslashes.
        WordQuotes quotes {}; ///< Those that are still open at its end.
    };

    /// @param written The start of a word of a command, as written.
    /// @return What it stands for.
    [[nodiscard]] Unquoted unquoted(std::string_view written)
    {
        // What a backslash stands in front of in double quotes; in front of others it is itself.
        constexpr auto Escaped = std::string_view { "\"\\$" };
        auto result = Unquoted {};
        auto isEscaped = false;
        for (auto const index: std::views::iota(std::size_t { 0 }, written.size()))
        {
            auto const character = written[index];
            auto const next = index + 1 < written.size() ? written[index + 1] : '\0';
            auto const isDouble =
                result.quotes == WordQuotes::Double || result.quotes == WordQuotes::Interpolated;
            if (std::exchange(isEscaped, false))
            {
                result.text += character;
            }
            else if (character == '\\' && result.quotes != WordQuotes::Single
                     && (!isDouble || (next != '\0' && Escaped.contains(next))))
            {
                isEscaped = true;
            }
            else if (character == '\'' && !isDouble)
            {
                result.quotes = result.quotes == WordQuotes::None ? WordQuotes::Single : WordQuotes::None;
            }
            else if (character == '"' && isDouble)
            {
                result.quotes = WordQuotes::None;
            }
            else if (character == '"' && result.quotes == WordQuotes::None)
            {
                auto const isInterpolated = index > 0 && written[index - 1] == '$';
                result.quotes = isInterpolated ? WordQuotes::Interpolated : WordQuotes::Double;
                if (isInterpolated)
                    result.text.pop_back();
            }
            else
            {
                result.text += character;
            }
        }
        return result;
    }

    /// @return Whether a character can be in the name of a variable that `$` reads.
    [[nodiscard]] bool isInVariableName(char character)
    {
        return isDigit(character) || syntax::isVariableName({ &character, 1 });
    }

    /// @return The name of a variable around a place, if one stands there. Its characters are single bytes.
    [[nodiscard]] SourceRange variableNameAt(SourceLines const& lines, SourcePosition position)
    {
        auto const source = std::string_view { lines.source() };
        auto const at = lines.offsetOf(position);
        auto const isOutside = [](char character) {
            return !isInVariableName(character);
        };
        auto const front = source.substr(0, at) | std::views::reverse;
        auto const behind = source.substr(at);
        auto const before = std::ranges::find_if(front, isOutside) - front.begin();
        auto const after = std::ranges::find_if(behind, isOutside) - behind.begin();
        return { .line = position.line,
                 .column = position.column - static_cast<uint32_t>(before),
                 .endLine = position.line,
                 .endColumn = position.column + static_cast<uint32_t>(after) };
    }

    /// Finds out what one place is.
    class SpotFinder
    {
      public:
        /// @param analysis The source with the inserted name.
        /// @param lines The source without it.
        /// @param position Where the name stands.
        /// @param closing What was put behind the name, see completionSpotAt().
        SpotFinder(Analysis const& analysis,
                   SourceLines const& lines,
                   SourcePosition position,
                   std::string_view closing):
            _analysis { analysis },
            _lines { lines },
            _position { position },
            _closing { closing },

            _nodes { analysis.nodesAt(position) }
        {
        }

        [[nodiscard]] CompletionSpot run() &&
        {
            if (auto const name = variableNameAt(_lines, _position); isVariable(name))
            {
                write(name);
                _spot.place = CompletionPlace::Variable;
                return std::move(_spot);
            }
            if (auto const* const command = commandAround())
            {
                findInCommand(*command);
                return std::move(_spot);
            }
            if (auto const* const folder = folderOfList())
            {
                write(CompletionPlace::Argument, *folder);
                _spot.command = "ls";
                return std::move(_spot);
            }
            auto const word = wordAt(_lines, _position);
            write(word);
            if (isInText() || isInNumber(_lines, word, _position))
                return std::move(_spot);
            auto const lineStart = _lines.offsetOf({ .line = _position.line, .column = 1 });
            auto const front = std::string_view { _lines.source() }.substr(
                lineStart, _lines.offsetOf(startOf(word)) - lineStart);
            if (findInModuleLine(front))
                return std::move(_spot);
            if (!_nodes.empty())
                std::visit([&](auto const* node) { find(*node); }, _nodes.back());
            // In what the parser gave up, a word behind a dot belongs to something that is not known.
            else if (!front.ends_with('.'))
                _spot.place = CompletionPlace::Value;
            return std::move(_spot);
        }

      private:
        /// Remembers the word around the place.
        void write(SourceRange const& word)
        {
            auto const start = _lines.offsetOf(startOf(word));
            _spot.replaced = word;
            _spot.written = _lines.source().substr(start, _lines.offsetOf(_position) - start);
            _spot.prefix = _spot.written;
        }

        // {{{ Variables of the environment

        /// Only the parser knows whether a `$` is one: in single quotes, it is a character.
        /// @param name What could be the name of a variable.
        /// @return Whether the parser reads it as one, behind `$` or `${` or in an `export NAME=value`.
        [[nodiscard]] bool isVariable(SourceRange const& name) const
        {
            auto const start = startOf(name);
            auto const front = std::string_view { _lines.source() }.substr(0, _lines.offsetOf(start));
            auto const signs = front.ends_with("${") ? uint32_t { 2 } : uint32_t { front.ends_with('$') };
            // What a `$NAME` stands for has several nodes, and all of them have its range.
            auto const sign = SourcePosition { .line = start.line, .column = start.column - signs };
            return std::ranges::any_of(_nodes, [&](NodeRef const& node) {
                auto const* const expr = std::get_if<syntax::Expr const*>(&node);
                if (expr == nullptr || holds<syntax::ErrorExpr>(**expr))
                    return false;
                if (signs > 0)
                    return startOf((*expr)->range) == sign;
                auto const* const call = std::get_if<syntax::Call>(&(*expr)->node);
                auto const* const callee =
                    call == nullptr ? nullptr : std::get_if<syntax::BuiltinName>(&call->callee->node);
                return callee != nullptr && callee->name == "Env.set" && startOf((*expr)->range) == start;
            });
        }

        // }}}
        // {{{ Commands

        /// @return Whether the place is in a comment, or in a string that is no argument of a command.
        [[nodiscard]] bool isInText() const
        {
            return std::ranges::any_of(_analysis.tree().comments,
                                       [&](syntax::Comment const& each) { return isAround(each.range); })
                   || parentAs<syntax::StringLit>(0) != nullptr;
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

        /// The prompt reads `ls src` as a call of the built-in function with a string, but it is written as a
        /// command. No other call has a BuiltinName.
        /// @return The word behind such an `ls` if the place is in it, or null.
        [[nodiscard]] SourceRange const* folderOfList() const
        {
            for (auto const& node: _nodes)
            {
                auto const* const expr = std::get_if<syntax::Expr const*>(&node);
                auto const* const call =
                    expr == nullptr ? nullptr : std::get_if<syntax::Call>(&(*expr)->node);
                auto const* const name =
                    call == nullptr ? nullptr : std::get_if<syntax::BuiltinName>(&call->callee->node);
                if (name == nullptr || name->name != "ls")
                    continue;
                // `ls` alone has the `.` that it stands for, in its own place.
                auto const& word = call->arguments.front()->range;
                if (isAround(word) && endOf(call->callee->range) < startOf(word))
                    return &word;
            }
            return nullptr;
        }

        /// @return An argument in front of the place, see CompletionSpot::arguments.
        [[nodiscard]] std::string textOf(syntax::CommandArgument const& argument) const
        {
            auto const start = _lines.offsetOf(startOf(argument.range));
            auto written = _lines.source().substr(start, _lines.offsetOf(endOf(argument.range)) - start);
            auto const isPlain = argument.kind == syntax::ArgumentKind::Word
                                 && std::ranges::none_of(argument.parts, [](syntax::WordPart const& part) {
                                        return part.kind == syntax::WordPartKind::Interpolated;
                                    });
            return isPlain ? unquoted(written).text : std::move(written);
        }

        /// Remembers the word of a command around the place.
        void write(CompletionPlace place, SourceRange word)
        {
            if (word.endLine == _position.line)
            {
                word.endColumn -= static_cast<uint32_t>(CompletionName.size() + _closing.size());
            }
            else // a string without an end, which takes the lines below for its text
            {
                word.endLine = _position.line;
                word.endColumn = _position.column;
            }
            write(word);
            auto [text, quotes] = unquoted(_spot.written);
            _spot.place = place;
            _spot.prefix = std::move(text);
            _spot.quotes = quotes;
        }

        void findInCommand(syntax::CommandExpr const& command)
        {
            _spot.replaced = { .line = _position.line,
                               .column = _position.column,
                               .endLine = _position.line,
                               .endColumn = _position.column };
            for (auto const& stage: command.stages)
            {
                auto const* const program = std::get_if<syntax::ProgramStage>(&stage);
                if (program == nullptr || !isAround(program->range))
                    continue;
                if (isAround(program->program.range))
                {
                    write(CompletionPlace::Program, program->program.range);
                    return;
                }
                auto const argument = std::ranges::find_if(
                    program->arguments, [&](auto const& each) { return isAround(each.range); });
                auto const redirect = std::ranges::find_if(program->redirects, [&](auto const& each) {
                    return each.target && isAround(each.target->range);
                });
                if (argument != program->arguments.end())
                {
                    write(CompletionPlace::Argument, argument->range);
                    for (auto const& each: std::ranges::subrange(program->arguments.begin(), argument))
                        _spot.arguments.push_back(textOf(each));
                }
                else if (redirect != program->redirects.end())
                {
                    write(CompletionPlace::Path, redirect->target->range);
                }
                else
                {
                    continue;
                }
                _spot.command = textOf(program->program);
                return;
            }
        }

        // }}}
        // {{{ Lines with the name of a module

        /// Finds the place in an `import` or `open`, which the parser reads as a whole or not at all.
        /// @param front The line in front of the word.
        /// @return Whether it is such a line.
        [[nodiscard]] bool findInModuleLine(std::string_view front)
        {
            constexpr auto Blanks = std::string_view { " \t" };
            auto const skipBlanks = [&] {
                front.remove_prefix(std::min(front.find_first_not_of(Blanks), front.size()));
            };
            skipBlanks();
            auto const word = front.substr(0, front.find_first_of(Blanks));
            if ((word != "import" && word != "open") || word.size() == front.size())
                return false;
            front.remove_prefix(word.size());
            skipBlanks();

            // `open Tools with (twice, ` lists members.
            if (front.contains('('))
            {
                if (front.contains(')'))
                    return false;
                _spot.place = CompletionPlace::Member;
                _spot.base = front.substr(0, front.find_first_of(" \t("));
                return true;
            }
            if (front.contains(' '))
                return true;
            if (!front.empty() && !front.ends_with('.'))
                return false;
            if (front == ".")
                return true; // no module stands in front of the dot
            _spot.place = word == "import" ? CompletionPlace::Import : CompletionPlace::Open;
            _spot.base = front.substr(0, front.empty() ? 0 : front.size() - 1);
            return true;
        }

        // }}}
        // {{{ Nodes of the tree

        void find(syntax::Expr const& expr)
        {
            std::visit([&](auto const& node) { find(expr, node); }, expr.node);
        }

        /// For all expressions without a rule of their own.
        template <typename Node>
        void find(syntax::Expr const& /*expr*/, Node const& /*node*/)
        {
            _spot.place = CompletionPlace::Value;
        }

        void find(syntax::Expr const& /*expr*/, syntax::StringLit const& /*node*/) {}

        void find(syntax::Expr const& /*expr*/, syntax::NumberLit const& /*node*/) {}

        void find(syntax::Expr const& /*expr*/, syntax::ValueParameter const& /*node*/) {}

        void find(syntax::Expr const& /*expr*/, syntax::ValueFulfils const& /*node*/) {}

        /// Its words are looked at before, see findInCommand().
        void find(syntax::Expr const& /*expr*/, syntax::CommandExpr const& /*node*/) {}

        void find(syntax::Expr const& expr, syntax::Name const& /*node*/)
        {
            if (auto const* const update = parentAs<syntax::Update>(1);
                update != nullptr && !isAround(update->base->range) && isFieldName(update->fields))
            {
                _spot.place = CompletionPlace::Field;
                _spot.type = _analysis.typeOf(update->base->id);
                return;
            }
            if (auto const* const piped = pipedInto(expr))
            {
                _spot.place = CompletionPlace::Function;
                _spot.type = _analysis.typeOf(piped->id);
                return;
            }
            _spot.place = CompletionPlace::Value;
            auto const* const record = parentAs<syntax::Record>(1);
            if ((record != nullptr && isFieldName(record->fields)) || isAloneInBraces())
                _spot.fieldNames = FieldNames::Possible;
        }

        void find(syntax::Expr const& /*expr*/, syntax::Field const& field)
        {
            _spot.place = CompletionPlace::Member;
            _spot.base = pathOf(*field.base).value_or(std::string {});
            _spot.type = _analysis.typeOf(field.base->id);
            if (!_spot.type || field.access != syntax::FieldAccess::Optional)
                return;
            if (auto const* const option =
                    std::get_if<typedtree::OptionType>(&_spot.type->types[_spot.type->type]))
                _spot.type->type = option->value;
        }

        void find(syntax::TypeExpr const& type)
        {
            auto const* const named = std::get_if<syntax::NamedType>(&type.node);
            if (named == nullptr)
                return;
            _spot.place = CompletionPlace::Type;
            _spot.base = frontOf(named->name);
        }

        void find(syntax::Pattern const& pattern)
        {
            if (std::holds_alternative<syntax::RecordPattern>(pattern.node) || isInRecordPattern())
            {
                _spot.place = CompletionPlace::Field;
                _spot.type = typeOfRecordPattern();
                return;
            }
            if (auto const* const constructor = std::get_if<syntax::ConstructorPattern>(&pattern.node))
                _spot.base = frontOf(constructor->name);
            // In a definition, a parameter or a loop, a new name is made up here.
            auto const isInArm = std::ranges::any_of(
                _nodes | std::views::reverse | std::views::drop_while(isPattern) | std::views::take(1),
                [](NodeRef const& node) {
                    auto const* const expr = std::get_if<syntax::Expr const*>(&node);
                    return expr != nullptr
                           && (holds<syntax::Match>(**expr) || holds<syntax::TryWith>(**expr));
                });
            if (isInArm || !_spot.base.empty())
                _spot.place = CompletionPlace::Case;
        }

        /// Behind a word such as `type`, a new name is made up. An ErrorStmt has nothing in it.
        void find(syntax::Stmt const& statement)
        {
            if (std::holds_alternative<syntax::ErrorStmt>(statement.node))
                _spot.place = CompletionPlace::Value;
        }

        // }}}
        // {{{ What is around the place

        /// @return The path in front of the last dot of a name; empty if it has none.
        [[nodiscard]] static std::string frontOf(std::string_view name)
        {
            auto const dot = name.rfind('.');
            return std::string { dot == std::string_view::npos ? std::string_view {} : name.substr(0, dot) };
        }

        /// @return The type of the innermost record pattern whose type is known.
        [[nodiscard]] std::optional<Scheme> typeOfRecordPattern() const
        {
            for (auto const& node: _nodes | std::views::reverse)
                if (auto const* const pattern = std::get_if<syntax::Pattern const*>(&node);
                    pattern != nullptr && std::holds_alternative<syntax::RecordPattern>((*pattern)->node))
                    if (auto type = _analysis.typeOf((*pattern)->id))
                        return type;
            return std::nullopt;
        }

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

        Analysis const& _analysis;
        SourceLines const& _lines;
        SourcePosition _position;
        std::string_view _closing;
        std::vector<NodeRef> _nodes; ///< Those around the place, the outermost first.
        CompletionSpot _spot;
    };

    /// Adds what the name at the place hides in a line of the prompt.
    /// @param spot What the place is with the name.
    /// @param analysis The part of the line with it.
    /// @param source The line without it.
    void openForPrompt(CompletionSpot& spot, Analysis const& analysis, SourceLines const& source)
    {
        if (spot.place != CompletionPlace::Value)
            return;
        auto const start = startOf(spot.replaced);
        auto const& statements = analysis.tree().statements;
        if (!statements.empty() && startOf(statements.front()->range) == start)
        {
            spot.place = CompletionPlace::Program;
            return;
        }
        auto front = std::string_view { source.source() }.substr(0, source.offsetOf(start));
        front = front.substr(0, front.find_last_not_of(" \t") + 1);
        // `->`, `|>` and the like are other signs.
        constexpr auto Signs = std::string_view { "<>=|-" };
        if ((front.ends_with('>') || front.ends_with('<'))
            && (front.size() == 1 || !Signs.contains(front[front.size() - 2])))
            spot.fileNames = FileNames::Possible;
    }

    /// @param quotes Quotes that are open.
    /// @return What closes them; empty for none.
    [[nodiscard]] std::string_view closingOf(WordQuotes quotes)
    {
        switch (quotes)
        {
            case WordQuotes::None: break;
            case WordQuotes::Single: return "'";
            case WordQuotes::Double:
            case WordQuotes::Interpolated: return "\"";
        }
        return {};
    }
} // namespace

FoundSpot completionSpotAt(SourceLines const& source,
                           SourcePosition position,
                           Examine const& examine,
                           syntax::Dialect dialect)
{
    auto const at = source.offsetOf(position);
    auto const findWith = [&](std::string_view closing) {
        auto text = source.source();
        text.insert(at, closing);
        text.insert(at, CompletionName);
        auto result = FoundSpot { .spot = {}, .analysis = examine(std::move(text)) };
        if (result.analysis)
        {
            result.spot = SpotFinder { *result.analysis, source, position, closing }.run();
            if (dialect == syntax::Dialect::Prompt)
                openForPrompt(result.spot, *result.analysis, source);
        }
        return result;
    };
    auto const lineStart = source.offsetOf({ .line = position.line, .column = 1 });
    auto const front = std::string_view { source.source() }.substr(lineStart, at - lineStart);
    auto const closing = closingOf(unquoted(front).quotes);
    if (dialect == syntax::Dialect::Prompt)
    {
        // A variable without its end is a mistake, and no variable. It counts only if it is one with the end.
        auto const name = variableNameAt(source, position);
        auto const beforeName =
            std::string_view { source.source() }.substr(0, source.offsetOf(startOf(name)));
        auto const behindName = std::string_view { source.source() }.substr(source.offsetOf(endOf(name)));
        auto ends = std::vector<std::string> {};
        if (beforeName.ends_with("${") && !behindName.starts_with('}'))
            ends = { "}", std::string { "}" }.append(closing) };
        else if (front.contains("export ") && !behindName.starts_with('='))
            ends = { "=" };
        for (auto const& end: ends)
            if (auto ended = findWith(end); ended.spot.place == CompletionPlace::Variable)
                return ended;
    }

    auto found = findWith({});
    if (found.spot.place != CompletionPlace::None && found.spot.place != CompletionPlace::Value)
        return found;

    // The parser gives up a string without an end. Whether a quote starts one, only the parser can tell, so
    // the text with its end counts only if the place is in that string then.
    if (closing.empty())
        return found;
    auto closed = findWith(closing);
    auto const isInString = closed.spot.quotes != WordQuotes::None
                            || closed.spot.place == CompletionPlace::None
                            || closed.spot.place == CompletionPlace::Variable;
    return isInString ? std::move(closed) : std::move(found);
}

} // namespace endo::ide
