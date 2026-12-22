// SPDX-License-Identifier: Apache-2.0
#include "Types.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <utility>

namespace endo::typedtree
{

namespace
{
    /// In the order of the enumerators, which primitiveInfo() relies on.
    constexpr auto Primitives = std::to_array<PrimitiveInfo>({
        { .primitive = Primitive::I8, .name = "i8", .numberClass = NumberClass::Signed, .bits = 8 },
        { .primitive = Primitive::I16, .name = "i16", .numberClass = NumberClass::Signed, .bits = 16 },
        { .primitive = Primitive::I32, .name = "i32", .numberClass = NumberClass::Signed, .bits = 32 },
        { .primitive = Primitive::I64, .name = "i64", .numberClass = NumberClass::Signed, .bits = 64 },
        { .primitive = Primitive::U8, .name = "u8", .numberClass = NumberClass::Unsigned, .bits = 8 },
        { .primitive = Primitive::U16, .name = "u16", .numberClass = NumberClass::Unsigned, .bits = 16 },
        { .primitive = Primitive::U32, .name = "u32", .numberClass = NumberClass::Unsigned, .bits = 32 },
        { .primitive = Primitive::U64, .name = "u64", .numberClass = NumberClass::Unsigned, .bits = 64 },
        { .primitive = Primitive::F32, .name = "f32", .numberClass = NumberClass::Float, .bits = 32 },
        { .primitive = Primitive::F64, .name = "f64", .numberClass = NumberClass::Float, .bits = 64 },
        { .primitive = Primitive::BigInt, .name = "bigint", .numberClass = NumberClass::BigInt, .bits = 0 },
        { .primitive = Primitive::Bool, .name = "bool", .numberClass = NumberClass::None, .bits = 0 },
        { .primitive = Primitive::Str, .name = "str", .numberClass = NumberClass::None, .bits = 0 },
        { .primitive = Primitive::Unit, .name = "unit", .numberClass = NumberClass::None, .bits = 0 },
    });
    static_assert(Primitives.size() == std::to_underlying(Primitive::Unit) + 1);
    static_assert(std::ranges::is_sorted(Primitives, {}, &PrimitiveInfo::primitive));

    struct PartsOf
    {
        std::vector<TypeId> operator()(PrimitiveType const& /*type*/) const { return {}; }

        std::vector<TypeId> operator()(TypeVariable const& /*type*/) const { return {}; }

        std::vector<TypeId> operator()(FunctionType const& type) const
        {
            return { type.parameter, type.result };
        }

        std::vector<TypeId> operator()(ListType const& type) const { return { type.element }; }

        std::vector<TypeId> operator()(OptionType const& type) const { return { type.value }; }

        std::vector<TypeId> operator()(ResultType const& type) const { return { type.ok, type.error }; }

        std::vector<TypeId> operator()(TupleType const& type) const { return type.elements; }

        std::vector<TypeId> operator()(RefType const& type) const { return { type.value }; }

        std::vector<TypeId> operator()(LazyType const& type) const { return { type.value }; }

        std::vector<TypeId> operator()(SeqType const& type) const { return { type.element }; }

        std::vector<TypeId> operator()(NamedType const& type) const { return type.arguments; }
    };
} // namespace

PrimitiveInfo const& primitiveInfo(Primitive primitive) noexcept
{
    return Primitives[std::to_underlying(primitive)];
}

std::vector<TypeId> partsOf(Type const& type)
{
    return std::visit(PartsOf {}, type);
}

TypeId TypeTable::intern(Type type)
{
    auto const [entry, isNew] = _ids.try_emplace(std::move(type), TypeId { static_cast<uint32_t>(size()) });
    if (isNew)
        _types.push_back(entry->first);
    return entry->second;
}

Type const& TypeTable::operator[](TypeId id) const
{
    assert(contains(id));
    return _types[std::to_underlying(id)];
}

bool TypeTable::contains(TypeId id) const noexcept
{
    return std::to_underlying(id) < _types.size();
}

std::size_t TypeTable::size() const noexcept
{
    return _types.size();
}

} // namespace endo::typedtree
