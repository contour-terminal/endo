// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file System.hpp
/// The system that programs run on.

#include <core/platform/Clock.hpp>
#include <core/platform/FileSystem.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/tui/ClipboardWriter.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <commands/Context.hpp>
#include <commands/Pipeline.hpp>
#include <platform/Process.hpp>
#include <platform/ProcessProvider.hpp>
#include <runtime/Host.hpp>
#include <runtime/Session.hpp>
#include <runtime/ShellProperties.hpp>
#include <runtime/ValueDisplay.hpp>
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
        core::platform::ProcessEnvironment& variables; ///< The environment variables.
        core::platform::WorkingDirectory& directory;   ///< The working directory.
        commands::TerminalProperties terminal;         ///< The terminal.
        commands::StandardHandles standard;            ///< What commands read and write.
        std::filesystem::path endoProgram;             ///< Runs `.endo` and WebAssembly files.
        runtime::natives::Colors colors = runtime::natives::Colors::No; ///< Whether to print with colors.
        platform::ProcessManager& processes = nativeProcesses();        ///< Starts programs.
        /// In which process group it starts them.
        commands::ProgramGroup programGroup = commands::ProgramGroup::Shared;
        /// The files; those of redirects are always those of this computer.
        core::platform::FileSystem& files = core::platform::NativeFileSystem::instance();
        /// Describes entries of directories; null for those of this computer.
        runtime::natives::EntryReader const* entries = nullptr;
        platform::ProcessProvider const* processList = nullptr; ///< What runs; null for this computer.
        /// Sends signals; null for this computer. To be set along with `processList`: the numbers of invented
        /// processes can be those of real ones.
        runtime::natives::ProcessControl* control = nullptr;
        /// What the system does its own way.
        runtime::natives::SystemConventions conventions = runtime::natives::nativeSystemConventions();
        std::vector<std::string> arguments; ///< What the program sees as `args`.
        /// Makes what copies to the clipboard, to the controlling terminal unless another is given. Each
        /// command gets its own, since it cannot be shared.
        std::function<core::tui::ClipboardWriter()> makeClipboard = [] {
            return core::tui::ClipboardWriter { core::tui::openControllingTerminal,
                                                core::platform::defaultSteadyClock() };
        };
        /// Languages that commands highlight beside those that core::tui knows. Their names must be new to
        /// it.
        std::vector<core::tui::LanguageDefinition> languages;
    };

    /// @param surroundings What differs between those who run programs.
    /// @param connections The servers of the program; those of the first thread for another one of it.
    explicit System(Surroundings surroundings,
                    std::shared_ptr<runtime::natives::Connections> connections =
                        std::make_shared<runtime::natives::NetConnections>());

    System(System const&) = delete;
    System(System&&) = delete;
    System& operator=(System const&) = delete;
    System& operator=(System&&) = delete;
    ~System() = default;

    /// Creates a session that works with this system. The process ignores closed pipes from then on, see
    /// commands::ignoreClosedPipes().
    /// @param host Where its programs write; must outlive the session, as this object must.
    /// @param display Shows the values of a prompt; must outlive the session. Without it, they are printed as
    ///                text.
    /// @param properties The properties of the shell; must outlive the session. Without them, programs that
    ///                   use one are faulty.
    /// @param debugger Stops the programs; must outlive the session. With it they run much slower.
    /// @return The session; or why programs cannot be run here.
    [[nodiscard]] std::expected<runtime::Session, std::string> createSession(
        runtime::Host& host,
        runtime::ValueDisplay* display = nullptr,
        runtime::ShellProperties* properties = nullptr,
        isoline::debug::Debugger* debugger = nullptr);

    /// Creates a session for another thread. It has a system of its own with the same surroundings, so that
    /// it shares only what is made for that: the environment variables, the working directory and the like.
    /// @param host Where it writes.
    /// @return The session; or why there is none.
    [[nodiscard]] std::expected<runtime::ThreadSession, std::string> createThreadSession(
        runtime::Host& host) const;

    /// @return The languages that commands highlight.
    [[nodiscard]] core::tui::SyntaxHighlighterRegistry const& highlighters() const noexcept
    {
        return _highlighters;
    }

    /// @return What a session needs to run commands. It refers to this object. The process has to ignore
    /// closed
    ///         pipes, see commands::ignoreClosedPipes().
    [[nodiscard]] commands::Services services();

    /// @return The native functions of a session.
    [[nodiscard]] runtime::natives::Library& library() noexcept { return _library; }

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

    [[nodiscard]] platform::ProcessProvider const& processList() const noexcept;

    Surroundings _surroundings;
    std::unique_ptr<platform::ProcessProvider> _processList;
    core::tui::SyntaxHighlighterRegistry _highlighters;
    std::unique_ptr<runtime::natives::EntryReader> _entries;
    std::unique_ptr<runtime::natives::ProcessControl> _control;
    Downloader _downloader;
    runtime::natives::NetRequestServer _server;
    std::shared_ptr<runtime::natives::Connections> _connections; ///< Never null.
    runtime::natives::ThreadPauser _pauser;
    runtime::natives::Library _library; ///< Refers to the members before it.
};

} // namespace endo::program
