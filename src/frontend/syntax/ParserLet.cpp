// SPDX-License-Identifier: Apache-2.0
// Definitions with `let`, and clauses.
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <iterator>
#include <optional>
#include <span>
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

    /// A word that stands there at the prompt or in F#.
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
        RemovedModifier {
            .word = Word::Mutable, .message = "'mutable' is written 'mut'", .hint = "write 'let mut'" },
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
    std::string_view misplaced;           ///< What is wrong with it in any other place.
    std::string_view misplacedHint;       ///< What to do then.
};

/// What is wrong with a clause that stands in a certain place.
struct Parser::ClauseMistake
{
    ClausePlace place;        ///< The place.
    std::string_view message; ///< What is wrong, behind the word.
    std::string_view hint;    ///< What to do.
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
    let.bindings.push_back(parseBinding(opening, let));
    if (let.visibility == Visibility::Exported && !let.bindings.front().parameters.empty())
        failExportedFunction(let.bindings.front().target->range);
    while (atWord(Word::And))
    {
        take();
        let.bindings.push_back(parseBinding(opening, let));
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
        auto const failParameters = [&] {
            fail(accessor.range,
                 std::format("'{}' has one parameter", accessor.text),
                 kind == AccessorKind::Get ? "write: get () = value" : "write: set (v) = …");
        };
        if (isPartOfPattern())
            failParameters();
        auto function = parseBinding(accessor, Let {});
        auto const& parameters = function.parameters;
        if (parameters.size() != 1 || (kind == AccessorKind::Get && !isUnit(*parameters.front().pattern)))
            failParameters();
        // Behind an error there is no word, but who reads the tree counts on its name.
        if (std::holds_alternative<ErrorPattern>(function.target->node))
            function.target->node = NamePattern { std::string { accessor.text } };
        property.accessors.push_back({ .kind = kind, .function = std::move(function) });
    } while (atWord(Word::And));
    return make<Stmt>(spanFrom(opening.range), std::move(property));
}

/// Fails because an environment variable cannot be a function.
void Parser::failExportedFunction(SourceRange range)
{
    fail(range, "functions cannot be exported to the environment", "remove 'export'");
}

/// @return Whether the current token stands where the name of a definition without parameters does.
bool Parser::isDefinedHere()
{
    auto const next = _cursor.next().kind;
    return next == Token::Equal || next == Token::Colon;
}

/// @return Whether the current token, a name, is only the start of a pattern, as in `a, b = …`.
bool Parser::isPartOfPattern()
{
    auto const& next = _cursor.next();
    return std::ranges::contains(PatternOperators, next.kind) || next.word == Word::As;
}

/// Reads the words between `let` and the name.
void Parser::parseLetModifiers(Let& let)
{
    // `private` and `export` are names elsewhere, but here a pattern behind them would silently become the
    // parameter of a function.
    while (auto const* const modifier = findRow(LetModifiers, peek().word, &LetModifier::word))
    {
        if (isDefinedHere())
            failWordAsName();
        auto const isRepeatedKind = choose(let.kind, modifier->kind);
        auto const isRepeatedRecursion = choose(let.recursion, modifier->recursion);
        if (choose(let.visibility, modifier->visibility) || isRepeatedKind || isRepeatedRecursion)
            fail(peek().range,
                 std::format("{} cannot follow the words before it", describe(peek())),
                 "write one of 'mut', 'use' and 'manual', one of 'private' and 'export', and 'rec' once");
        take();
    }
    if (let.visibility == Visibility::Exported && let.recursion == Recursion::Recursive)
        failExportedFunction(peek().range);
    auto const* const removed = findRow(RemovedModifiers, peek().word, &RemovedModifier::word);
    // They can also be names, but a pattern behind them would silently become a parameter.
    auto const isInFront = [this] {
        auto const next = _cursor.next().kind;
        return next == Token::Identifier || std::ranges::contains(ParameterStarts, next);
    };
    if (removed != nullptr && (!peek().isName() || isInFront()))
        fail(peek().range, std::string { removed->message }, std::string { removed->hint });
}

