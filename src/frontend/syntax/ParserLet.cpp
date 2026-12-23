// SPDX-License-Identifier: Apache-2.0
// Definitions with `let`, and clauses.
#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// A word that can stand between `let` and the name. It chooses one of the following.
    struct LetModifier
    {
        Word word;                                           ///< The word.
        std::optional<LetKind> kind = std::nullopt;          ///< The kind.
        std::optional<Recursion> recursion = std::nullopt;   ///< The recursion.
        std::optional<Visibility> visibility = std::nullopt; ///< The visibility.
    };

    constexpr auto LetModifiers = std::array {
        LetModifier { .word = Word::Mut, .kind = LetKind::Mutable },
        LetModifier { .word = Word::Use, .kind = LetKind::Use },
        LetModifier { .word = Word::Manual, .kind = LetKind::Manual },
        LetModifier { .word = Word::Rec, .recursion = Recursion::Recursive },
        LetModifier { .word = Word::Private, .visibility = Visibility::Private },
        LetModifier { .word = Word::Export, .visibility = Visibility::Exported },
    };

    /// A word that could stand there at the prompt.
    struct RemovedModifier
    {
        Word word;                ///< The word.
        std::string_view message; ///< What is wrong.
        std::string_view hint;    ///< What to write instead.
    };

    constexpr auto RemovedModifiers = std::array {
        RemovedModifier { .word = Word::Global,
                          .message = "'let global' is not available in files",
                          .hint =
                              "use 'let export' for an environment variable, and a module to share code" },
        RemovedModifier { .word = Word::Passthrough,
                          .message = "'let passthrough' is no longer needed",
                          .hint = "remove 'passthrough'; a command in the last line of a function prints" },
    };

    /// Chooses a property of a definition.
    /// @param chosen The property.
    /// @param choice What a modifier chooses; nothing if it is about something else.
    /// @return Whether it had been chosen before.
    template <typename Property>
    [[nodiscard]] bool choose(Property& chosen, std::optional<Property> choice)
    {
        auto const isRepeated = choice && chosen != Property {};
        chosen = choice.value_or(chosen);
        return isRepeated;
    }

    /// @return Whether a pattern is `()`.
    [[nodiscard]] bool isUnit(Pattern const& pattern) noexcept
    {
        auto const* const literal = std::get_if<LiteralPattern>(&pattern.node);
        return literal != nullptr && std::holds_alternative<UnitLit>(literal->literal->node);
    }

    /// The tokens behind a name that make it the start of a longer pattern.
    constexpr auto PatternOperators = std::array { Token::Comma, Token::ColonColon, Token::Pipe };

    /// The tokens besides names that a parameter starts with.
    constexpr auto ParameterStarts =
        std::array { Token::RndOpen, Token::Ellipsis, Token::BraceOpen, Token::BracketOpen };

    /// The tokens behind the last parameter of a function without clauses.
    constexpr auto SignatureEnds = std::array { Token::Equal, Token::Colon, Token::EndOfInput };

    /// How often a clause can stand in one place.
    enum class Occurrence : uint8_t
    {
        Once,
        Repeated,
    };
} // namespace

/// How a clause is read. The rules are in the order in which clauses have to stand.
struct Parser::ClauseRule
{
    Word word;                            ///< The word that starts it.
    std::string_view text;                ///< The same as it is written.
    std::optional<ClauseKind> kind;       ///< Which clause it is; none for `uses`.
    Occurrence occurrence;                ///< How often it can stand.
    std::string_view hint;                ///< What to do instead of repeating it.
    std::optional<ClauseOwner> onlyOwner; ///< The only thing it can belong to, if there is one.
};

/// `let …`, with `in` an expression.
Parser::Item Parser::parseLetItem()
{
    auto const nesting = Nesting { *this };
    auto const opening = Opening { .text = "let", .range = peek().range };
    auto definition = parseLet();
    if (!atWord(Word::In) || !std::holds_alternative<Let>(definition->node))
        return itemOf(std::move(definition));
    take();
    auto body = parseBody("in", opening, BodyRole::Scope);
    return itemOf(make<Expr>(spanFrom(opening.range),
                             LetIn { .definition = std::move(definition), .body = std::move(body) }));
}

StmtPtr Parser::parseLet()
{
    auto const opening = Opening { .text = "let", .range = peek().range };
    take();

    auto let = Let {
        .visibility = Visibility::Plain, .kind = LetKind::Plain, .recursion = Recursion::None, .bindings = {}
    };
    parseLetModifiers(let);
    if (peek().isName() && _cursor.next().word == Word::With)
        return parseProperty(opening, let);
    let.bindings.push_back(parseBinding(opening));
    if (let.visibility == Visibility::Exported && !let.bindings.front().parameters.empty())
        failExportedFunction(let.bindings.front().target->range);
    while (atWord(Word::And))
    {
        take();
        let.bindings.push_back(parseBinding(opening));
    }
    return make<Stmt>(spanFrom(opening.range), std::move(let));
}

