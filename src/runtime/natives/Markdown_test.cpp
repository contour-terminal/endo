// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string_view>

#include <runtime/natives/Markdown.hpp>

using namespace endo::runtime;

TEST_CASE("natives.Markdown.conversions")
{
    struct Row
    {
        std::string_view markdown;
        std::string_view html;
        std::string_view text;
    };

    for (auto const& [markdown, html, text]: {
             Row { .markdown = "# a\n## b\n### c",
                   .html = "<h1>a</h1>\n<h2>b</h2>\n<h3>c</h3>\n",
                   .text = "a\nb\nc" },
             Row { .markdown = "> a", .html = "<blockquote>a</blockquote>\n", .text = "a" },
             Row { .markdown = "- a\n* b",
                   .html = "<ul><li>a</li></ul>\n<ul><li>b</li></ul>\n",
                   .text = "a\nb" },
             Row { .markdown = "```sh\n# a\n\n*b*\n```\nc",
                   .html = "<pre><code># a\n\n*b*\n</code></pre>\n<p>c</p>\n",
                   .text = "# a\n\n*b*\nc" },
             Row { .markdown = "```\na", .html = "<pre><code>a\n</code></pre>\n", .text = "a" },
             Row { .markdown = "**a** *b* `*c*` d",
                   .html = "<p><strong>a</strong> <em>b</em> <code>*c*</code> d</p>\n",
                   .text = "a b *c* d" },
             Row { .markdown = "2 ** 3 * 4", .html = "<p>2 ** 3 * 4</p>\n", .text = "2 ** 3 * 4" },
             Row { .markdown = "<b>&\n\na", .html = "<p><b>&</p>\n<p>a</p>\n", .text = "<b>&\n\na" },
             Row { .markdown = "", .html = "", .text = "" },
         })
    {
        INFO(markdown);
        CHECK(natives::markdownToHtml(markdown) == html);
        CHECK(natives::markdownToText(markdown) == text);
    }
}

TEST_CASE("natives.Markdown.render")
{
    CHECK(natives::renderMarkdown("# *a*", natives::Colors::No) == "# *a*\n");
    CHECK(natives::renderMarkdown("- *a*\n\n```\n*b*\n```", natives::Colors::Yes)
          == "\u2022 \033[3ma\033[23m\n\n\033[36m*b*\n\033[39m");
    CHECK(natives::renderMarkdown("### a **b** c", natives::Colors::Yes)
          == "\033[1ma \033[1mb\033[22m\033[1m c\033[22m\n");
}