/// Fails if a pattern stands behind a modifier that is about a single name.
/// @param let The modifiers.
/// @param target What is defined.
void Parser::checkSingleName(Let const& let, Pattern const& target)
{
    auto const isPattern = !std::holds_alternative<NamePattern>(target.node);
    auto const modifiers = std::array {
        std::pair { let.visibility == Visibility::Exported, "export" },
        std::pair { let.kind == LetKind::Mutable, "mut" },
        std::pair { let.recursion == Recursion::Recursive, "rec" },
    };
    auto const* const modifier = findRow(modifiers, true, &std::pair<bool, char const*>::first);
    if (isPattern && modifier != nullptr)
        fail(target.range,
             std::format("'{}' needs a name, not a pattern", modifier->second),
             "write one 'let' for each name");
}

/// `target parameters: type clauses = body`
/// @param opening The construct.
/// @param let The modifiers, and the definitions in front of an `and`.
Binding Parser::parseBinding(Opening const& opening, Let const& let)
{
    // `let x=1` is the habit of other shells.
    if (_dialect == Dialect::Prompt && !_failed)
        _cursor.splitEqual();
    if ((peek().word == Word::True || peek().word == Word::False) && isDefinedHere())
        failWordAsName();
    auto const start = peek().range;
    // Behind `let` also a capitalized name is defined, not matched.
    auto const isName = peek().isName() && !isBoundary(peek()) && !isPartOfPattern();
    auto const isInGroup = let.recursion == Recursion::Recursive || !let.bindings.empty();
    auto const listNames = _listNames;
    auto const ownNames = _ownNames.size();
    auto binding = Binding { .range = start,
                             .target = isName ? parseNamePattern() : parsePattern(),
                             .parameters = {},
                             .type = nullptr,
                             .clauses = {},
                             .body = nullptr };
    checkSingleName(let, *binding.target);
    // The value does not see its own name, so `let ls () = ls` means the built-in function.
    auto const ownListNames = isInGroup ? 0 : _listNames - listNames;
    _listNames -= ownListNames;
    auto definedNames = std::vector<std::string> { _ownNames.begin() + static_cast<std::ptrdiff_t>(ownNames),
                                                   _ownNames.end() };
    if (!isInGroup)
        _ownNames.resize(ownNames);
    {
        auto layout = _layout;
        layout.terminator = Terminator::Clause;
        layout.division = Division::Never;
        auto const scope = LayoutScope { *this, layout };
        if (std::holds_alternative<NamePattern>(binding.target->node))
            binding.parameters = parseParameters();
        failReservedAs();
        if (at(Token::Colon))
            binding.type = parseTypeAnnotation();
        binding.head = spanFrom(start);
        binding.clauses = parseClauses(ClauseOwner::Function);
    }
    auto const equal = peek().range;
    binding.equals = equal;
    expect(Token::Equal, "after the name in", opening);
    {
        // The scope of a line does not know parameters and the names of a group, so `b` in
        // `let f a b = a && b` would be a program.
        auto layout = _layout;
        if (!binding.parameters.empty() || isInGroup)
            layout.division = Division::Never;
        auto const scope = LayoutScope { *this, layout };
        checkCommandAsValue(opening, start);
        binding.body = parseBody("=", opening, BodyRole::Value);
    }
    checkCommandInLet(*binding.body);
    checkListFunction(binding);
    _listNames += ownListNames;
    // The parameters end here.
    _ownNames.resize(ownNames);
    if (let.visibility != Visibility::Exported)
        std::ranges::move(definedNames, std::back_inserter(_ownNames));
    auto const isClauseBehind = !canClauseFollow() && startsClause(peek())
                                && peek().layoutColumn > _layout.column
                                && findClauseRule(peek(), ClauseOwner::Function) != nullptr;
    if (isClauseBehind)
        failClause(ClausePlace::BehindValue);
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
    {
        if (!parameters.empty() && parameters.back().kind == ParameterKind::Variadic)
        {
            // Without the others, a call has all arguments, and no error of its own.
            fail(parameters.back().range,
                 "a parameter with '...' takes all arguments that are left, so it has to be the last one",
                 "move it behind the others");
            break;
        }
        parameters.push_back(parseParameter());
    }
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
        auto [pattern, type, passing] = parseParenPattern(Annotation::Allowed);
        return { .range = spanFrom(start),
                 .kind = kind,
                 .pattern = std::move(pattern),
                 .type = std::move(type),
                 .passing = passing };
    }
    auto pattern = parsePatternPrimary();
    return { .range = spanFrom(start), .kind = kind, .pattern = std::move(pattern), .type = nullptr };
}

