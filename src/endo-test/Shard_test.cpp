// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <ranges>
#include <string_view>

#include "Shard.hpp"

using namespace endo::test;

TEST_CASE("Shard.each_test_is_in_exactly_one")
{
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 20 }))
        CHECK(std::ranges::count_if(
                  std::views::iota(std::size_t { 1 }, std::size_t { 4 }),
                  [&](std::size_t number) { return Shard { .number = number, .count = 3 }.contains(index); })
              == 1);
    CHECK(Shard {}.contains(5));
}

TEST_CASE("Shard.parse")
{
    CHECK(parseShard("2/8") == Shard { .number = 2, .count = 8 });
    CHECK(parseShard("8/8") == Shard { .number = 8, .count = 8 });
    for (auto const* const text: { "", "2", "/", "0/8", "9/8", "0/0", "1/", "a/8", "1/8x", "-1/8" })
    {
        CAPTURE(text);
        CHECK(parseShard(text) == std::nullopt);
    }
}
