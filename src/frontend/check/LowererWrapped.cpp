// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <utility>

#include <frontend/check/Lowerer.hpp>
#include <frontend/syntax/Table.hpp>

/// Options and results: which case one is, and what leaves a function or `try`.
namespace endo::frontend
{

using typedtree::Primitive;

namespace
{
    /// `.isSome` and the like.
    struct CaseTest
    {
        std::string_view name;
        bool isValue; ///< What it gives for `Some` and `Ok`. It is the opposite for `None` and `Error`.
    };

    constexpr auto CaseTests = std::to_array<CaseTest>({
        { .name = "isSome", .isValue = true },
        { .name = "isNone", .isValue = false },
        { .name = "isOk", .isValue = true },
        { .name = "isError", .isValue = false },
    });
} // namespace

bool Lowerer::isWrapped(TypeId type) const
{
    return typeAs<typedtree::OptionType>(type) != nullptr || typeAs<typedtree::ResultType>(type) != nullptr;
}

std::string_view Lowerer::nameOf(WrappedCase which, bool isOption)
{
    if (which == WrappedCase::Value)
        return isOption ? "Some" : "Ok";
    return isOption ? "None" : "Error";
}

std::optional<TypeId> Lowerer::contentOf(TypeId wrapped, WrappedCase which) const
{
    if (auto const* const result = typeAs<typedtree::ResultType>(wrapped))
        return which == WrappedCase::Value ? result->ok : result->error;
    auto const* const option = typeAs<typedtree::OptionType>(wrapped);
    return option == nullptr || which == WrappedCase::Other ? std::nullopt : std::optional { option->value };
}

PatternId Lowerer::casePattern(TypeId wrapped,
                               WrappedCase which,
                               std::optional<LocalId> local,
                               SourceRange range)
{
    auto parts = std::vector<PatternId> {};
    if (auto const content = contentOf(wrapped, which))
        parts.push_back(local ? bindingOf(*local, range) : wildcardAt(*content, range));
    auto const isOption = typeAs<typedtree::OptionType>(wrapped) != nullptr;
    return addPattern(
        typedtree::CasePattern { std::string { nameOf(which, isOption) } }, wrapped, range, std::move(parts));
}

bool Lowerer::isCaseTest(std::string_view name)
{
    return syntax::findRow(CaseTests, name, &CaseTest::name) != nullptr;
}

ExprId Lowerer::caseTest(ExprId value, std::string_view name, SourceRange range)
{
    auto const wrapped = _tree.expr(value).type;
    auto const truth = primitive(Primitive::Bool);
    auto const isValue = syntax::findRow(CaseTests, name, &CaseTest::name)->isValue;
    auto arms = std::vector<typedtree::Arm> {};
    for (auto const which: { WrappedCase::Value, WrappedCase::Other })
    {
        auto const pattern = casePattern(wrapped, which, {}, range);
        auto const answer = (which == WrappedCase::Value) == isValue;
        arms.push_back(
            { .pattern = pattern, .guard = {}, .body = add(typedtree::BoolExpr { answer }, truth, range) });
    }
    return add(typedtree::MatchExpr { std::move(arms) }, truth, range, { value });
}

} // namespace endo::frontend