/// @return How each clause is read, in the order in which they have to stand.
std::span<Parser::ClauseRule const> Parser::clauseRules() noexcept
{
    static constexpr auto Rules = std::array {
        ClauseRule { .word = Word::Uses,
                     .text = "uses",
                     .kind = std::nullopt,
                     .occurrence = Occurrence::Once,
                     .hint = "separate the effects by commas: uses fs.read, net",
                     .onlyOwner = ClauseOwner::Function,
                     .misplaced = "the 'uses' line of a script stands before its first statement, in the "
                                  "first column",
                     .misplacedHint = "in a function, it stands in front of the '='" },
        ClauseRule { .word = Word::Requires,
                     .text = "requires",
                     .kind = ClauseKind::Requires,
                     .occurrence = Occurrence::Repeated,
                     .hint = {},
                     .onlyOwner = ClauseOwner::Function,
                     .misplaced = "'requires' stands between the head of a function and its '='",
                     .misplacedHint = "inside of a function, write: assert condition" },
        ClauseRule { .word = Word::Ensures,
                     .text = "ensures",
                     .kind = ClauseKind::Ensures,
                     .occurrence = Occurrence::Repeated,
                     .hint = {},
                     .onlyOwner = ClauseOwner::Function,
                     .misplaced = "'ensures' stands between the head of a function and its '='",
                     .misplacedHint = "inside of a function, write: assert condition" },
        ClauseRule { .word = Word::Invariant,
                     .text = "invariant",
                     .kind = ClauseKind::Invariant,
                     .occurrence = Occurrence::Repeated,
                     .hint = {},
                     .onlyOwner = ClauseOwner::Loop,
                     .misplaced = "'invariant' stands at the start of the body of a loop",
                     .misplacedHint = "elsewhere, write: assert condition" },
        ClauseRule { .word = Word::Decreases,
                     .text = "decreases",
                     .kind = ClauseKind::Decreases,
                     .occurrence = Occurrence::Once,
                     .hint = "put the measures in a tuple: decreases (a, b)",
                     .onlyOwner = std::nullopt,
                     .misplaced = "'decreases' stands in front of the '=' of a function, or at the start of "
                                  "the body of a loop",
                     .misplacedHint = {} },
    };
    return Rules;
}

/// @return Whether a token is a word that can start a clause. It can also be a name.
bool Parser::isClauseWord(SyntaxToken const& token) noexcept
{
    return token.word != Word::None && std::ranges::contains(clauseRules(), token.word, &ClauseRule::word);
}

/// @return How the clause is read that a token starts, or null if it starts none.
/// @param token The token.
/// @param owner What the clause belongs to.
Parser::ClauseRule const* Parser::findClauseRule(SyntaxToken const& token, ClauseOwner owner) noexcept
{
    if (token.word == Word::None)
        return nullptr;
    auto const rules = clauseRules();
    auto const* const rule = findRow(rules, token.word, &ClauseRule::word);
    return rule != nullptr && rule->onlyOwner.value_or(owner) == owner ? rule : nullptr;
}

