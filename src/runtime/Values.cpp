// SPDX-License-Identifier: Apache-2.0
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

#include <runtime/Values.hpp>

namespace endo::runtime
{

namespace api = isoline::api;

namespace
{
    /// Takes what the store returned, or throws what fits its error.
    template <typename T>
    T checked(std::expected<T, api::RefError> result)
    {
        if (result)
        {
            if constexpr (std::is_void_v<T>)
                return;
            else
                return *std::move(result);
        }
        if (result.error() == api::RefError::LimitExceeded)
            throw std::bad_alloc {};
        throw ValueMisuse {};
    }
} // namespace

std::string ValueReader::text(api::Value const& text) const
{
    auto result = readText(*_store, as<api::Ref>(text));
    if (!result)
        throw ValueMisuse {};
    return *std::move(result);
}

int64_t ValueReader::integer(api::Value const& number)
{
    return static_cast<int64_t>(as<api::I64>(number).bits);
}

api::Value ValueReader::field(api::Value const& object, uint32_t index) const
{
    return checked(_store->structGet(as<api::Ref>(object), index));
}

void ValueReader::forEach(api::Value const& list,
                          std::function<void(api::Value const&)> const& function) const
{
    auto const& first = as<api::Ref>(list);
    if (first.kind == api::RefKind::Null)
        return;
    // Handles live as long as their scope, so each cell has one of its own: a list can have more elements
    // than there may be handles.
    auto cell = std::optional { checked(_store->own(first)) };
    while (cell)
    {
        auto const scope = api::RootScope { *_store };
        function(field(cell->ref(), 0));
        auto const next = as<api::Ref>(field(cell->ref(), 1));
        cell = next.kind == api::RefKind::Null ? std::nullopt : std::optional { checked(_store->own(next)) };
    }
}

api::Ref makeBytes(api::Store& store, std::string_view bytes)
{
    auto const array = newText(store, bytes);
    if (!array)
        throw std::bad_alloc {};
    return *array;
}

} // namespace endo::runtime
