// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file ProgramOutput.hpp
/// What a debugged program and its commands print, as events. They have no standard streams of endo: those
/// belong to the protocol that the debugger speaks.

#include <array>
#include <atomic>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#include <commands/Pipeline.hpp>
#include <debugger/DebugSession.hpp>
#include <platform/Pipe.hpp>
#include <runtime/Host.hpp>

namespace endo::debugger
{

/// Cuts a stream of bytes into valid UTF-8.
class TextDecoder
{
  public:
    /// @param bytes What comes next.
    /// @return It as text. A character that is not complete yet is kept for the next call; a byte that
    ///         belongs to none is replaced.
    [[nodiscard]] std::string decode(std::string_view bytes);

    /// @return What was kept, replaced, since nothing will complete it.
    [[nodiscard]] std::string finish();

  private:
    std::string _kept; ///< The start of a character.
};

/// The host of a debugged program, and the streams of its commands.
///
/// The program writes through write(), its commands through pipes, which a thread for each reads. Everything
/// goes to IDebugEvents one after the other, and so do the other events, which are told through here: what a
/// command wrote before something else happened is told before it.
class ProgramOutput final: public runtime::Host
{
  public:
    /// @param events Hears of it; must outlive this object.
    /// @return It; or why there are no pipes.
    [[nodiscard]] static std::expected<std::unique_ptr<ProgramOutput>, std::string> create(
        IDebugEvents& events);

    ProgramOutput(ProgramOutput const&) = delete;
    ProgramOutput(ProgramOutput&&) = delete;
    ProgramOutput& operator=(ProgramOutput const&) = delete;
    ProgramOutput& operator=(ProgramOutput&&) = delete;
    ~ProgramOutput() override;

    /// @return The streams for commands. Their input has ended already.
    [[nodiscard]] commands::StandardHandles streams() const noexcept;

    [[nodiscard]] platform::WriteResult write(runtime::Stream stream,
                                              std::string_view text) noexcept override;
    [[nodiscard]] platform::WriteResult flush() noexcept override;
    [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override;

    /// Tells that the program stopped.
    /// @param stop Why.
    void tell(Stop const& stop) noexcept;

    /// Tells that the program ended. What is printed afterwards, by commands in the background, is lost.
    /// @param end How.
    void tell(ProgramEnd const& end) noexcept;

    /// Tells something that the debugger says itself.
    /// @param text What, with its line break.
    void tell(std::string_view text) noexcept;

    /// Who asks for Ctrl-C.
    enum class Asking : uint8_t
    {
        Program,  ///< The program, which sees the wish to end once.
        Debugger, ///< Code that the debugger runs in between. It leaves the wish for the program.
    };

    /// Notes who asks from now on. On the thread of the program only.
    /// @param asking Who.
    void answerTo(Asking asking) noexcept { _asking = asking; }

    /// How a program is to end.
    enum class Ending : uint8_t
    {
        NotAsked,    ///< As it likes.
        WithCleanup, ///< As if Ctrl-C was pressed once.
        AtOnce,      ///< As if it was pressed again and again, whatever the program does then.
    };

    /// Has the program find Ctrl-C pressed. Any thread may call this.
    /// @param ending How it is to end. It does not go back to one that is earlier in the list.
    void interrupt(Ending ending) noexcept;

  private:
    /// One of the streams of commands.
    struct Channel
    {
        OutputKind kind {};                   ///< Which.
        std::unique_ptr<platform::Pipe> pipe; ///< Never null.
        TextDecoder decoder;                  ///< Of what comes out of it.
    };

    /// Holds the lock for something that has to be told. The threads that read pipes stand back for it: a
    /// command that writes without end would keep them busy, and a mutex promises nobody a turn.
    class Turn
    {
      public:
        /// @param output Whose lock to take; must outlive this object.
        explicit Turn(ProgramOutput& output);

      private:
        std::unique_lock<std::mutex> _lock;
    };

    ProgramOutput(IDebugEvents& events,
                  std::unique_ptr<platform::Pipe> input,
                  std::unique_ptr<platform::Pipe> output,
                  std::unique_ptr<platform::Pipe> errors);

    /// Tells what is in the pipes now. Only with the lock.
    void drain() noexcept;

    /// Starts the threads that read the pipes. Once, and not from the constructor: if one of them cannot be
    /// started, the destructor ends the other.
    void startPumps();

    /// Reads a pipe until the end of this object.
    void pump(Channel& channel) noexcept;

    IDebugEvents* _events;                  ///< Never null.
    std::unique_ptr<platform::Pipe> _input; ///< Only its reader is open.
    std::array<Channel, 2> _channels;       ///< Output and errors.
    std::mutex _mutex;                      ///< Lets one event out at a time, and guards the channels.
    std::atomic<uint32_t> _waiting = 0;     ///< How many wait for a Turn.
    bool _hasEnded = false;                 ///< Whether the end was told.
    std::atomic<Ending> _ending = Ending::NotAsked; ///< How the program is to end.
    bool _isPressSeen = false;         ///< Whether the program has seen the press for Ending::WithCleanup.
    Asking _asking = Asking::Program;  ///< Who asks for Ctrl-C.
    std::atomic<bool> _isOver = false; ///< Whether this object ends, and the threads with it.
    std::array<std::thread, 2> _pumps; ///< One for each channel.
};

} // namespace endo::debugger
