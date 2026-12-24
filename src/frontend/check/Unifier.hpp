// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include <frontend/check/Scheme.hpp>
#include <typedtree/Types.hpp>

/// @file Unifier.hpp
/// Types while they are inferred: they can have parts that are not known yet.

namespace endo::frontend
{

// {{{ Terms

/// Identifies a type within its Unifier. Equal types can have different ids.
enum class TermId : uint32_t
{
};

/// The kinds of types.
enum class TermKind : uint8_t
{
    Variable,  ///< A type that is not known yet, or one that a generic function leaves open.
    Rigid,     ///< A type variable that the program names, such as `'a`. It is equal to itself only.
    Any,       ///< The type of what has an error. It is equal to every type, so it causes no further errors.
    Primitive, ///< A type without parts.
    Function,  ///< Its parts are the parameter and the result.
    List,
    Option,
    Result, ///< Its parts are the types of `Ok` and `Error`.
    Tuple,
    Ref,
    Lazy,
    Seq,
    Named, ///< A type of the catalogue or of a program; its parts are the type arguments.
};

/// A type of the language that is written as a name with arguments.
struct TypeConstructorInfo
{
    TermKind kind {};      ///< The type.
    std::string_view name; ///< Its name.
    std::size_t arity {};  ///< The number of its arguments.
};

/// All of them.
inline constexpr auto TypeConstructorInfos = std::to_array<TypeConstructorInfo>({
    { .kind = TermKind::List, .name = "list", .arity = 1 },
    { .kind = TermKind::Option, .name = "option", .arity = 1 },
    { .kind = TermKind::Result, .name = "result", .arity = 2 },
    { .kind = TermKind::Ref, .name = "ref", .arity = 1 },
    { .kind = TermKind::Lazy, .name = "lazy", .arity = 1 },
    { .kind = TermKind::Seq, .name = "seq", .arity = 1 },
});

// }}}
// {{{ Limits

/// Several values of an enum whose values are numbered from 0.
template <typename Enum>
class EnumSet
{
  public:
    constexpr EnumSet() = default;

    /// @param values What is in the set.
    constexpr EnumSet(std::initializer_list<Enum> values)
    {
        for (auto const value: values)
            _bits |= bitOf(value);
    }

    /// @return Whether a value is in the set.
    [[nodiscard]] constexpr bool contains(Enum value) const noexcept { return (_bits & bitOf(value)) != 0; }

    /// @return Whether nothing is in the set.
    [[nodiscard]] constexpr bool empty() const noexcept { return _bits == 0; }

    /// @return What is in at least one of two sets.
    [[nodiscard]] constexpr EnumSet operator|(EnumSet other) const noexcept
    {
        return EnumSet { _bits | other._bits };
    }

    constexpr bool operator==(EnumSet const&) const = default;

  private:
    constexpr explicit EnumSet(uint32_t bits): _bits { bits } {}

    [[nodiscard]] static constexpr uint32_t bitOf(Enum value) noexcept
    {
        return uint32_t { 1 } << static_cast<uint32_t>(std::to_underlying(value));
    }