/// Fails because a clause starts at the current token, where none can stand.
/// @param place Where that is.
void Parser::failClause(ClausePlace place)
{
    static constexpr auto Mistakes = std::array {
        ClauseMistake { .place = ClausePlace::AtLoop,
                        .message = "comes first in the body of the loop",
                        .hint =
                            "write 'do' behind the condition, and the clause on a line of its own below" },
        ClauseMistake { .place = ClausePlace::OnSameLine,
                        .message = "needs a line of its own",
                        .hint = "each clause of a loop starts a line at the start of the body" },
        ClauseMistake { .place = ClausePlace::BesideOthers,
                        .message = "starts in the column of the clause above it",
                        .hint = "indent both alike" },
        ClauseMistake { .place = ClausePlace::BesideDefinition,
                        .message = "is not further right than its 'let'",
                        .hint = "indent it" },
        ClauseMistake { .place = ClausePlace::BehindValue,
                        .message = "stands before '='",
                        .hint = "move it between the head of the definition and its '='" },
        ClauseMistake { .place = ClausePlace::BehindCondition,
                        .message = "comes before 'where'",
                        .hint =
                            "write: a -> b uses net where condition; the effects of a definition stand on "
                            "a line of their own" },
        ClauseMistake { .place = ClausePlace::InCondition,
                        .message = "starts a line of its own",
                        .hint = "finish the condition in front of it first" },
    };

    auto const rules = clauseRules();
    auto const* const rule = findRow(rules, peek().word, &ClauseRule::word);
    if (rule == nullptr)
        return;
    if (auto const* const mistake = findRow(Mistakes, place, &ClauseMistake::place))
        fail(peek().range,
             std::format("'{}' {}", rule->text, mistake->message),
             std::string { mistake->hint });
    else if (rule->word == Word::Requires && behindWord().text == "proof")
        fail(peek().range,
             "'requires proof' stands before the first statement and behind 'uses', in the first column",
             "it counts for the whole file");
    else
        fail(peek().range, std::string { rule->misplaced }, std::string { rule->misplacedHint });
}

/// Fails if a clause starts at the current token, where something else has to follow.
/// @return Whether it did.
bool Parser::failMisplacedClause()
{
    if (!startsClause(peek()) || !isClauseWord(peek()))
        return false;
    failClause(ClausePlace::Elsewhere);
    return true;
}

/// @return Whether a clause starts at the current token, where a parameter could stand. On the line of the
///         parameters, a word such as `uses` can be the name of the last one.
bool Parser::startsClauseBehindParameters()
{
    if (_layout.terminator != Terminator::Clause || !isTerminator(peek()))
        return false;
    if (peek().isFirstOnLine)
        return peek().layoutColumn > _layout.column;
    return !std::ranges::contains(SignatureEnds, behindWord().kind);
}

/// @return Whether the body of a loop starts at the current token, and with a clause.
bool Parser::startsLoopClause()
{
    auto const& token = peek();
    return token.isFirstOnLine && startsClause(token) && token.layoutColumn > _layout.blockColumn
           && findClauseRule(token, ClauseOwner::Loop) != nullptr;
}

/// Reads clauses until something else follows.
/// @param owner What they belong to. In a loop, each starts a line, the first one in the column of the body.
Clauses Parser::parseClauses(ClauseOwner owner)
{
    auto clauses = Clauses {};
    // In a loop, a word that no operand follows is a name in the first statement.
    auto const isHere = [&] {
        auto const& token = peek();
        if (owner == ClauseOwner::Loop)
            return startsClause(token) && token.isFirstOnLine && token.layoutColumn >= _layout.column;
        return !token.isFirstOnLine || token.layoutColumn > _layout.column;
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
    if (rule != nullptr && startsClause(peek()))
    {
        auto const inLoop = peek().isFirstOnLine ? ClausePlace::BesideOthers : ClausePlace::OnSameLine;
        failClause(owner == ClauseOwner::Loop ? inLoop : ClausePlace::BesideDefinition);
    }
    return clauses;
}

} // namespace endo::frontend::syntax
