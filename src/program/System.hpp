// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file System.hpp
/// The system that programs run on.

#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <commands/Context.hpp>
#include <commands/Pipeline.hpp>
#include <platform/Process.hpp>
#include <platform/ProcessProvider.hpp>
#include <runtime/Host.hpp>
#include <runtime/Session.hpp>
#include <runtime/natives/Library.hpp>

namespace endo::program
{

/// @return What starts programs and opens files on this computer.
[[nodiscard]] platform::ProcessManager& nativeProcesses();

/// Gives the library and the commands of a session the files, processes and network of this computer. Both
/// work with the same environment variables and the same working directory, so `Env.set` counts for programs,
/// and `cd` for files.
class System
{
  public:
    /// What differs between those who run programs. What is referred to must outlive the system.
    struct Surroundings
    {
        core::platform::ProcessEnvironment& variables;                  ///< The environment variables.
        core::platform::WorkingDirectory& directory;                    ///< The working directory.
        commands::TerminalProperties terminal;                          ///< The terminal.
        commands::StandardHandles standard;                             ///< What commands read and write.
        std::filesystem::path endoProgram;                              ///< Runs `.endo` files.
        runtime::natives::Colors colors = runtime::natives::Colors::No; ///< Whether to print with colors.
        std::vector<std::string> arguments;                             ///< What the program sees as `args`.
        /// Languages that commands highlight beside those that core::tui knows. Their names must be new to
        /// it.
        std::vector<core::tui::LanguageDefinition> languages;
    };

    /// @param surroundings What differs between those who run programs.
    explicit System(Surroundings surroundings);

    System(System const&) = delete;
    System(System&&) = delete;
    System& operator=(System const&) = delete;
    System& operator=(System&&) = delete;
    ~System() = default;

    /// Creates a session that works with this system. The process ignores closed pipes from then on, see
    /// commands::ignoreClosedPipes().
    /// @param host Where its programs write; must outlive the session, as this object must.
    /// @return The session; or why programs cannot be run here.
    [[nodiscard]] std::expected<runtime::Session, std::string> createSession(runtime::Host& host);

  private:
    /// Gets files from the network. libcurl is only set up for a program that does this.
    class Downloader final: public runtime::natives::Downloader
    {
      public:
        [[nodiscard]] std::expected<int64_t, std::string> download(
            std::string const& url,
            std::filesystem::path const& file,
            runtime::natives::StopQuestion const& stop) override;
    };

    [[nodiscard]] commands::Services services();

    Surroundings _surroundings;
    std::unique_ptr<platform::ProcessProvider> _processList;
    core::tui::SyntaxHighlighterRegistry _highlighters;
    std::unique_ptr<runtime::natives::EntryReader> _entries;
    std::unique_ptr<runtime::natives::ProcessControl> _control;
    Downloader _downloader;
    runtime::natives::NetRequestServer _server;
    runtime::natives::ThreadPauser _pauser;
    runtime::natives::Library _library; ///< Refers to the members before it.
};

} // namespace endo::program
