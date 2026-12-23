// SPDX-License-Identifier: Apache-2.0
#include <core/platform/PathUtils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>

#include <platform/windows/CommandLine.hpp>

namespace endo::platform
{

namespace
{
    using core::platform::PlatformError;

    /// What `cmd.exe` turns into a single `%`, which does not start the name of a variable: the first `%`
    /// stands for itself, and `%cd:~,%` is an empty part of the working directory.
    constexpr auto LiteralPercent = std::string_view { "%%cd:~,%" };

    /// @p name without the dots and spaces at its end, which Windows ignores.
    std::string_view withoutIgnoredEnd(std::string_view name)
    {
        return name.substr(0, name.find_last_not_of(". ") + 1);
    }

    /// Whether `cmd.exe` takes @p arg as it is, without quotes.
    bool isHarmlessInBatch(std::string_view arg)
    {
        // A backslash at the end would change the meaning of a quote that the batch file puts behind it.
        if (arg.empty() || arg.ends_with('\\'))
            return false;
        auto const isHarmless = [](char ch) {
            auto const isLetterOrDigit =
                ('a' <= ch && ch <= 'z') || ('A' <= ch && ch <= 'Z') || ('0' <= ch && ch <= '9');
            auto const isAscii = static_cast<unsigned char>(ch) < 0x80;
            return !isAscii || isLetterOrDigit || std::string_view { "#$*+-./:?@\\_" }.contains(ch);
        };
        // The control characters U+0080 to U+009F begin with this byte, as do U+00A0 to U+00BF.
        return std::ranges::all_of(arg, isHarmless) && !arg.contains('\xC2');
    }

    /// Adds @p arg to @p line for a batch file.
    void appendBatchArgument(std::string& line, std::string_view arg)
    {
        auto const quote = isHarmlessInBatch(arg) ? std::string_view {} : std::string_view { "\"" };
        line += quote;
        auto pendingBackslashes = std::size_t { 0 };
        for (auto const ch: arg)
        {
            if (ch == '"')
            {
                // Doubled, a quote stands for itself, and the backslashes in front of it have to be as well.
                line.append(pendingBackslashes, '\\');
                line += '"';
            }
            if (ch == '%')
                line += LiteralPercent;
            else
                line += ch;
            pendingBackslashes = ch == '\\' ? pendingBackslashes + 1 : 0;
        }
        if (!quote.empty())
            line.append(pendingBackslashes, '\\');
        line += quote;
    }

    std::expected<CommandLine, PlatformError> buildBatchCommandLine(std::string_view program,
                                                                    std::span<std::string const> arguments)
    {
        // A file name cannot contain a quote.
        if (program.find_first_of("\"\r\n") != std::string_view::npos)
            return std::unexpected(PlatformError::InvalidArgument);
        // For cmd.exe, a `/` can start an option.
        auto script = std::string { withoutIgnoredEnd(program) };
        std::ranges::replace(script, '/', '\\');

        // Extensions (/e) are needed for LiteralPercent. No `!` variables (/v) and no commands from the
        // registry that run first (/d). cmd.exe removes the outermost quotes and leaves all others.
        auto line = std::string { "cmd.exe /e:ON /v:OFF /d /c \"\"" };
        for (auto const ch: script)
        {
            if (ch == '%')
                line += LiteralPercent;
            else
                line += ch;
        }
        line += '"';
        for (auto const& arg: arguments)
        {
            if (arg.find_first_of("\r\n") != std::string::npos)
                return std::unexpected(PlatformError::InvalidArgument);
            line += ' ';
            appendBatchArgument(line, arg);
        }
        line += '"';
        return CommandLine { .text = std::move(line), .reader = CommandLineReader::CommandProcessor };
    }
} // namespace

bool isBatchFile(std::string_view program)
{
    auto const name = withoutIgnoredEnd(program);
    return std::ranges::any_of(std::array<std::string_view, 2> { ".bat", ".cmd" }, [&](auto ending) {
        return name.size() >= ending.size()
               && core::platform::equalsCaseInsensitive(name.substr(name.size() - ending.size()), ending);
    });
}

auto quoteArgument(std::string_view arg) -> std::string
{
    if (!arg.empty() && arg.find_first_of(" \t\"") == std::string_view::npos)
        return std::string(arg);

    // Backslashes are literal except in front of a quote, where each must be doubled and the quote
    // escaped -- and in front of the closing quote, where each must be doubled. So a run of them is
    // held back until the character after it says which.
    auto result = std::string {};
    result.reserve(arg.size() + 4);
    result += '"';

    auto pendingBackslashes = std::size_t { 0 };
    for (auto const ch: arg)
    {
        if (ch == '\\')
        {
            ++pendingBackslashes;
            continue;
        }
        if (ch == '"')
        {
            result.append((pendingBackslashes * 2) + 1, '\\');
            result += '"';
        }
        else
        {
            result.append(pendingBackslashes, '\\');
            result += ch;
        }
        pendingBackslashes = 0;
    }
    result.append(pendingBackslashes * 2, '\\');

    result += '"';
    return result;
}

auto buildCommandLine(std::string_view program, std::span<std::string const> arguments)
    -> std::expected<CommandLine, PlatformError>
{
    auto const hasZero = [](std::string_view text) {
        return text.contains('\0');
    };
    if (hasZero(program) || std::ranges::any_of(arguments, hasZero))
        return std::unexpected(PlatformError::InvalidArgument);
    if (isBatchFile(program))
        return buildBatchCommandLine(program, arguments);

    auto line = quoteArgument(program);
    for (auto const& arg: arguments)
    {
        line += ' ';
        line += quoteArgument(arg);
    }
    return CommandLine { .text = std::move(line) };
}

} // namespace endo::platform
