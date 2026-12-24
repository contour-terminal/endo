// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <ranges>
#include <utility>
#include <variant>

#include <frontend/Utf8.hpp>
#include <frontend/prompt/PromptHighlights.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

namespace
{
    using syntax::LineToken;

    constexpr auto Blanks = std::string_view { " \t\r\n" };
    constexpr auto CommentStarts = std::array<std::string_view, 3> { "#", "//", "(*" };
    constexpr auto StringStarts = std::array<std::string_view, 4> { "\"", "'", "$\"", "$'" };

    constexpr auto StringTokens =
        std::array { Token::String,         Token::DblQuoteStart, Token::DblQuoteEnd,
                     Token::StringFragment, Token::FStringStart,  Token::FStringEnd };
    constexpr auto NumberTokens = std::array { Token::Number, Token::AmpNumber };
    constexpr auto VariableTokens =
        std::array { Token::DollarName, Token::DollarBraceName, Token::DollarQuestion, Token::DollarNumber,
                     Token::DollarNot,  Token::DollarDollar,    Token::TypeVar };

    /// The tokens behind which a word is the name of a program.
    constexpr auto CommandStarts = std::array { Token::Pipe,   Token::Ampersand, Token::DollarRndOpen,
                                                Token::AmpAmp, Token::PipePipe,  Token::Semicolon };

    [[nodiscard]] bool startsWithAny(std::string_view text, std::span<std::string_view const> starts)
    {
        return std::ranges::any_of(starts, [&](std::string_view start) { return text.starts_with(start); });
    }

    /// @param previous The token in front of it; null for the first one of a part.
    /// @param text How it is written.
    /// @return How a word of a command is shown; nothing for an argument that is just text.
    [[nodiscard]] std::optional<HighlightKind> kindOfWord(LineToken const& token,
                                                          LineToken const* previous,
                                                          std::string_view text)
    {
        if (token.startsPart || (previous != nullptr && std::ranges::contains(CommandStarts, previous->kind)))
            return HighlightKind::Command;
        if (token.hasSpaceBefore && text.starts_with('-'))
            return HighlightKind::Option;
        return std::nullopt;
    }

    /// @return How a token is shown if nothing more is known about it.
    [[nodiscard]] std::optional<HighlightKind> kindOfToken(LineToken const& token,
                                                           LineToken const* previous,
                                                           std::string_view text)
    {
        if (token.kind == Token::EndOfInput || token.kind == Token::Invalid)
            return std::nullopt;
        if (token.isBareWord)
            return kindOfWord(token, previous, text);
        if (token.kind == Token::Identifier)
            return token.word == syntax::Word::None ? HighlightKind::Variable : HighlightKind::Keyword;
        if (std::ranges::contains(StringTokens, token.kind))
            return HighlightKind::String;
        if (std::ranges::contains(NumberTokens, token.kind))
            return HighlightKind::Number;
        if (std::ranges::contains(VariableTokens, token.kind))
            return HighlightKind::Variable;
        return HighlightKind::Operator;
    }

    /// @param id A name.
    /// @return Whether it is a type, a case, a function or another value.
    [[nodiscard]] HighlightKind kindOfName(syntax::NodeId id, TypedFile const& typed)
    {
        if (auto const target = typed.resolved.targets.find(id); target != typed.resolved.targets.end())
        {
            if (std::holds_alternative<CaseRef>(target->second))
                return HighlightKind::Case;
            if (std::holds_alternative<TypeRef>(target->second)
                || std::holds_alternative<TryRef>(target->second))
                return HighlightKind::Type;
        }
        auto const type = typed.typeOf.find(id);
        auto const isFunction = type != typed.typeOf.end()
                                && std::holds_alternative<typedtree::FunctionType>(typed.types[type->second]);
        return isFunction ? HighlightKind::Function : HighlightKind::Variable;
    }
} // namespace

PlaceTable::PlaceTable(std::string source): _source { std::move(source) }
{
    auto offset = std::size_t { 0 };
    _lines.push_back(_source.starts_with(ByteOrderMark) ? 1 : 0);
    _characters.reserve(_source.size() + 1);
    while (offset < _source.size())
    {
        _characters.push_back(offset);
        if (_source[offset] == '\n')
            _lines.push_back(_characters.size());
        offset +=
            std::max(firstCharacterOf(std::string_view { _source }.substr(offset)).length, std::size_t { 1 });
    }
    _characters.push_back(_source.size());
}

std::size_t PlaceTable::offsetOf(SourcePosition position) const noexcept
{
    auto const line = std::max(position.line, 1U);
    if (line > _lines.size())
        return _source.size();
    // The place behind the last character of a line is that of its line break.
    auto const last = line < _lines.size() ? _lines[line] - 1 : _characters.size() - 1;
    return _characters[std::min(_lines[line - 1] + std::max(position.column, 1U) - 1, last)];
}

