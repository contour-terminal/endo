// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file TerminalDisplay.hpp
/// Shows values and mistakes of the prompt as the shell does.

#include <shell/TTY.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/output/MistakeFormatter.hpp>
#include <shell/output/TableOutput.hpp>

#include <core/tui/GenericSyntaxHighlighter.hpp>

#include <functional>
#include <string>
#include <string_view>

#include <frontend/Diagnostic.hpp>
#include <platform/Streams.hpp>
#include <platform/SystemInformation.hpp>
#include <runtime/Host.hpp>
#include <runtime/ValueDisplay.hpp>

namespace endo::engine
{

/// Shows the values of bare expressions: tables with borders, colors and links, rendered Markdown; or all of
/// it plain if the output is no terminal.
class TerminalDisplay final: public runtime::ValueDisplay
{
  public:
    /// @param tty Where to write to; must outlive this object.
    /// @param highlighters The languages of code in Markdown; must outlive this object.
    /// @param settings Asked for each table, since programs can change what it returns. Must not throw.
    /// @param system Knows the time zone; must outlive this object.
    TerminalDisplay(TTY const& tty,
                    core::tui::SyntaxHighlighterRegistry const& highlighters,
                    std::function<ListingSettings()> settings,
                    platform::SystemInformation const& system = platform::nativeSystemInformation());

    [[nodiscard]] platform::WriteResult table(runtime::Table const& table) noexcept override;
    [[nodiscard]] int64_t zoneOffset(int64_t epoch) noexcept override;
    [[nodiscard]] platform::WriteResult markdown(std::string_view content) noexcept override;
    [[nodiscard]] platform::WriteResult text(std::string_view text) noexcept override;

  private:
    TTY const* _tty;                                           ///< Never null.
    core::tui::SyntaxHighlighterRegistry const* _highlighters; ///< Never null.
    std::function<ListingSettings()> _settings;
    platform::SystemInformation const* _system; ///< Never null.
};

/// Shows mistakes with the line of the source and a mark.
class TerminalMessages final: public PromptMessages
{
  public:
    /// @param host Writes to standard error, after all output that came before; must outlive this object.
    /// @param colors Colors the lines of the source. Empty if standard error shall have no colors.
    TerminalMessages(runtime::Host& host, LineColors colors);

    void show(frontend::Diagnostic const& diagnostic, std::string_view source) override;
    void show(std::string_view text) override;

  private:
    /// Writes a text that is already clean.
    void write(std::string const& text);

    runtime::Host* _host; ///< Never null.
    LineColors _colors;
};

} // namespace endo::engine