/// Reads `name with get () = … and set (v) = …`.
/// @param opening The `let`.
/// @param modifiers The words behind it.
StmtPtr Parser::parseProperty(Opening const& opening, Let const& modifiers)
{
    // One level more than for other definitions: a property in another one is two levels below it.
    auto const nesting = Nesting { *this };
    if (modifiers.kind != LetKind::Plain || modifiers.recursion != Recursion::None)
        fail(peek().range, "a property cannot be 'mut', 'use', 'manual' or 'rec'");
    auto property = PropertyDecl { .visibility = modifiers.visibility,
                                   .name = parseIdentifier("a name"),
                                   .accessors = {} };
    do
    {
        take(); // the `with` or `and`
        auto const accessor = Opening { .text = atWord(Word::Set) ? "set" : "get", .range = peek().range };
        auto const kind = atWord(Word::Set) ? AccessorKind::Set : AccessorKind::Get;
        if (!atWord(Word::Get) && !atWord(Word::Set))
            failExpected("'get' or 'set'", "in the property of", opening);
        if (std::ranges::contains(property.accessors, kind, &Accessor::kind))
            fail(accessor.range, std::format("the property already has a '{}'", accessor.text));
        auto function = parseBinding(accessor);
        auto const& parameters = function.parameters;
        if (parameters.size() != 1 || (kind == AccessorKind::Get && !isUnit(*parameters.front().pattern)))
            fail(accessor.range,
                 std::format("'{}' has one parameter", accessor.text),
                 kind == AccessorKind::Get ? "write: get () = value" : "write: set (v) = …");
        property.accessors.push_back({ .kind = kind, .function = std::move(function) });
    } while (atWord(Word::And));
    return make<Stmt>(spanFrom(opening.range), std::move(property));
}

/// Fails because an environment variable cannot be a function.
void Parser::failExportedFunction(SourceRange range)
{
    fail(range, "functions cannot be exported to the environment", "remove 'export'");
}

/// Reads the words between `let` and the name.
void Parser::parseLetModifiers(Let& let)
{
    auto const findModifier = [this] {
        // `private` and `export` can also be names.
        auto const isModifier = !peek().isName() || _cursor.next().kind == Token::Identifier;
        return isModifier ? findRow(LetModifiers, peek().word, &LetModifier::word) : nullptr;
    };
    auto const* modifier = findModifier();
    while (modifier != nullptr)
    {
        auto const isRepeatedKind = choose(let.kind, modifier->kind);
        auto const isRepeatedRecursion = choose(let.recursion, modifier->recursion);
        if (choose(let.visibility, modifier->visibility) || isRepeatedKind || isRepeatedRecursion)
            fail(peek().range,
                 std::format("{} cannot follow the words before it", describe(peek())),
                 "write one of 'mut', 'use' and 'manual', one of 'private' and 'export', and 'rec' once");
        take();
        modifier = findModifier();
    }
    if (let.visibility == Visibility::Exported && let.recursion == Recursion::Recursive)
        failExportedFunction(peek().range);
    auto const* const removed = findRow(RemovedModifiers, peek().word, &RemovedModifier::word);
    if (removed != nullptr && (!peek().isName() || _cursor.next().kind == Token::Identifier))
        fail(peek().range, std::string { removed->message }, std::string { removed->hint });
}

/// `target parameters: type clauses = body`
Binding Parser::parseBinding(Opening const& opening)
{
    auto const start = peek().range;
    // Behind `let` also a capitalized name is defined, not matched.
    auto const isName = peek().isName() && !isBoundary(peek())
                        && !std::ranges::contains(PatternOperators, _cursor.next().kind)
                        && _cursor.next().word != Word::As;
    auto binding = Binding { .range = start,
                             .target = isName ? parseNamePattern() : parsePattern(),
                             .parameters = {},
                             .type = nullptr,
                             .clauses = {},
                             .body = nullptr };
    {
        auto layout = _layout;
        layout.terminator = Terminator::Clause;
        auto const scope = LayoutScope { *this, layout };
        if (std::holds_alternative<NamePattern>(binding.target->node))
            binding.parameters = parseParameters();
        if (at(Token::Colon))
            binding.type = parseTypeAnnotation();
        binding.clauses = parseClauses(ClauseOwner::Function);
    }
    auto const equal = peek().range;
    expect(Token::Equal, "after the name in", opening);
    binding.body = parseBody("=", opening, BodyRole::Value);
    if (at(Token::Equal) && !binding.clauses.conditions.empty())
        fail(equal, "this '=' ends the clauses, but there is another one below", "'==' compares two values");
    binding.range = spanFrom(start);
    return binding;
}

/// Reads parameters until something else follows.
std::vector<Parameter> Parser::parseParameters()
{
    auto parameters = std::vector<Parameter> {};
    while ((peek().isName() || std::ranges::contains(ParameterStarts, peek().kind)) && !isBoundary(peek())
           && !startsClauseBehindParameters())
        parameters.push_back(parseParameter());
    return parameters;
}

