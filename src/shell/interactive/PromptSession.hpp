// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/engine/SessionFiles.hpp>
#include <shell/interactive/ShellSession.hpp>

#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

/// @file PromptSession.hpp
/// Runs what is entered at the prompt on Isoline.

namespace endo
{
class History;
class LineLanguage;
class ShellIntegration;
class TTY;
} // namespace endo

namespace endo::interactive
{

/// A session on Isoline with its commands and jobs, for a user who types. Needs an engine::InterruptCatcher
/// and an engine::HangUpCatcher.
class PromptSession final: public ShellSession
{
  public:
    /// Where the lines come from.
    enum class Use : uint8_t
    {
        Typed, ///< A user types them.
        Text,  ///< `endo -c`: no history, no files of the session, and no job can be stopped.
    };

    /// What it works with; all of it must outlive the session.
    struct Parts
    {
        TTY& tty;                                           ///< Where programs read and write.
        core::platform::ProcessEnvironment& variables;      ///< The environment variables.
        core::platform::WorkingDirectory& workingDirectory; ///< What `cd` changes.
        ShellIntegration& integration;                      ///< What tells the terminal variables.
        Use use = Use::Typed;                               ///< Where the lines come from.
        std::vector<std::string> arguments;                 ///< What programs see as `args`.
        engine::SessionPlaces places;                       ///< Where init.endo and the others are.
        std::filesystem::path trustFolder;                  ///< Has what the user has decided about configs.
        std::vector<std::filesystem::path> moduleFolders;   ///< For modules that every line can use.
        std::filesystem::path endoProgram; ///< Runs `.endo` and WebAssembly files; if empty, this program.
        /// Where the lines keep their values. Only tests use the other kind, to compare both.
        codegen::ValueMemory memory = codegen::ValueMemory::Counted;
    };

    /// @param parts What it works with.
    /// @return The session; or why programs cannot be run here.
    [[nodiscard]] static std::expected<std::unique_ptr<PromptSession>, std::string> create(
        Parts const& parts);

    PromptSession(PromptSession const&) = delete;
    PromptSession(PromptSession&&) = delete;
    PromptSession& operator=(PromptSession const&) = delete;
    PromptSession& operator=(PromptSession&&) = delete;
    ~PromptSession() override;

    /// @return What knows the language of the lines; lives as long as the session.
    [[nodiscard]] LineLanguage& language() noexcept;

    /// @return The earlier lines; live as long as the session.
    [[nodiscard]] History const& history() const noexcept;

    [[nodiscard]] std::optional<int> start() override;
    [[nodiscard]] PromptLook look() override;
    [[nodiscard]] std::vector<std::string> takeNews() override;
    void expectLine() override;
    void interruptLine() override;
    [[nodiscard]] Leaving askToLeave() override;
    [[nodiscard]] LineResult run(std::string const& line) override;
    PromptConfig setColorScheme(core::tui::ColorScheme scheme) override;
    [[nodiscard]] TerminalState terminal() const override;
    void end(TerminalState terminal) override;

  private:
    struct State;

    explicit PromptSession(std::unique_ptr<State> state) noexcept;

    std::unique_ptr<State> _state; ///< Never null.
};

} // namespace endo::interactive