    uint32_t _bits = 0;
};

/// The limits of a variable; of TypeLimit only Comparable, Ordered and FunctionFree.
using LimitSet = EnumSet<TypeLimit>;

/// Which number types a variable can be: bits of typedtree::NumberClass. 0 if it can be any type.
using NumberMask = uint8_t;

/// The number types of a fixed size without a fraction.
inline constexpr auto FixedIntegers =
    static_cast<NumberMask>(std::to_underlying(typedtree::NumberClass::Signed)
                            | std::to_underlying(typedtree::NumberClass::Unsigned));
/// All number types without a fraction.
inline constexpr auto WholeNumbers =
    static_cast<NumberMask>(FixedIntegers | std::to_underlying(typedtree::NumberClass::BigInt));
/// The number types with a fraction.
inline constexpr auto Fractions = static_cast<NumberMask>(std::to_underlying(typedtree::NumberClass::Float));
/// All number types.
inline constexpr auto AllNumbers = static_cast<NumberMask>(WholeNumbers | Fractions);

/// Tells whether a declared type meets Comparable or FunctionFree, apart from its type arguments. Ordered is
/// only asked for in the same way: whether the values themselves can be compared with `<`.
using NamedTypeRule = std::function<bool(TypeName const&, TypeLimit)>;

/// Writes the name of a type for a message.
using TypeNaming = std::function<std::string(TypeName const&)>;

// }}}

/// The state of a Variable or Rigid.
struct VariableState
{
    std::optional<TermId> bound; ///< The type that it turned out to be.
    uint32_t level {};           ///< How deep in the program it belongs, see Unifier::generalise().
    NumberMask numbers {};       ///< Which number types it can be.
    LimitSet limits;             ///< What its type must allow.
    uint32_t rank {};            ///< The most steps from a variable that is equal to it.
    std::string name;            ///< The name of a Rigid, without the tick.
};

/// Why two types cannot be equal.
struct UnifyError
{
    /// The reasons.
    enum class Kind : uint8_t
    {
        Mismatch, ///< They are different.
        Infinite, ///< A type would contain itself.
        Limit,    ///< A type does not meet a limit.
        NoNumber, ///< A number is needed, but the program says that it can be any type.
    };

    Kind kind {};       ///< The reason.
    TypeLimit limit {}; ///< For Limit: the one that is not met.
    TermId culprit {};  ///< For Limit and NoNumber: the type that is wrong.
};

/// A type with variables that stand for a type of their own at each use.
struct InferredScheme
{
    TermId type {};                ///< The type.
    std::vector<TermId> variables; ///< What is replaced, in the order of the first use in the type.
};

/// How large a type is, counting each part as often as it would be written.
struct TermSize
{
    uint32_t parts = 1; ///< The number of parts, itself included. It stops at the largest number.
    uint32_t depth = 1; ///< The number of levels.
};

/// Owns types and finds out what their unknown parts are.
///
/// A type is a graph, and a part can occur in it many times. All functions take time in proportion to the
/// size of the graph and need no recursion.
class Unifier
{
  public:
    /// The level of a variable that a generic function leaves open.
    static constexpr auto GenericLevel = std::numeric_limits<uint32_t>::max();

    /// @param rule What is known about declared types.
    /// @param naming Writes the names of types in messages.
    explicit Unifier(
        NamedTypeRule rule, TypeNaming naming = [](TypeName const& name) { return toString(name); });

    /// @return The name of a type as messages show it.
    [[nodiscard]] std::string textOf(TypeName const& name) const { return _naming(name); }

    // {{{ Making types

    /// @return A new variable.
    /// @param numbers Which number types it can be; 0 for any type.
    /// @param limits What its type must allow.
    [[nodiscard]] TermId variable(uint32_t level, NumberMask numbers = 0, LimitSet limits = {});

    /// @param name Its name without the tick.
    /// @return A new type variable that the program names.
    [[nodiscard]] TermId rigid(uint32_t level, std::string name);

    /// @return The type that is equal to every type.
    [[nodiscard]] TermId any() const noexcept { return _any; }

    [[nodiscard]] TermId primitive(typedtree::Primitive primitive) const;

    /// @param kind Not Variable, Rigid, Any, Primitive or Named.
    [[nodiscard]] TermId make(TermKind kind, std::vector<TermId> parts);

    /// @return A function of one parameter.
    [[nodiscard]] TermId function(TermId parameter, TermId result);

    /// @return A declared type.
    [[nodiscard]] TermId named(TypeName const& name, std::vector<TermId> arguments);

    /// @return A copy of a type from another table.
    [[nodiscard]] InferredScheme import(Scheme const& scheme);

    // }}}
    // {{{ Looking at types

    /// @return What a type is known to be: it is no Variable that is bound.
    [[nodiscard]] TermId resolve(TermId id) const;