SourcePosition PlaceTable::positionAt(std::size_t offset) const noexcept
{
    auto const character = static_cast<std::size_t>(
        std::ranges::distance(_characters.begin(), std::ranges::lower_bound(_characters, offset)));
    auto const line = std::ranges::distance(_lines.begin(), std::ranges::upper_bound(_lines, character));
    return { .line = static_cast<uint32_t>(line),
             .column = static_cast<uint32_t>(character - _lines[static_cast<std::size_t>(line) - 1]) + 1 };
}

std::vector<SourceRange> commentsIn(PlaceTable const& lines, std::span<LineToken const> tokens)
{
    // The tokens in the hole of a string stand behind the string, which contains them.
    auto places =
        tokens | std::views::transform([&](LineToken const& token) {
            return std::pair { lines.offsetOf(startOf(token.range)), lines.offsetOf(endOf(token.range)) };
        })
        | std::ranges::to<std::vector>();
    places.emplace_back(lines.source().size(), lines.source().size());
    std::ranges::sort(places);

    auto comments = std::vector<SourceRange> {};
    auto behind = std::size_t { 0 };
    for (auto const& [start, end]: places)
    {
        if (start > behind)
        {
            auto const gap = std::string_view { lines.source() }.substr(behind, start - behind);
            auto const first = gap.find_first_not_of(Blanks);
            if (first != std::string_view::npos && startsWithAny(gap.substr(first), CommentStarts))
            {
                auto const from = lines.positionAt(behind + first);
                auto const to = lines.positionAt(behind + gap.find_last_not_of(Blanks) + 1);
                comments.push_back(
                    { .line = from.line, .column = from.column, .endLine = to.line, .endColumn = to.column });
            }
        }
        behind = std::max(behind, end);
    }
    return comments;
}

PromptHighlighter::PromptHighlighter(std::string source): _lines { std::move(source) }
{
}

void PromptHighlighter::addPart(std::span<LineToken const> tokens, TypedFile const* typed)
{
    auto const* previous = static_cast<LineToken const*>(nullptr);
    for (auto const& token: tokens)
    {
        if (auto const kind = kindOfToken(token, previous, textOf(token.range)))
            add(token.range, *kind);
        previous = &token;
    }
    _tokens.append_range(tokens);
    if (typed != nullptr)
        for (auto const& statement: typed->resolved.file.statements)
            visit(*statement, *typed);
}

void PromptHighlighter::addErrors(std::span<Diagnostic const> diagnostics)
{
    for (auto const& diagnostic: diagnostics)
    {
        auto const isInToken = std::ranges::any_of(_tokens, [&](LineToken const& token) {
            return startOf(token.range) <= startOf(diagnostic.range)
                   && endOf(diagnostic.range) <= endOf(token.range);
        });
        if (diagnostic.severity == Severity::Error && isInToken
            && std::ranges::none_of(_known,
                                    [&](SourceRange const& known) { return known == diagnostic.range; }))
            add(diagnostic.range, HighlightKind::Error);
    }
}

std::vector<Highlight> PromptHighlighter::highlights() const
{
    auto marks = _marks;
    for (auto const& comment: commentsIn(_lines, _tokens))
        marks.push_back({ .start = _lines.offsetOf(startOf(comment)),
                          .end = _lines.offsetOf(endOf(comment)),
                          .kind = HighlightKind::Comment });
    // What contains others comes first, so that they are put on top of it.
    std::ranges::stable_sort(marks, {}, [](Mark const& mark) { return std::pair { mark.start, ~mark.end }; });
    auto markAt = std::vector<Mark const*>(_lines.source().size(), nullptr);
    for (auto const& mark: marks)
        std::ranges::fill(std::span { markAt }.subspan(mark.start, mark.end - mark.start), &mark);

    auto result = std::vector<Highlight> {};
    auto offset = std::size_t { 0 };
    for (auto const& piece: markAt | std::views::chunk_by(std::equal_to {}))
    {
        auto const from = _lines.positionAt(offset);
        offset += static_cast<std::size_t>(std::ranges::distance(piece));
        auto const to = _lines.positionAt(offset);
        if (auto const* const mark = piece.front())
            result.push_back({ .range = { .line = from.line,
                                          .column = from.column,
                                          .endLine = to.line,
                                          .endColumn = to.column },
                               .kind = mark->kind });
    }
    return result;
}

void PromptHighlighter::add(SourceRange const& range, HighlightKind kind)
{
    auto const size = _lines.source().size();
    auto const start = std::min(_lines.offsetOf(startOf(range)), size);
    auto const end = std::min(_lines.offsetOf(endOf(range)), size);
    if (start < end)
        _marks.push_back({ .start = start, .end = end, .kind = kind });
}

/// Adds a name at the start of something. Not if something else is written there, such as the `$HOME` that
/// the parser turns into a call of `env`.
void PromptHighlighter::addName(SourceRange const& range, std::string_view name, HighlightKind kind)
{
    if (name.empty() || !textOf(range).starts_with(name))
        return;
    auto const start = _lines.offsetOf(startOf(range));
    _marks.push_back({ .start = start, .end = start + name.size(), .kind = kind });
}

