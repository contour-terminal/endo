// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>

#include <debugger/ProgramOutput.hpp>

using endo::debugger::TextDecoder;

TEST_CASE("TextDecoder.keeps_a_character_together")
{
    auto decoder = TextDecoder {};
    CHECK(decoder.decode("a\xE2\x82") == "a");
    CHECK(decoder.decode("\xAC") == "\u20AC");
    CHECK(decoder.finish().empty());
}

TEST_CASE("TextDecoder.replaces_what_is_no_character")
{
    auto decoder = TextDecoder {};
    CHECK(decoder.decode("a\xFF"
                         "b\x80")
          == "a\uFFFDb\uFFFD");
    // The next character shows that the first will never be complete.
    CHECK(decoder.decode("\xE2\x82").empty());
    CHECK(decoder.decode("x") == "\uFFFD\uFFFDx");
    CHECK(decoder.decode("\xF0\x9F").empty());
    CHECK(decoder.finish() == "\uFFFD");
    CHECK(decoder.finish().empty());
}
