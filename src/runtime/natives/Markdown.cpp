// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>

#include <runtime/natives/Markdown.hpp>
#include <runtime/natives/Text.hpp>

namespace endo::runtime::natives
{

namespace
{
    /// What Markdown is turned into.
    enum class Format : uint8_t
    {
        PlainText,
        Html,
        Terminal,
    };

    /// What stands around the content of an element.
    struct Tags
    {
        std::string_view open;
        std::string_view close;
    };

    /// Something that Markdown can express.
    struct Element
    {
        std::string_view sign; ///< What marks it in Markdown.
        Tags html;
        Tags terminal;
    };

    /// The kinds of lines. The last one, a paragraph, has no sign, so every line is of one kind.
    constexpr auto LineElements = std::array {
        Element { .sign = "### ",
                  .html = { .open = "<h3>", .close = "</h3>" },
                  .terminal = { .open = "\033[1m", .close = "\033[22m" } },
        Element { .sign = "## ",
                  .html = { .open = "<h2>", .close = "</h2>" },
                  .terminal = { .open = "\033[1;34m", .close = "\033[22;39m" } },
        Element { .sign = "# ",
                  .html = { .open = "<h1>", .close = "</h1>" },
                  .terminal = { .open = "\033[1;4;34m", .close = "\033[22;24;39m" } },
        Element { .sign = "> ",
                  .html = { .open = "<blockquote>", .close = "</blockquote>" },
                  .terminal = { .open = "\033[90m\u2502\033[39m ", .close = "" } },
        Element { .sign = "- ",
                  .html = { .open = "<ul><li>", .close = "</li></ul>" },
                  .terminal = { .open = "\u2022 ", .close = "" } },
        Element { .sign = "* ",
                  .html = { .open = "<ul><li>", .close = "</li></ul>" },
                  .terminal = { .open = "\u2022 ", .close = "" } },
        Element { .sign = "", .html = { .open = "<p>", .close = "</p>" }, .terminal = {} },
    };

    /// What can stand within a line, between two of its signs. `**` has to come before `*`.
    constexpr auto InlineElements = std::array {
        Element { .sign = "`",
                  .html = { .open = "<code>", .close = "</code>" },
                  .terminal = { .open = "\033[36m", .close = "\033[39m" } },
        Element { .sign = "**",
                  .html = { .open = "<strong>", .close = "</strong>" },
                  .terminal = { .open = "\033[1m", .close = "\033[22m" } },
        Element { .sign = "*",
                  .html = { .open = "<em>", .close = "</em>" },
                  .terminal = { .open = "\033[3m", .close = "\033[23m" } },
    };

    /// The lines between two lines that start with its sign.
    constexpr auto CodeBlock = Element {
        .sign = "```",
        .html = { .open = "<pre><code>", .close = "</code></pre>\n" },
        .terminal = { .open = "\033[36m", .close = "\033[39m" },
    };

    Tags tagsOf(Element const& element, Format format)
    {
        switch (format)
        {
            case Format::PlainText: return {};
            case Format::Html: return element.html;
            case Format::Terminal: return element.terminal;
        }
        return {};
    }

    /// Converts bold, italic and code. They are not looked for within each other.
    std::string convertInline(std::string_view line, Format format)
    {
        constexpr auto Signs = std::string_view { "`*" };
        auto result = std::string {};
        while (!line.empty())
        {
            auto const plainSize = std::min(line.find_first_of(Signs), line.size());
            result += line.substr(0, plainSize);
            line.remove_prefix(plainSize);
            if (line.empty())
                break;

            // Where the content of an element at the start of the line ends; there has to be some content.
            auto const contentEnd = [line](Element const& element) {
                return line.starts_with(element.sign) ? line.find(element.sign, element.sign.size() + 1)
                                                      : std::string_view::npos;
            };
            auto const elements = std::span { InlineElements };
            auto const found = std::ranges::find_if(elements, [&](Element const& element) {
                return contentEnd(element) != std::string_view::npos;
            });
            if (found == elements.end())
            {
                result += line.front();
                line.remove_prefix(1);
                continue;
            }
            auto const end = contentEnd(*found);
            auto const [open, close] = tagsOf(*found, format);
            result += open;
            result += line.substr(found->sign.size(), end - found->sign.size());
            result += close;
            line.remove_prefix(end + found->sign.size());
        }
        return result;
    }

    /// Converts a line outside of a block of code.
    std::string convertLine(std::string_view line, Format format)
    {
        // Empty lines only separate paragraphs, which HTML does by itself.
        if (line.empty())
            return format == Format::Html ? "" : "\n";
        auto const elements = std::span { LineElements };
        auto const& element = *std::ranges::find_if(
            elements, [line](Element const& candidate) { return line.starts_with(candidate.sign); });
        auto const content = line.substr(element.sign.size());
        auto const [open, close] = tagsOf(element, format);
        // HTML has formatting only within paragraphs.
        auto const isPlain = format == Format::Html && !element.sign.empty();
        return std::format(
            "{}{}{}\n", open, isPlain ? std::string { content } : convertInline(content, format), close);
    }

    /// Converts a whole text. Each of its lines ends with a line feed.
    std::string convert(std::string_view markdown, Format format)
    {
        auto const [open, close] = tagsOf(CodeBlock, format);
        auto result = std::string {};
        auto isInBlock = false;
        for (auto const& line: lines(markdown))
        {
            if (line.starts_with(CodeBlock.sign))
            {
                isInBlock = !isInBlock;
                result += isInBlock ? open : close;
            }
            else if (isInBlock)
            {
                result += line + '\n';
            }
            else
            {
                result += convertLine(line, format);
            }
        }
        if (isInBlock)
            result += close;
        return result;
    }
} // namespace

std::string renderMarkdown(std::string_view markdown, Colors colors)
{
    if (colors == Colors::Yes)
        return convert(markdown, Format::Terminal);
    return std::format("{}\n", markdown);
}

std::string markdownToHtml(std::string_view markdown)
{
    return convert(markdown, Format::Html);
}

std::string markdownToText(std::string_view markdown)
{
    auto result = convert(markdown, Format::PlainText);
    if (!result.empty())
        result.pop_back();
    return result;
}

} // namespace endo::runtime::natives