/// Adds the name at the end of something, behind a dot.
void PromptHighlighter::addField(SourceRange const& range, std::string_view name, HighlightKind kind)
{
    if (name.empty() || !textOf(range).ends_with(name))
        return;
    auto const end = _lines.offsetOf(endOf(range));
    _marks.push_back({ .start = end - name.size(), .end = end, .kind = kind });
}

std::string_view PromptHighlighter::textOf(SourceRange const& range) const
{
    auto const source = std::string_view { _lines.source() };
    auto const start = std::min(_lines.offsetOf(startOf(range)), source.size());
    auto const end = std::min(_lines.offsetOf(endOf(range)), source.size());
    return source.substr(start, std::max(start, end) - start);
}

template <typename Node>
void PromptHighlighter::visit(Node const& node, TypedFile const& typed)
{
    inspect(node, typed);
    syntax::forEachChild(node, [&](auto const& child) { visit(child, typed); });
    if constexpr (std::is_same_v<Node, syntax::Expr>)
        addPrograms(node);
}

/// Adds the names of the programs in a command. That comes behind the nodes in it, as a name can be a string.
void PromptHighlighter::addPrograms(syntax::Expr const& expr)
{
    if (auto const* const command = std::get_if<syntax::CommandExpr>(&expr.node))
        for (auto const& stage: command->stages)
            if (auto const* const program = std::get_if<syntax::ProgramStage>(&stage))
                add(program->program.range, HighlightKind::Command);
}

void PromptHighlighter::inspect(syntax::Expr const& expr, TypedFile const& typed)
{
    auto const text = textOf(expr.range);
    auto const isValue = std::holds_alternative<syntax::NumberLit>(expr.node)
                         || std::holds_alternative<syntax::StringLit>(expr.node)
                         || std::holds_alternative<syntax::BoolLit>(expr.node);
    if (isValue || typed.resolved.targets.contains(expr.id))
        _known.push_back(expr.range);
    auto const addFields = [&](std::vector<syntax::FieldInit> const& fields) {
        for (auto const& field: fields)
            addName(field.range, field.name, HighlightKind::Variable);
    };
    std::visit(
        [&]<typename Part>(Part const& part) {
            if constexpr (std::is_same_v<Part, syntax::Name> || std::is_same_v<Part, syntax::BuiltinName>)
            {
                addName(expr.range, part.name, kindOfName(expr.id, typed));
            }
            else if constexpr (std::is_same_v<Part, syntax::Field>)
            {
                addField(expr.range, part.name, kindOfName(expr.id, typed));
            }
            else if constexpr (std::is_same_v<Part, syntax::Record> || std::is_same_v<Part, syntax::Update>)
            {
                addFields(part.fields);
            }
            else if constexpr (std::is_same_v<Part, syntax::StringLit>
                               || std::is_same_v<Part, syntax::Interpolation>)
            {
                // A word of a command is a text as well.
                if (startsWithAny(text, StringStarts))
                    add(expr.range, HighlightKind::String);
            }
        },
        expr.node);
    // `$NAME`, `${NAME}` and `$?` in a string have no tokens. The parser makes something else of them.
    auto const isMade = std::holds_alternative<syntax::Paren>(expr.node)
                        || std::holds_alternative<syntax::BuiltinName>(expr.node);
    if (isMade && text.starts_with('$') && !text.starts_with("$("))
        add(expr.range, HighlightKind::Variable);
}

void PromptHighlighter::inspect(syntax::Stmt const& stmt, TypedFile const& /*typed*/)
{
    if (auto const* const let = std::get_if<syntax::Let>(&stmt.node))
    {
        // Also if the types are not known.
        for (auto const& binding: let->bindings)
            if (!binding.parameters.empty())
                add(binding.target->range, HighlightKind::Function);
        return;
    }
    auto const* const type = std::get_if<syntax::TypeDecl>(&stmt.node);
    if (type == nullptr)
        return;
    add(type->name.range, HighlightKind::Type);
    for (auto const& parameter: type->parameters)
        add(parameter.range, HighlightKind::Type);
    if (auto const* const cases = std::get_if<syntax::UnionDecl>(&type->definition))
        for (auto const& item: cases->cases)
            add(item.name.range, HighlightKind::Case);
}

void PromptHighlighter::inspect(syntax::Pattern const& pattern, TypedFile const& typed)
{
    if (auto const* const name = std::get_if<syntax::NamePattern>(&pattern.node))
    {
        // That of a function is there already, see above.
        if (auto const kind = kindOfName(pattern.id, typed); kind != HighlightKind::Variable)
            addName(pattern.range, name->name, kind);
    }
    else if (auto const* const item = std::get_if<syntax::ConstructorPattern>(&pattern.node))
    {
        addName(pattern.range, item->name, HighlightKind::Case);
    }
}

void PromptHighlighter::inspect(syntax::TypeExpr const& type, TypedFile const& /*typed*/)
{
    if (auto const* const name = std::get_if<syntax::NamedType>(&type.node))
        addName(type.range, name->name, HighlightKind::Type);
    else if (std::holds_alternative<syntax::TickType>(type.node))
        add(type.range, HighlightKind::Type);
}

} // namespace endo::frontend
