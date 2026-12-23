// SPDX-License-Identifier: Apache-2.0
// The comments of a file, which are no part of its tree.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

#include <frontend/syntax/TestCorpus.hpp>
#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend::syntax;
using testing::parsed;

namespace
{

/// @return One line for each comment: its range, `own`, `behind` or `before` for its place, and its text.
[[nodiscard]] std::string commentsIn(std::string_view source)
{
    constexpr auto Places = std::array<std::string_view, 3> { "own", "behind", "before" };
    auto text = std::string {};
    for (auto const& comment: parsed(source).file.comments)
        text += std::format("{}:{}-{}:{} {} {}\n",
                            comment.range.line,
                            comment.range.column,
                            comment.range.endLine,
                            comment.range.endColumn,
                            Places.at(static_cast<std::size_t>(comment.place)),
                            comment.text);
    return text;
}

} // namespace

TEST_CASE("Comments: all kinds are there in order, with their places", "[frontend][syntax][comments]")
{
    CHECK(commentsIn("").empty());
    CHECK(commentsIn("# only this") == "1:1-1:12 own # only this\n");
    CHECK(commentsIn("(* a (* b *) *)") == "1:1-1:16 own (* a (* b *) *)\n");
    CHECK(commentsIn("# first\nlet x = 1 // second\n  (* third\n  *)\nlet y = (* fourth *) 2\n// last\n")
          == "1:1-1:8 own # first\n"
             "2:11-2:20 behind // second\n"
             "3:3-4:5 own (* third\n  *)\n"
             "5:9-5:21 behind (* fourth *)\n"
             "6:1-6:8 own // last\n");
}

TEST_CASE("Comments: several on one line", "[frontend][syntax][comments]")
{
    CHECK(commentsIn("(* a *) (* b *)") == "1:1-1:8 own (* a *)\n1:9-1:16 own (* b *)\n");
    CHECK(commentsIn("(* a *) (* b *) let x = 1 (* c *) # d")
          == "1:1-1:8 before (* a *)\n1:9-1:16 before (* b *)\n1:27-1:34 behind (* c *)\n1:35-1:38 behind # "
             "d\n");
    CHECK(commentsIn("let x = 1 (* a\n*) (* b *) (* c\n*) let y = 2")
          == "1:11-2:3 behind (* a\n*)\n2:4-2:11 own (* b *)\n2:12-3:3 before (* c\n*)\n");
}

TEST_CASE("Comments: columns count characters, and line breaks are one character",
          "[frontend][syntax][comments]")
{
    CHECK(commentsIn("\uFEFFlet x = \"äö\" # ü\r\n(* a\r\nb *)\r\n")
          == "1:14-1:17 behind # ü\n2:1-3:5 own (* a\nb *)\n");
}

TEST_CASE("Comments: what looks like one in a string or word is none", "[frontend][syntax][comments]")
{
    CHECK(commentsIn("let x = \"# a // b (* c\"").empty());
    CHECK(commentsIn("let x = $\"# a {1 (* b *)} // c\"") == "1:18-1:25 behind (* b *)\n");
    CHECK(commentsIn("& grep a#b http://x/y  # comment\n") == "1:24-1:33 behind # comment\n");
    CHECK(commentsIn("let x = (& grep a#b (* c *) d) // e\n")
          == "1:21-1:28 behind (* c *)\n1:32-1:36 behind // e\n");
    CHECK(commentsIn("& ls a \\\n  # c\nlet x = 1 # d\n").ends_with("behind # d\n"));
}

TEST_CASE("Comments: they are also found in what the parser skips", "[frontend][syntax][comments]")
{
    CHECK(commentsIn("let x = ) # a\n  # b\n  foo # c\n# d\nlet y = 1 # e\n")
          == "1:11-1:14 behind # a\n2:3-2:6 own # b\n3:7-3:10 behind # c\n4:1-4:4 own # d\n5:11-5:14 behind "
             "# e\n");
    CHECK(commentsIn("let x = \"open\n# a\nlet y = 1 # b\n") == "2:1-2:4 own # a\n3:11-3:14 behind # b\n");
    CHECK(commentsIn("let x = (* open\n  text\nlet y = 1 # b\n")
          == "1:9-3:14 behind (* open\n  text\nlet y = 1 # b\n");
    // The same in a block, where the string goes on to the end of the file.
    CHECK(commentsIn("let f x =\n    let a = \"open\n    # a\n    // b\n    let y = 1 # c\n")
          == "3:5-3:8 own # a\n4:5-4:9 own // b\n5:15-5:18 behind # c\n");
    CHECK(commentsIn("let x = 1 (* open") == "1:11-1:18 behind (* open\n");
}

TEST_CASE("Comments: they are in order and apart, whatever the source", "[frontend][syntax][comments]")
{
    auto count = std::size_t { 0 };
    for (auto const& program: testing::corpus(ENDO_STRICT_TESTS_DIR))
    {
        auto const comments = parsed(program.source).file.comments;
        auto const isApart = [](Comment const& left, Comment const& right) {
            return std::pair { left.range.endLine, left.range.endColumn }
                   <= std::pair { right.range.line, right.range.column };
        };
        CAPTURE(program.name);
        CHECK(std::ranges::adjacent_find(comments, std::not_fn(isApart)) == comments.end());
        CHECK(std::ranges::all_of(comments, [](Comment const& comment) {
            return comment.text.starts_with(comment.form == CommentForm::Block ? "(*" : "#")
                   || comment.text.starts_with("//");
        }));
        count += comments.size();
    }
    CHECK(count > 100);
}
