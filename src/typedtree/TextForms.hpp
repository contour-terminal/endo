// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <typedtree/Tree.hpp>

/// @file TextForms.hpp
/// The tables that say how the text form writes each kind of thing. The writer and the reader both go by
/// them, so that they cannot disagree. Not part of the interface of the library.
///
/// The parts of a form are listed in the order in which they are written. How a part looks follows from its
/// type: see the overloads of `write` in TextWriter.cpp and of `read` in TextReader.cpp.

namespace endo::typedtree::text
{

/// The versions of docs/internals/typed-tree.md that the text form follows. A session has the
/// later one, every other tree the earlier one.
constexpr auto Version = uint32_t { 3 };
constexpr auto SessionVersion = uint32_t { 4 };

// {{{ words

/// The words for the values of an enum, in the order of its enumerators.
template <typename Enum>
constexpr auto WordsOf = std::array<std::string_view, 0> {};

template <>
inline constexpr auto WordsOf<FileKind> = std::to_array<std::string_view>({ "script", "module", "session" });
static_assert(WordsOf<FileKind>.size() == std::to_underlying(FileKind::Session) + 1);

template <>
inline constexpr auto WordsOf<Constraint> =
    std::to_array<std::string_view>({ "comparable", "ordered", "functionFree" });
static_assert(WordsOf<Constraint>.size() == std::to_underlying(Constraint::FunctionFree) + 1);

template <>
inline constexpr auto WordsOf<ClauseKind> = std::to_array<std::string_view>(
    { "requires", "ensures", "where", "decreases", "invariant", "assert", "assume" });
static_assert(WordsOf<ClauseKind>.size() == std::to_underlying(ClauseKind::Assume) + 1);

template <>
inline constexpr auto WordsOf<ArithOp> =
    std::to_array<std::string_view>({ "add", "sub", "mul", "div", "mod", "pow" });
static_assert(WordsOf<ArithOp>.size() == std::to_underlying(ArithOp::Pow) + 1);

template <>
inline constexpr auto WordsOf<CompareOp> =
    std::to_array<std::string_view>({ "eq", "ne", "lt", "le", "gt", "ge" });
static_assert(WordsOf<CompareOp>.size() == std::to_underlying(CompareOp::Ge) + 1);

template <>
inline constexpr auto WordsOf<CommandMode> = std::to_array<std::string_view>({ "print", "capture" });
static_assert(WordsOf<CommandMode>.size() == std::to_underlying(CommandMode::Capture) + 1);

template <>
inline constexpr auto WordsOf<RedirectKind> = std::to_array<std::string_view>(
    { "input", "output", "appendOutput", "errors", "appendErrors", "errorsToOutput", "outputToErrors" });
static_assert(WordsOf<RedirectKind>.size() == std::to_underlying(RedirectKind::OutputToErrors) + 1);

/// The number of values of an enum that has words.
template <typename Enum>
constexpr auto CountOf = WordsOf<Enum>.size();

template <>
inline constexpr auto CountOf<MarkKind> = std::size_t { std::to_underlying(MarkKind::Known) } + 1;

template <>
inline constexpr auto CountOf<Primitive> = std::size_t { std::to_underlying(Primitive::Unit) } + 1;

/// An enum whose values the text form writes as words.
template <typename Enum>
concept WordEnum = std::is_enum_v<Enum> && CountOf<Enum> != 0;

/// @param value A value of an enum.
/// @return Its word.
template <WordEnum Enum>
[[nodiscard]] std::string_view wordOf(Enum value) noexcept
{
    if constexpr (std::is_same_v<Enum, MarkKind>)
        return toString(value);
    else if constexpr (std::is_same_v<Enum, Primitive>)
        return primitiveInfo(value).name;
    else
        return WordsOf<Enum>[std::to_underlying(value)];
}

/// @param word A word.
/// @return The value of the enum that has this word, or empty.
template <WordEnum Enum>
[[nodiscard]] std::optional<Enum> enumOf(std::string_view word) noexcept
{
    for (auto const index: std::views::iota(std::size_t { 0 }, CountOf<Enum>))
        if (auto const value = static_cast<Enum>(index); wordOf(value) == word)
            return value;
    return std::nullopt;
}

/// The word that a form starts with. Expressions and patterns have theirs in their NodeInfo.
template <typename Item>
constexpr auto NameOf = std::string_view {};

template <typename Item>
    requires requires { Item::Info; }
inline constexpr auto NameOf<Item> = Item::Info.name;

template <>
inline constexpr auto NameOf<TypeVariable> = std::string_view { "var" };
template <>
inline constexpr auto NameOf<FunctionType> = std::string_view { "fun" };
template <>
inline constexpr auto NameOf<ListType> = std::string_view { "list" };
template <>
inline constexpr auto NameOf<OptionType> = std::string_view { "option" };
template <>
inline constexpr auto NameOf<ResultType> = std::string_view { "result" };
template <>
inline constexpr auto NameOf<TupleType> = std::string_view { "tuple" };
template <>
inline constexpr auto NameOf<RefType> = std::string_view { "ref" };
template <>
inline constexpr auto NameOf<LazyType> = std::string_view { "lazy" };
template <>
inline constexpr auto NameOf<SeqType> = std::string_view { "seq" };
template <>
inline constexpr auto NameOf<NamedType> = std::string_view { "named" };

template <>
inline constexpr auto NameOf<LocalRef> = std::string_view { "local" };
template <>
inline constexpr auto NameOf<TopLevelRef> = std::string_view { "topLevel" };
template <>
inline constexpr auto NameOf<ImportRef> = std::string_view { "import" };
template <>
inline constexpr auto NameOf<BuiltinRef> = std::string_view { "builtin" };

template <>
inline constexpr auto NameOf<RecordDecl> = std::string_view { "record" };
template <>
inline constexpr auto NameOf<UnionDecl> = std::string_view { "union" };
template <>
inline constexpr auto NameOf<OpaqueDecl> = std::string_view { "opaque" };

template <>
inline constexpr auto NameOf<CommandVariable> = std::string_view { "set" };
template <>
inline constexpr auto NameOf<CommandInput> = std::string_view { "input" };
template <>
inline constexpr auto NameOf<ExternalProgram> = std::string_view { "program" };
template <>
inline constexpr auto NameOf<BuiltinCommand> = std::string_view { "builtinCommand" };
template <>
inline constexpr auto NameOf<CommandPattern> = std::string_view { "pattern" };
template <>
inline constexpr auto NameOf<Redirect> = std::string_view { "redirect" };

template <>
inline constexpr auto NameOf<Function> = std::string_view { "function" };
template <>
inline constexpr auto NameOf<Value> = std::string_view { "value" };

/// Finds the alternative of a variant that a form with a certain name stands for.
/// @param name The word that the form starts with.
/// @return The variant with an empty value of that alternative, or empty if there is none.
template <typename Variant>
[[nodiscard]] std::optional<Variant> variantOf(std::string_view name)
{
    auto result = std::optional<Variant> {};
    auto const tryOne = [&]<std::size_t Index>(std::integral_constant<std::size_t, Index> /*index*/) {
        if (name.empty() || NameOf<std::variant_alternative_t<Index, Variant>> != name)
            return false;
        result.emplace(std::in_place_index<Index>);
        return true;
    };
    [&]<std::size_t... Index>(std::index_sequence<Index...> /*indices*/) {
        static_cast<void>((tryOne(std::integral_constant<std::size_t, Index> {}) || ...));
    }(std::make_index_sequence<std::variant_size_v<Variant>> {});
    return result;
}

// }}}
// {{{ parts

// In each part, `member` is a pointer to a data member, or a function that returns a reference to it.

/// Something written just as its type says.
template <typename Member>
struct Plain
{
    Member member;
};

/// The number of a local at the place that binds it.
template <typename Member>
struct Binds
{
    Member member;
};

/// The digits of an integer, kept as a string.
template <typename Member>
struct Digits
{
    Member member;
};

/// Items up to the end of the form.
template <typename Member>
struct Rest
{
    Member member;
};

/// A word that is written if the member is set.
template <typename Member>
struct Flag
{
    std::string_view word;
    Member member;
};

/// `(name content)`, also written if the content is an empty list.
template <typename Member>
struct Clause
{
    std::string_view name;
    Member member;
};

/// `(name content)`, left out if there is no content.
template <typename Member>
struct OptionalClause
{
    std::string_view name;
    Member member;
};

/// What the form of an expression, pattern or type has besides the parts that all of them have.
template <typename Payload = std::tuple<>, typename Clauses = std::tuple<>, typename Flags = std::tuple<>>
struct Form
{
    Payload payload; ///< Behind the name.
    Clauses clauses; ///< Behind the marks, before the children.
    Flags flags;     ///< Behind the range, before the marks.
};

/// @return A form with these parts, each of them a tuple.
template <typename Payload = std::tuple<>, typename Clauses = std::tuple<>, typename Flags = std::tuple<>>
constexpr auto form(Payload payload = {}, Clauses clauses = {}, Flags flags = {})
{
    return Form<Payload, Clauses, Flags> { payload, clauses, flags };
}

/// The form without parts of its own, for things without data.
template <typename Item>
constexpr auto emptyForm()
{
    static_assert(std::is_empty_v<Item>, "every kind that has data needs a row in the table");
    return form();
}

// }}}
// {{{ expressions and patterns

/// How an expression, pattern or type is written.
template <typename Item>
constexpr auto FormOf = emptyForm<Item>();

template <>
inline constexpr auto FormOf<IntExpr> = form(std::tuple { Digits { &IntExpr::value } });
template <>
inline constexpr auto FormOf<FloatExpr> = form(std::tuple { Plain { &FloatExpr::value } });
template <>
inline constexpr auto FormOf<StringExpr> = form(std::tuple { Plain { &StringExpr::value } });
template <>
inline constexpr auto FormOf<BoolExpr> = form(std::tuple { Plain { &BoolExpr::value } });
template <>
inline constexpr auto FormOf<LocalExpr> = form(std::tuple { Plain { &LocalExpr::local } });
template <>
inline constexpr auto FormOf<TopLevelExpr> =
    form(std::tuple { Plain { &TopLevelExpr::target } },
         std::tuple { Clause { .name = "typeArgs", .member = &TopLevelExpr::typeArguments } });
template <>
inline constexpr auto FormOf<ImportExpr> =
    form(std::tuple { Plain { &ImportExpr::target } },
         std::tuple { Clause { .name = "typeArgs", .member = &ImportExpr::typeArguments } });
template <>
inline constexpr auto FormOf<BuiltinExpr> =
    form(std::tuple { Plain { &BuiltinExpr::target } },
         std::tuple { Clause { .name = "typeArgs", .member = &BuiltinExpr::typeArguments } });
template <>
inline constexpr auto FormOf<CallDirectExpr> =
    form(std::tuple { Plain { &CallDirectExpr::target } },
         std::tuple { Clause { .name = "typeArgs", .member = &CallDirectExpr::typeArguments } },
         std::tuple { Flag { .word = "tail", .member = &CallDirectExpr::position } });
template <>
inline constexpr auto FormOf<PartialExpr> =
    form(std::tuple { Plain { &PartialExpr::target } },
         std::tuple { Clause { .name = "typeArgs", .member = &PartialExpr::typeArguments } });
template <>
inline constexpr auto FormOf<CallIndirectExpr> =
    form(std::tuple {},
         std::tuple {},
         std::tuple { Flag { .word = "tail", .member = &CallIndirectExpr::position } });
template <>
inline constexpr auto FormOf<LambdaExpr> =
    form(std::tuple {},
         std::tuple {
             Clause { .name = "params", .member = &LambdaExpr::params },
             Clause { .name = "captures", .member = &LambdaExpr::captures },
             Clause { .name = "notChecked", .member = &LambdaExpr::notChecked },
         });
/// The names stand in front of the children.
template <>
inline constexpr auto FormOf<LetRecExpr> = form();
template <>
inline constexpr auto FormOf<ArithExpr> = form(std::tuple { Plain { &ArithExpr::op } });
template <>
inline constexpr auto FormOf<CompareExpr> = form(std::tuple { Plain { &CompareExpr::op } });
template <>
inline constexpr auto FormOf<BlockExpr> =
    form(std::tuple {}, std::tuple { Clause { .name = "cleanup", .member = &BlockExpr::cleanup } });
template <>
inline constexpr auto FormOf<LetExpr> =
    form(std::tuple { Binds { &LetExpr::local },
                      Plain { &LetExpr::name },
                      Flag { .word = "mutable", .member = &LetExpr::isMutable } });
template <>
inline constexpr auto FormOf<InitTopLevelExpr> = form(std::tuple { Plain { &InitTopLevelExpr::binding } });
template <>
inline constexpr auto FormOf<AssignExpr> = form(std::tuple { Plain { &AssignExpr::target } });
/// The arms follow the children.
template <>
inline constexpr auto FormOf<MatchExpr> = form();
template <>
inline constexpr auto FormOf<ForListExpr> =
    form(std::tuple { Binds { &ForListExpr::local }, Plain { &ForListExpr::name } });
template <>
inline constexpr auto FormOf<ForRangeExpr> =
    form(std::tuple { Binds { &ForRangeExpr::local }, Plain { &ForRangeExpr::name } });
template <>
inline constexpr auto FormOf<ForSeqExpr> =
    form(std::tuple { Binds { &ForSeqExpr::local }, Plain { &ForSeqExpr::name } });
template <>
inline constexpr auto FormOf<RecordExpr> = form(std::tuple { Plain { &RecordExpr::fields } });
template <>
inline constexpr auto FormOf<UpdateRecordExpr> = form(std::tuple { Plain { &UpdateRecordExpr::fields } });
template <>
inline constexpr auto FormOf<CaseExpr> = form(std::tuple { Plain { &CaseExpr::name } });
template <>
inline constexpr auto FormOf<FieldExpr> = form(std::tuple { Plain { &FieldExpr::name } });
template <>
inline constexpr auto FormOf<LazyExpr> =
    form(std::tuple {}, std::tuple { Clause { .name = "captures", .member = &LazyExpr::captures } });
template <>
inline constexpr auto FormOf<SeqExpr> =
    form(std::tuple {}, std::tuple { Clause { .name = "captures", .member = &SeqExpr::captures } });
/// The arms follow the children.
template <>
inline constexpr auto FormOf<TryWithExpr> =
    form(std::tuple { Plain { &TryWithExpr::number } },
         std::tuple { Clause { .name = "catches", .member = &TryWithExpr::catches } });
template <>
inline constexpr auto FormOf<ExitWithExpr> = form(std::tuple { Plain { &ExitWithExpr::target } });
/// The variables, the input and the stages follow.
template <>
inline constexpr auto FormOf<CommandExpr> = form(std::tuple {
    Plain { &CommandExpr::mode }, Flag { .word = "background", .member = &CommandExpr::placement } });

// The parts of a `command`. The expressions in them follow.

template <>
inline constexpr auto FormOf<CommandVariable> =
    form(std::tuple { Plain { &CommandVariable::name }, Plain { &CommandVariable::range } });
template <>
inline constexpr auto FormOf<CommandInput> = form(std::tuple { Plain { &CommandInput::range } });
/// The name follows.
template <>
inline constexpr auto FormOf<ExternalProgram> = form();
template <>
inline constexpr auto FormOf<BuiltinCommand> = form(std::tuple { Plain { &BuiltinCommand::name } });
/// What runs is the name of the form and stands before the range.
template <>
inline constexpr auto FormOf<CommandStage> = form(std::tuple { Plain { &CommandStage::range } });
template <>
inline constexpr auto FormOf<CommandPattern> = form(std::tuple { Plain { &CommandPattern::range } });
template <>
inline constexpr auto FormOf<Redirect> =
    form(std::tuple { Plain { &Redirect::kind }, Plain { &Redirect::range } });

template <>
inline constexpr auto FormOf<BindPattern> =
    form(std::tuple { Binds { &BindPattern::local }, Plain { &BindPattern::name } });
template <>
inline constexpr auto FormOf<LiteralPattern> = form(std::tuple { Plain { &LiteralPattern::value } });
template <>
inline constexpr auto FormOf<RecordPattern> = form(std::tuple { Plain { &RecordPattern::fields } });
template <>
inline constexpr auto FormOf<CasePattern> = form(std::tuple { Plain { &CasePattern::name } });
template <>
inline constexpr auto FormOf<AsPattern> =
    form(std::tuple { Binds { &AsPattern::local }, Plain { &AsPattern::name } });

// }}}
// {{{ types

/// The word stands alone, without parentheses.
template <>
inline constexpr auto FormOf<PrimitiveType> = form(std::tuple { Plain { &PrimitiveType::primitive } });
template <>
inline constexpr auto FormOf<TypeVariable> = form(std::tuple { Plain { &TypeVariable::index } });
template <>
inline constexpr auto FormOf<FunctionType> =
    form(std::tuple { Plain { &FunctionType::parameter }, Plain { &FunctionType::result } });
template <>
inline constexpr auto FormOf<ListType> = form(std::tuple { Plain { &ListType::element } });
template <>
inline constexpr auto FormOf<OptionType> = form(std::tuple { Plain { &OptionType::value } });
template <>
inline constexpr auto FormOf<ResultType> =
    form(std::tuple { Plain { &ResultType::ok }, Plain { &ResultType::error } });
template <>
inline constexpr auto FormOf<TupleType> = form(std::tuple { Rest { &TupleType::elements } });
template <>
inline constexpr auto FormOf<RefType> = form(std::tuple { Plain { &RefType::value } });
template <>
inline constexpr auto FormOf<LazyType> = form(std::tuple { Plain { &LazyType::value } });
template <>
inline constexpr auto FormOf<SeqType> = form(std::tuple { Plain { &SeqType::element } });
template <>
inline constexpr auto FormOf<NamedType> = form(
    std::tuple { Plain { &NamedType::module }, Plain { &NamedType::name }, Rest { &NamedType::arguments } });

// }}}
// {{{ references and items of clauses

template <>
inline constexpr auto FormOf<LocalRef> = form(std::tuple { Plain { &LocalRef::local } });
template <>
inline constexpr auto FormOf<TopLevelRef> = form(std::tuple { Plain { &TopLevelRef::binding } });
template <>
inline constexpr auto FormOf<ImportRef> =
    form(std::tuple { Plain { &ImportRef::module }, Plain { &ImportRef::name } });
template <>
inline constexpr auto FormOf<BuiltinRef> = form(std::tuple { Plain { &BuiltinRef::name } });

template <>
inline constexpr auto FormOf<Param> =
    form(std::tuple { Binds { &Param::local }, Plain { &Param::name }, Plain { &Param::type } });
template <>
inline constexpr auto FormOf<RecName> =
    form(std::tuple { Binds { &RecName::local }, Plain { &RecName::name } });
template <>
inline constexpr auto FormOf<LocalCleanup> =
    form(std::tuple { Plain { &LocalCleanup::local },
                      Plain { &LocalCleanup::close },
                      OptionalClause { .name = "when", .member = &LocalCleanup::when } });
template <>
inline constexpr auto FormOf<BindingCleanup> =
    form(std::tuple { Plain { &BindingCleanup::binding },
                      Plain { &BindingCleanup::close },
                      OptionalClause { .name = "when", .member = &BindingCleanup::when } });

// }}}
// {{{ declarations

template <>
inline constexpr auto FormOf<Field> = form(std::tuple { Plain { &Field::name }, Plain { &Field::type } });
/// The fields follow.
template <>
inline constexpr auto FormOf<UnionCase> = form(std::tuple { Plain { &UnionCase::name } });
/// The fields or cases follow.
template <>
inline constexpr auto FormOf<TypeDecl> = form(std::tuple {
    Plain { &TypeDecl::module },
    Plain { &TypeDecl::name },
    Plain { &TypeDecl::parameters },
    OptionalClause { .name = "closedBy", .member = &TypeDecl::closedBy },
});
/// The reference is part of the name of the form.
template <>
inline constexpr auto FormOf<UsedFunction> = form(std::tuple {
    Flag { .word = "mutable", .member = &UsedFunction::isMutable },
    Clause { .name = "type", .member = &UsedFunction::type },
    Clause { .name = "arity", .member = &UsedFunction::arity },
    Clause { .name = "generics", .member = &UsedFunction::generics },
    OptionalClause { .name = "marks", .member = &UsedFunction::marks },
});
/// The statements follow.
template <>
inline constexpr auto FormOf<Main> = form(std::tuple {
    Clause { .name = "notChecked", .member = &Main::notChecked },
    Clause { .name = "cleanup", .member = &Main::cleanup },
});

/// A function or value with what its form says besides. The writer and the reader have their own types for
/// `binding`, a reference and a value.
template <typename Definition, typename Declared>
struct NumberedBinding
{
    BindingId number {}; ///< Its number.
    uint32_t arity = 0;  ///< The number of parameters.
    Declared binding;    ///< The function or value.
};

template <typename Declared>
inline constexpr auto FormOf<NumberedBinding<Value, Declared>> = form(std::tuple {
    Plain { [](auto& item) -> auto& { return item.number; } },
    Plain { [](auto& item) -> auto& { return item.binding.name; } },
    Flag { "mutable", [](auto& item) -> auto& { return item.binding.isMutable; } },
    Flag { "private", [](auto& item) -> auto& { return item.binding.isPrivate; } },
    Flag { "outlivesCommand", [](auto& item) -> auto& { return item.binding.outlivesCommand; } },
    Clause { "type", [](auto& item) -> auto& { return item.binding.type; } },
    Clause { "generics", [](auto& item) -> auto& { return item.binding.generics; } },
});

/// The body follows.
template <typename Declared>
inline constexpr auto FormOf<NumberedBinding<Function, Declared>> = form(std::tuple {
    Plain { [](auto& item) -> auto& { return item.number; } },
    Plain { [](auto& item) -> auto& { return item.binding.name; } },
    Flag { "private", [](auto& item) -> auto& { return item.binding.isPrivate; } },
    Flag { "outlivesCommand", [](auto& item) -> auto& { return item.binding.outlivesCommand; } },
    Clause { "type", [](auto& item) -> auto& { return item.binding.type; } },
    Clause { "arity", [](auto& item) -> auto& { return item.arity; } },
    Clause { "generics", [](auto& item) -> auto& { return item.binding.generics; } },
    Clause { "params",
             [](auto& item) -> auto& { return std::get<Function>(item.binding.definition).params; } },
    Clause { "captures",
             [](auto& item) -> auto& { return std::get<Function>(item.binding.definition).captures; } },
    OptionalClause { "group",
                     [](auto& item) -> auto& { return std::get<Function>(item.binding.definition).group; } },
    Clause { "notChecked",
             [](auto& item) -> auto& { return std::get<Function>(item.binding.definition).notChecked; } },
});

// }}}

} // namespace endo::typedtree::text
