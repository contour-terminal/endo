// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <sstream>
#include <string>
#include <vector>

#include <commands/Reader.hpp>
#include <platform/Pipe.hpp>
#include <platform/Streams.hpp>

using namespace endo::commands;

namespace
{

/// Reads all lines, each with a `|` where its line break was.
std::vector<std::string> linesOf(LineReader& reader)
{
    auto result = std::vector<std::string> {};
    while (true)
    {
        auto const line = reader.line();
        REQUIRE(line.has_value());
        if (!*line)
            return result;
        result.push_back(std::string { (*line)->text } + ((*line)->end == LineEnd::LineBreak ? "|" : ""));
    }
}

} // namespace

TEST_CASE("LineReader finds lines wherever its blocks end", "[commands]")
{
    auto const stop = std::function<bool()> { [] { return false; } };
    auto const longLine = std::string(200'000, 'x');
    auto input = std::stringstream {};
    input << "a\n\n" << longLine << "\nb\r\nend";
    auto reader = LineReader { input, stop };
    CHECK(linesOf(reader) == std::vector<std::string> { "a|", "|", longLine + "|", "b\r|", "end" });

    // As `tail -f` does: the input has grown.
    input.clear();
    input << "more\n";
    CHECK(linesOf(reader) == std::vector<std::string> { "more|" });
}

TEST_CASE("LineReader gives out the rest of a block after a line", "[commands]")
{
    auto const stop = std::function<bool()> { [] { return false; } };
    auto input = std::istringstream { "a\nb\nc" };
    auto reader = LineReader { input, stop };
    CHECK(reader.line().value()->text == "a");
    CHECK(reader.block().value() == "b\nc");
    CHECK(reader.block().value() == std::nullopt);
}

TEST_CASE("LineReader stops while it waits for a pipe", "[commands]")
{
    auto const pipe = endo::platform::createPipe();
    REQUIRE(pipe.has_value());
    auto asked = 0;
    auto const stop = std::function<bool()> { [&asked] { return ++asked == 3; } };
    auto reader = LineReader { (*pipe)->reader(), stop };
    CHECK(reader.block().error() == ReadError::Stopped);
    CHECK(exitCodeOf(ReadError::Stopped) == 130);
}

TEST_CASE("LineReader finds the end of an empty file only once", "[commands]")
{
    // As in `cat - g - < empty >> empty`.
    auto const stop = std::function<bool()> { [] { return false; } };
    auto input = std::stringstream {};
    auto reader = LineReader { input, stop, 0 };
    CHECK(reader.block().value() == std::nullopt);
    input.clear();
    input << "added";
    CHECK(reader.block().value() == std::nullopt);
}

TEST_CASE("A handle that is none ends reading and writing at once", "[commands]")
{
    // Bounded, so that a failure does not wait for ever.
    auto asked = 0;
    auto const stop = std::function<bool()> { [&asked] { return ++asked > 3; } };
    auto reader = LineReader { core::platform::InvalidHandle, stop };
    CHECK(reader.block().error() == ReadError::Failed);
    CHECK(endo::platform::writeAll(core::platform::InvalidHandle, "text", stop)
          == endo::platform::WriteResult::Failed);
}
