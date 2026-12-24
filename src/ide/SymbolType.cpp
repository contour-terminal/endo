// SPDX-License-Identifier: Apache-2.0
#include <ranges>
#include <utility>
#include <variant>

#include <ide/SymbolType.hpp>

namespace endo::ide
{

using namespace frontend;

Scheme resultOf(Scheme function, std::size_t arguments)
{
    for ([[maybe_unused]] auto const argument: std::views::iota(std::size_t { 0 }, arguments))
        if (auto const* const arrow = std::get_if<typedtree::FunctionType>(&function.types[function.type]))
            function.type = arrow->result;
    return function;
}

std::optional<Scheme> shownTypeOf(Analysis const& analysis, Symbol const& symbol)
{
    auto type = analysis.typeOf(symbol);
    return type && symbol.kind == SymbolKind::Field ? resultOf(*std::move(type)) : type;
}

} // namespace endo::ide
