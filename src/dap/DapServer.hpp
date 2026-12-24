// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <istream>
#include <memory>
#include <ostream>
#include <string_view>
#include <vector>

#include <dap/DapChannel.hpp>
#include <dap/DapTypes.hpp>
#include <debugger/DebugSession.hpp>
#include <nlohmann/json.hpp>

namespace endo::dap
{

/// Lets an editor debug one program, by the Debug Adapter Protocol.
///
/// The conversation: `initialize`, `launch`, then the event `initialized`, on which the client sends its
/// breakpoints and `configurationDone`. With that the program starts. Whoever goes away, with `disconnect` or
/// without a word, ends the program.
class DapServer final: private debugger::IDebugEvents
{
  public:
    /// @param input Where the messages of the client come from. Must outlive this object, as the others.
    /// @param output Where those for the client go. Nobody else may write to it.
    /// @param launcher Makes the program ready.
    /// @param moduleFolders LaunchOptions::moduleFolders of the program.
    DapServer(std::istream& input,
              std::ostream& output,
              debugger::IDebugLauncher& launcher,
              std::vector<std::filesystem::path> moduleFolders = {});

    /// Answers the client until it goes. Then the program has ended, too.
    void run();

  private:
    /// Answers a request.
    using Handler = void (DapServer::*)(Request const& request, nlohmann::json const& arguments);

    /// What must have happened before a request.
    enum class Needs : uint8_t
    {
        Nothing,
        Initialize, ///< `initialize`.
        Program,    ///< A successful `launch`.
    };

    /// A request that the server knows.
    struct Command
    {
        std::string_view name; ///< Its name in the protocol.
        Needs needs {};        ///< When it can come.
        Handler handler {};    ///< Answers it.
    };

    /// Whether more is to be expected from the client.
    enum class Conversation : uint8_t
    {
        GoesOn,
        IsOver,
    };

    static std::vector<Command> const& commands();

    void answer(nlohmann::json const& message);

    void initialize(Request const& request, nlohmann::json const& arguments);
    void launch(Request const& request, nlohmann::json const& arguments);
    void configurationDone(Request const& request, nlohmann::json const& arguments);
    void setBreakpoints(Request const& request, nlohmann::json const& arguments);
    void setNoBreakpoints(Request const& request, nlohmann::json const& arguments);
    void resume(Request const& request, nlohmann::json const& arguments);
    void pause(Request const& request, nlohmann::json const& arguments);
    void threads(Request const& request, nlohmann::json const& arguments);
    void stackTrace(Request const& request, nlohmann::json const& arguments);
    void scopes(Request const& request, nlohmann::json const& arguments);
    void variables(Request const& request, nlohmann::json const& arguments);
    void terminate(Request const& request, nlohmann::json const& arguments);
    void disconnect(Request const& request, nlohmann::json const& arguments);
    void evaluate(Request const& request, nlohmann::json const& arguments);
    void attach(Request const& request, nlohmann::json const& arguments);

    /// Sets those breakpoints of a file that can be set.
    /// @return One answer for each that is wanted.
    [[nodiscard]] std::vector<Breakpoint> breakpointsFor(SetBreakpointsArguments const& wanted);

    // The events of the program, on its thread.
    void onStopped(debugger::Stop const& stop) noexcept override;
    void onOutput(debugger::OutputKind kind, std::string_view text) noexcept override;
    void onEnded(debugger::ProgramEnd const& end) noexcept override;

    std::istream* _input; ///< Never null.
    DapChannel _channel;
    debugger::IDebugLauncher* _launcher; ///< Never null.
    std::vector<std::filesystem::path> _moduleFolders;
    InitializeArguments _client;
    bool _isInitialized = false;
    bool _isDebugging = true; ///< Whether the program can stop; not with `noDebug`.
    Conversation _conversation = Conversation::GoesOn;
    /// The last member: its program can still tell something until it is destroyed.
    std::unique_ptr<debugger::IDebugSession> _session;
};

} // namespace endo::dap