    /// @return The kind of a type, after resolve().
    [[nodiscard]] TermKind kind(TermId id) const { return _terms[index(resolve(id))].kind; }

    /// @return The parts of a type, after resolve(). Valid until a type is made.
    [[nodiscard]] std::span<TermId const> parts(TermId id) const { return _terms[index(resolve(id))].parts; }

    /// @return One part of a type, after resolve().
    [[nodiscard]] TermId part(TermId id, std::size_t number) const { return parts(id)[number]; }

    /// @param id A Primitive.
    [[nodiscard]] typedtree::Primitive primitiveOf(TermId id) const;

    /// @return Whether a type is known to be this primitive one.
    [[nodiscard]] bool is(TermId id, typedtree::Primitive primitive) const;

    /// @return Whether a type is a number type, or a variable that can only become one.
    [[nodiscard]] bool isNumber(TermId id) const;

    /// @param id A Named.
    [[nodiscard]] TypeName const& nameOf(TermId id) const;

    /// @param id A Variable or Rigid.
    [[nodiscard]] VariableState const& state(TermId id) const;

    /// @return Whether the program names a type variable so, without the tick.
    [[nodiscard]] bool hasRigid(std::string_view name) const { return _rigidNames.contains(name); }

    /// @return Whether a type is a Variable or Rigid that is left open by a generic function.
    [[nodiscard]] bool isGeneric(TermId id) const;

    /// @param limit Comparable, Ordered or FunctionFree.
    /// @return Whether a type meets a limit, apart from its parts. One that is not known does.
    [[nodiscard]] bool meetsItself(TermId id, TypeLimit limit) const;

    /// @return All different types in a type, itself included. Each one stands behind its parts, and
    /// otherwise
    ///         they are in the order in which they are written.
    [[nodiscard]] std::vector<TermId> partsFirst(TermId id);

    /// @return How large a type is.
    [[nodiscard]] TermSize sizeOf(TermId id);

    /// @return Whether a type is so large that no program needs it. Without a bound, a few lines are enough
    /// for
    ///         one that fills the memory: each use of `let twice x = (x, x)` doubles it.
    [[nodiscard]] bool isTooLarge(TermId id);

    // }}}
    // {{{ Changing what is known

    /// Makes two types equal. If that is not possible, nothing changes.
    [[nodiscard]] std::expected<void, UnifyError> unify(TermId left, TermId right);

    /// Adds a limit to a type. If the type does not meet it, nothing changes.
    [[nodiscard]] std::expected<void, UnifyError> limit(TermId id, TypeLimit limit);

    /// Makes all unknown parts of a type Any, after an error.
    void giveUp(TermId id);

    /// Moves all unknown parts of a type out to a level.
    void moveOut(TermId id, uint32_t level);

    /// Turns the unknown parts of a type that are deeper than a level into generic ones.
    /// @param level The level around the definition.
    /// @return The type with those of its variables that are generic, also from an earlier call.
    [[nodiscard]] InferredScheme generalise(TermId id, uint32_t level);

    /// Makes a copy of a type for one use.
    /// @param level The level of the new variables.
    /// @return The type, and what each variable was replaced with.
    [[nodiscard]] InferredScheme instantiate(InferredScheme const& scheme, uint32_t level);

    /// Makes a copy of a type for given types.
    /// @param arguments What each of its variables is replaced with. Their limits are not looked at.
    /// @return The type.
    [[nodiscard]] TermId apply(InferredScheme const& scheme, std::span<TermId const> arguments);

    /// Gives each number type a value that is still open and deeper than a level: `i64`, or `f64` if only
    /// that is possible. At level 0 there is no definition around that could tell more, so all of them get
    /// it.
    /// @param first How many such variables there were before, see numberCount().
    void settleNumbers(std::size_t first, uint32_t level);

    /// @return The number of variables for number types that are maybe open.
    [[nodiscard]] std::size_t numberCount() const noexcept { return _numbers.size(); }

    // }}}