/// `x`, `_`, `()`, `(x: type)`, `(a, b)` or `...xs`
Parameter Parser::parseParameter()
{
    auto const start = peek().range;
    auto const kind = at(Token::Ellipsis) ? ParameterKind::Variadic : ParameterKind::Single;
    if (kind == ParameterKind::Variadic)
        take();
    if (at(Token::RndOpen))
    {
        auto [pattern, type] = parseParenPattern(Annotation::Allowed);
        return {
            .range = spanFrom(start), .kind = kind, .pattern = std::move(pattern), .type = std::move(type)
        };
    }
    auto pattern = parsePatternPrimary();
    return { .range = spanFrom(start), .kind = kind, .pattern = std::move(pattern), .type = nullptr };
}

/// @return How the clause is read that a token starts, or null if it starts none.
/// @param token The token.
/// @param owner What the clause belongs to.
Parser::ClauseRule const* Parser::findClauseRule(SyntaxToken const& token, ClauseOwner owner) noexcept
{
    static constexpr auto Rules = std::array {
        ClauseRule { .word = Word::Uses,
                     .text = "uses",
                     .kind = std::nullopt,
                     .occurrence = Occurrence::Once,
                     .hint = "separate the effects by commas: uses fs.read, net",
                     .onlyOwner = ClauseOwner::Function },
        ClauseRule { .word = Word::Requires,
                     .text = "requires",
                     .kind = ClauseKind::Requires,
                     .occurrence = Occurrence::Repeated,
                     .hint = {},
                     .onlyOwner = ClauseOwner::Function },
        ClauseRule { .word = Word::Ensures,
                     .text = "ensures",
                     .kind = ClauseKind::Ensures,
                     .occurrence = Occurrence::Repeated,
                     .hint = {},
                     .onlyOwner = ClauseOwner::Function },
        ClauseRule { .word = Word::Invariant,
                     .text = "invariant",
                     .kind = ClauseKind::Invariant,
                     .occurrence = Occurrence::Repeated,
                     .hint = {},
                     .onlyOwner = ClauseOwner::Loop },
        ClauseRule { .word = Word::Decreases,
                     .text = "decreases",
                     .kind = ClauseKind::Decreases,
                     .occurrence = Occurrence::Once,
                     .hint = "put the measures in a tuple: decreases (a, b)",
                     .onlyOwner = std::nullopt },
    };

    if (token.word == Word::None)
        return nullptr;
    auto const* const rule = findRow(Rules, token.word, &ClauseRule::word);
    return rule != nullptr && rule->onlyOwner.value_or(owner) == owner ? rule : nullptr;
}

/// @return Whether a clause starts at the current token, where a parameter could stand. On the line of the
///         parameters, a word such as `uses` can be the name of the last one.
bool Parser::startsClauseBehindParameters()
{
    if (_layout.terminator != Terminator::Clause || !isTerminator(peek()))
        return false;
    if (peek().isFirstOnLine)
        return peek().layoutColumn > _layout.column;
    auto const ticks = TickScope { *this, TickMeaning::TypeName };
    return !std::ranges::contains(SignatureEnds, _cursor.next().kind);
}

/// @return Whether the body of a loop starts at the current token, and with a clause. Then an operand
///         follows the word on the same line.
bool Parser::startsLoopClause()
{
    auto const& token = peek();
    if (!token.isFirstOnLine || token.layoutColumn <= _layout.blockColumn
        || findClauseRule(token, ClauseOwner::Loop) == nullptr)
        return false;
    auto const ticks = TickScope { *this, TickMeaning::TypeName };
    return startsOperand(_cursor.next());
}

/// Reads clauses until something else follows.
/// @param owner What they belong to. In a loop, each starts a line in the column of the body.
Clauses Parser::parseClauses(ClauseOwner owner)
{
    auto clauses = Clauses {};
    auto const isHere = [&] {
        return !peek().isFirstOnLine
               || (owner == ClauseOwner::Loop ? peek().layoutColumn == _layout.column
                                              : peek().layoutColumn > _layout.column);
    };
    auto const* last = static_cast<ClauseRule const*>(nullptr);
    auto const* rule = findClauseRule(peek(), owner);
    while (rule != nullptr && isHere())
    {
        if (last != nullptr && rule < last)
            fail(peek().range, std::format("'{}' must come before '{}'", rule->text, last->text));
        if (last == rule && rule->occurrence == Occurrence::Once)
            fail(peek().range,
                 std::format("'{}' can only stand here once", rule->text),
                 std::string { rule->hint });
        auto const ticks = TickScope { *this, TickMeaning::TypeName };
        auto const start = peek().range;
        _layout.anchor = peek().serial;
        if (rule->kind)
        {
            take();
            auto condition = parseCondition();
            clauses.conditions.push_back(
                { .range = spanFrom(start), .kind = *rule->kind, .condition = std::move(condition) });
        }
        else
        {
            clauses.uses = parseEffects();
        }
        last = rule;
        rule = findClauseRule(peek(), owner);
    }
    return clauses;
}

} // namespace endo::frontend::syntax
