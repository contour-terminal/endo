// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <ranges>
#include <string>
#include <string_view>

#include <frontend/SourcePosition.hpp>
#include <frontend/Utf8.hpp>

using namespace endo::frontend;

TEST_CASE("SourceLines: characters of one to four bytes", "[frontend][position]")
{
    // a, U+00E4 (2 bytes), U+20AC (3 bytes), U+1F600 (4 bytes, 2 units), b
    auto const lines = SourceLines { "x\naä€😀b" };
    CHECK(lines.offsetOf({ .line = 2, .column = 5 }) == 12);
    CHECK(lines.positionAt(12) == SourcePosition { .line = 2, .column = 5 });
    CHECK(lines.toUtf16({ .line = 2, .column = 4 }) == Utf16Position { .line = 1, .character = 3 });
    CHECK(lines.toUtf16({ .line = 2, .column = 5 }) == Utf16Position { .line = 1, .character = 5 });
    CHECK(lines.fromUtf16({ .line = 1, .character = 5 }) == SourcePosition { .line = 2, .column = 5 });
    // Inside of a character is in front of it.
    CHECK(lines.fromUtf16({ .line = 1, .character = 4 }) == SourcePosition { .line = 2, .column = 4 });
    CHECK(lines.positionAt(10) == SourcePosition { .line = 2, .column = 4 });
}

TEST_CASE("SourceLines: places that do not exist", "[frontend][position]")
{
    auto const lines = SourceLines { "ab\ncd" };
    CHECK(lines.offsetOf({ .line = 1, .column = 9 }) == 2);
    CHECK(lines.offsetOf({ .line = 9, .column = 1 }) == 5);
    CHECK(lines.offsetOf({ .line = 0, .column = 0 }) == 0);
    CHECK(lines.positionAt(99) == SourcePosition { .line = 2, .column = 3 });
    CHECK(lines.toUtf16({ .line = 9, .column = 9 }) == Utf16Position { .line = 1, .character = 2 });
    CHECK(lines.fromUtf16({ .line = 0, .character = 9 }) == SourcePosition { .line = 1, .column = 3 });
    CHECK(lines.fromUtf16({ .line = 9, .character = 0 }) == SourcePosition { .line = 2, .column = 3 });
    CHECK(SourceLines { "" }.positionAt(3) == SourcePosition {});
}

TEST_CASE("SourceLines: CRLF and a byte order mark have no column", "[frontend][position]")
{
    auto const lines = SourceLines { "\uFEFFab\r\ncd\r\n" };
    CHECK(lines.offsetOf({}) == 3);
    CHECK(lines.positionAt(0) == SourcePosition {});
    CHECK(lines.toUtf16({ .line = 1, .column = 2 }) == Utf16Position { .line = 0, .character = 2 });
    CHECK(lines.fromUtf16({ .line = 0, .character = 2 }) == SourcePosition { .line = 1, .column = 2 });
    CHECK(lines.offsetOf({ .line = 1, .column = 9 }) == 5);
    CHECK(lines.positionAt(6) == SourcePosition { .line = 1, .column = 3 });
    CHECK(lines.positionAt(7) == SourcePosition { .line = 2, .column = 1 });
    CHECK(lines.line(2) == "cd");
    CHECK(lines.line(3).empty());
}

TEST_CASE("SourceLines: there and back again", "[frontend][position]")
{
    auto const source = std::string { "ä\xFFz\n\n😀\t€\r\nend" };
    auto const lines = SourceLines { source };
    auto offset = std::size_t { 0 };
    while (offset < source.size())
    {
        auto const position = lines.positionAt(offset);
        CAPTURE(offset, position.line, position.column);
        if (source[offset] != '\n' || offset == 0 || source[offset - 1] != '\r')
            CHECK(lines.offsetOf(position) == offset);
        CHECK(lines.fromUtf16(lines.toUtf16(position)) == position);
        offset += firstCharacterOf(std::string_view { source }.substr(offset)).length;
    }
}
