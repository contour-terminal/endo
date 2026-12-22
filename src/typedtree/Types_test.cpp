// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string_view>

#include <typedtree/Types.hpp>

using namespace endo::typedtree;

TEST_CASE("TypeTable.equal_types_have_one_id")
{
    auto types = TypeTable {};
    auto const i64 = types.intern(PrimitiveType { Primitive::I64 });
    auto const first = types.intern(ListType { i64 });
    auto const second = types.intern(ListType { i64 });
    CHECK(first == second);
    CHECK(types.size() == 2);
    CHECK(std::get<ListType>(types[first]).element == i64);
}

TEST_CASE("TypeTable.functions_are_curried")
{
    auto types = TypeTable {};
    auto const i64 = types.intern(PrimitiveType { Primitive::I64 });
    auto const oneParameter = types.intern(FunctionType { .parameter = i64, .result = i64 });
    auto const twoParameters = types.intern(FunctionType { .parameter = i64, .result = oneParameter });
    CHECK(types.intern(FunctionType { i64, types.intern(FunctionType { i64, i64 }) }) == twoParameters);
    CHECK(types.intern(FunctionType { oneParameter, i64 }) != twoParameters);
}

TEST_CASE("TypeTable.different_types_have_different_ids")
{
    auto types = TypeTable {};
    auto const i64 = types.intern(PrimitiveType { Primitive::I64 });
    CHECK(types.intern(ListType { i64 }) != types.intern(SeqType { i64 }));
    CHECK(types.intern(OptionType { i64 }) != types.intern(LazyType { i64 }));
    CHECK(types.intern(NamedType { .module = "", .name = "A", .arguments = {} })
          != types.intern(NamedType { .module = "m", .name = "A", .arguments = {} }));
    CHECK(types.intern(TypeVariable { 0 }) != types.intern(TypeVariable { 1 }));
    CHECK_FALSE(types.contains(TypeId { 99 }));
}

TEST_CASE("Types.partsOf")
{
    auto const a = TypeId { 0 };
    auto const b = TypeId { 1 };
    CHECK(partsOf(PrimitiveType { Primitive::Str }).empty());
    CHECK(partsOf(ResultType { .ok = a, .error = b }) == std::vector { a, b });
    CHECK(partsOf(NamedType { .module = "", .name = "Pair", .arguments = { b, a } }) == std::vector { b, a });
}

TEST_CASE("Types.primitiveInfo")
{
    CHECK(primitiveInfo(Primitive::U16).name == "u16");
    CHECK(primitiveInfo(Primitive::U16).bits == 16);
    CHECK(primitiveInfo(Primitive::BigInt).numberClass == NumberClass::BigInt);
    CHECK(primitiveInfo(Primitive::Unit).numberClass == NumberClass::None);
}