  private:
    /// A type.
    struct Term
    {
        TermKind kind {};                  ///< What it is.
        typedtree::Primitive primitive {}; ///< For Primitive.
        bool isClosed = false;             ///< Whether it has no variable and no Any in it.
        uint32_t detail = 0;               ///< The index in _variables or _names.
        std::vector<TermId> parts;         ///< Its parts.
        TermSize size;                     ///< Its size, if it is closed.
    };

    using Result = std::expected<void, UnifyError>;

    [[nodiscard]] static std::size_t index(TermId id) noexcept { return std::to_underlying(id); }

    [[nodiscard]] TermId add(Term term);

    [[nodiscard]] VariableState& stateOf(TermId id) { return _variables[_terms[index(id)].detail]; }

    /// Remembers the state of a variable, so that rollBack() can restore it.
    [[nodiscard]] VariableState& change(TermId id);
    void rollBack();
    /// Calls a function for each different type in a type that is not closed. It returns why to stop.
    template <typename Visit>
    [[nodiscard]] Result visitOpen(TermId id, Visit const& visit);
    [[nodiscard]] Result unifyAll(TermId left, TermId right);
    [[nodiscard]] Result unifyParts(TermId left, TermId right);
    [[nodiscard]] Result bind(TermId variable, TermId type);
    [[nodiscard]] Result join(TermId variable, TermId other);
    [[nodiscard]] Result require(TermId id, LimitSet limits);
    /// Makes equal parts of a type the same, so that each use copies them once.
    [[nodiscard]] TermId shareParts(TermId id);
    [[nodiscard]] bool meets(Term const& term, TypeLimit limit) const;
    /// What to do with a type without unknown parts.
    enum class ClosedTypes : uint8_t
    {
        Whole, ///< Do not look into it.
        Enter, ///< Look into it as into any other.
    };
    [[nodiscard]] std::vector<TermId> partsFirst(TermId id, ClosedTypes closed);
    [[nodiscard]] TermSize sizeFrom(Term const& term, std::map<TermId, TermSize> const& sizes) const;
    /// @return Whether this is the first visit since startVisit().
    [[nodiscard]] bool visit(TermId id);
    void startVisit();

    NamedTypeRule _rule;
    TypeNaming _naming;
    std::vector<Term> _terms;
    std::vector<VariableState> _variables;
    std::vector<TypeName> _names;
    std::map<TypeName, uint32_t> _nameIndices;
    std::vector<TermId> _primitives;
    std::set<std::string, std::less<>> _rigidNames;
    TermId _any {};
    std::vector<TermId> _numbers;
    std::vector<std::pair<TermId, VariableState>> _changes;
    std::vector<uint32_t> _visits; ///< For each type the visit in which it was last seen.
    uint32_t _visit = 0;
    std::vector<std::pair<TermId, TermId>> _pairs; ///< What is still to be made equal.
    std::unordered_set<uint64_t> _donePairs;
};

/// Writes types for a message. Unknown types get names that are the same in one message.
class TermWriter
{
  public:
    /// @param unifier Has the types.
    explicit TermWriter(Unifier const& unifier): _unifier { unifier } {}

    /// @return A type as it is written in Endo. A part of it is left out if it is very long.
    [[nodiscard]] std::string operator()(TermId id);

    /// Writes two types into a text, the first one first. As two arguments of one call, compilers would
    /// write them in different orders, and with them the names of unknown types.
    /// @param text Has a `{}` for each type.
    [[nodiscard]] std::string format(std::format_string<std::string const&, std::string const&> text,
                                     TermId first,
                                     TermId second);

  private:
    [[nodiscard]] std::string write(TermId id, uint32_t depth);
    [[nodiscard]] std::string writeAll(std::span<TermId const> ids, uint32_t depth);
    [[nodiscard]] std::string nameOf(TermId variable);

    Unifier const& _unifier;
    std::map<TermId, std::string> _named;
    std::size_t _nextLetter = 0;
    uint32_t _budget = 0;
};

} // namespace endo::frontend
