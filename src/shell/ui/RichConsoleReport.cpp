// SPDX-License-Identifier: Apache-2.0
#include "RichConsoleReport.hpp"
#include <shell/TTY.hpp>
#include <shell/output/MistakeFormatter.hpp>
#include <shell/ui/SyntaxHighlighter.hpp>

#include <endo-language/parser/DiagnosticsAdapter.hpp>

#include <core/platform/Types.hpp>
#include <core/tui/Theme.hpp>

#include <cstddef>
#include <cstdlib>
#include <format>
#include <iostream>
#include <string>
#include <string_view>

using CoreVM::diagnostics::Message;
using CoreVM::diagnostics::Type;

namespace endo
{

namespace
{

    /// Returns the diagnostic type label string.
    [[nodiscard]] std::string_view typeLabel(Type type) noexcept
    {
        switch (type)
        {
            case Type::TokenError: return "error[token]";
            case Type::SyntaxError: return "error[syntax]";
            case Type::TypeError: return "error[type]";
            case Type::Warning: return "warning";
            case Type::LinkError: return "error[link]";
        }
        return "error";
    }

    /// Returns true if the message type is a warning.
    [[nodiscard]] bool isWarning(Type type) noexcept
    {
        return type == Type::Warning;
    }

} // namespace

std::string formatDiagnostic(Message const& message, bool useColor)
{
    auto const& begin = message.sourceLocation.begin;
    auto const& end = message.sourceLocation.end;
    auto mistake =
        Mistake { .label = std::string { typeLabel(message.type) },
                  .weight = isWarning(message.type) ? MistakeWeight::Warning : MistakeWeight::Error,
                  .message = message.text,
                  .place = message.sourceLocation.filename.empty()
                               ? std::string {}
                               : std::format("{}:{}:{}",
                                             message.sourceLocation.filename,
                                             std::size_t { begin.line },
                                             std::size_t { begin.column }),
                  .hints = message.suggestions };
    if (message.contextSnippet)
    {
        auto const start = begin.column > 0 ? std::size_t { begin.column } - 1 : 0;
        auto const length = end.column > begin.column ? std::size_t { end.column - begin.column } : 1;
        mistake.source =
            MistakeLine { .number = begin.line,
                          .text = *message.contextSnippet,
                          .start = start,
                          .length = length,
                          .marks = begin.column > 0 ? std::string(start, ' ') + std::string(length, '~')
                                                    : std::string {} };
    }
    return formatMistake(mistake, useColor ? LineColors { &highlightColors } : LineColors {});
}

RichConsoleReport::RichConsoleReport()
{
    auto const* noColor = std::getenv("NO_COLOR");
    _useColor = core::platform::isTerminal(core::platform::standardError())
                && (noColor == nullptr || noColor[0] == '\0');
}

RichConsoleReport::RichConsoleReport(TTY const& tty): _tty(&tty)
{
    auto const* noColor = std::getenv("NO_COLOR");
    _useColor = tty.isStderrTerminal() && (noColor == nullptr || noColor[0] == '\0');
}

void RichConsoleReport::setSourceText(std::string_view source)
{
    _sourceText = source;
}

void RichConsoleReport::push_back(CoreVM::diagnostics::Message message)
{
    if (!isWarning(message.type))
        _errorCount++;

    // Fill in missing context snippet from source text if available.
    // The parser and IRGenerator don't always provide contextSnippet,
    // but we can extract the relevant line from the source text ourselves.
    if (!message.contextSnippet.has_value() && !_sourceText.empty() && message.sourceLocation.begin.line > 0)
    {
        // SourceLocation uses 1-based lines; extractSourceLine uses 0-based.
        auto const line =
            extractSourceLine(_sourceText, static_cast<int>(message.sourceLocation.begin.line) - 1);
        if (!line.empty())
            message.contextSnippet = line;
    }

    auto formatted = formatDiagnostic(message, _useColor) + '\n';
    if (_tty)
        _tty->writeToStderr(formatted);
    else
        std::cerr << formatted;
}

bool RichConsoleReport::containsFailures() const noexcept
{
    return _errorCount > 0;
}

// =================================================================================================
// BufferingConsoleReport
// =================================================================================================

BufferingConsoleReport::BufferingConsoleReport(): BufferingConsoleReport(ColorMode::Auto)
{
}

BufferingConsoleReport::BufferingConsoleReport(ColorMode colorMode)
{
    switch (colorMode)
    {
        case ColorMode::Enabled: _useColor = true; break;
        case ColorMode::Disabled: _useColor = false; break;
        case ColorMode::Auto: {
            auto const* noColor = std::getenv("NO_COLOR");
            _useColor = core::platform::isTerminal(core::platform::standardError())
                        && (noColor == nullptr || noColor[0] == '\0');
            break;
        }
    }
}

void BufferingConsoleReport::setSourceText(std::string_view source)
{
    _sourceText = source;
}

void BufferingConsoleReport::push_back(CoreVM::diagnostics::Message message)
{
    if (!isWarning(message.type))
        _errorCount++;

    // Fill in missing context snippet from source text if available.
    if (!message.contextSnippet.has_value() && !_sourceText.empty() && message.sourceLocation.begin.line > 0)
    {
        auto const line =
            extractSourceLine(_sourceText, static_cast<int>(message.sourceLocation.begin.line) - 1);
        if (!line.empty())
            message.contextSnippet = line;
    }

    _formattedMessages.push_back(formatDiagnostic(message, _useColor));
}

bool BufferingConsoleReport::containsFailures() const noexcept
{
    return _errorCount > 0;
}

std::vector<std::string> const& BufferingConsoleReport::formattedMessages() const noexcept
{
    return _formattedMessages;
}

bool BufferingConsoleReport::hasMessages() const noexcept
{
    return !_formattedMessages.empty();
}

} // namespace endo
