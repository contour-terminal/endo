// SPDX-License-Identifier: Apache-2.0
#include <core/platform/Types.hpp>

#include <algorithm>
#include <array>
#include <csignal>
#include <tuple>
#include <utility>

#include <fcntl.h>

#include <platform/Pipe.hpp>
#include <platform/Process.hpp>
#include <platform/Streams.hpp>
#include <verifier/Messages.hpp>
#include <verifier/SolverProcess.hpp>

namespace endo::verifier
{

namespace
{
#if defined(_WIN32)
    constexpr auto NullDevice = "NUL";
    constexpr auto PipeFlags = 0U;
    constexpr auto KillSignal = 9;

    [[nodiscard]] platform::ProcessManager& processes()
    {
        return platform::WindowsProcessManager::instance();
    }
#else
    constexpr auto NullDevice = "/dev/null";
    // No other program that is started meanwhile may keep them open.
    constexpr auto PipeFlags = static_cast<unsigned>(O_CLOEXEC);
    constexpr auto KillSignal = SIGKILL;

    [[nodiscard]] platform::ProcessManager& processes()
    {
        return platform::PosixProcessManager::instance();
    }
#endif

    class NativeSolverProcess final: public SolverProcess
    {
      public:
        /// @param process The running process.
        /// @param questions The pipe to it.
        /// @param answers The pipe from it.
        NativeSolverProcess(core::platform::ProcessId process,
                            std::unique_ptr<platform::Pipe> questions,
                            std::unique_ptr<platform::Pipe> answers):
            _process { process }, _questions { std::move(questions) }, _answers { std::move(answers) }
        {
        }

        NativeSolverProcess(NativeSolverProcess const&) = delete;
        NativeSolverProcess(NativeSolverProcess&&) = delete;
        NativeSolverProcess& operator=(NativeSolverProcess const&) = delete;
        NativeSolverProcess& operator=(NativeSolverProcess&&) = delete;

        ~NativeSolverProcess() override
        {
            // It has nothing to tidy up, and may be in the middle of a long computation.
            std::ignore = processes().sendSignal(_process, KillSignal);
            std::ignore = processes().wait(_process);
        }

        [[nodiscard]] std::expected<void, Silence> send(std::string_view text) override
        {
            if (platform::writeAllUnsignalled(_questions->writer(), messageOf(text))
                != platform::WriteResult::Complete)
                return std::unexpected(Silence::Ended);
            return {};
        }

        [[nodiscard]] std::expected<std::string, Silence> receive(std::chrono::milliseconds limit) override
        {
            using Clock = std::chrono::steady_clock;
            auto const deadline = Clock::now() + limit;
            auto bytes = std::array<char, 4096> {};
            while (true)
            {
                if (auto text = _reader.next())
                    return *std::move(text);
                if (_reader.isBroken())
                    return std::unexpected(Silence::Ended);
                auto const left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
                switch (platform::waitForInput(_answers->reader(),
                                               std::max(left, std::chrono::milliseconds { 0 })))
                {
                    case platform::InputState::Waiting:
                        if (Clock::now() >= deadline)
                            return std::unexpected(Silence::TooLate);
                        continue;
                    case platform::InputState::Failed: return std::unexpected(Silence::Ended);
                    case platform::InputState::Ready: break;
                }
                // It is ready, so there is something, or the end.
                auto const count = platform::readAvailable(_answers->reader(), bytes);
                if (count == 0)
                    return std::unexpected(Silence::Ended);
                _reader.add({ bytes.data(), count });
            }
        }

      private:
        core::platform::ProcessId _process;
        std::unique_ptr<platform::Pipe> _questions;
        std::unique_ptr<platform::Pipe> _answers;
        MessageReader _reader;
    };
} // namespace

std::unique_ptr<SolverProcess> startSolverProcess(std::filesystem::path const& program,
                                                  std::vector<std::string> arguments)
{
    auto questions = platform::createPipe(PipeFlags);
    auto answers = platform::createPipe(PipeFlags);
    // What a library writes before it crashes is of no use to anybody who asks for a proof.
    auto const errors = processes().openFile(NullDevice, O_WRONLY);
    if (!questions || !answers || !errors)
    {
        if (errors)
            processes().closeHandle(*errors);
        return nullptr;
    }
    auto config = platform::SpawnConfig {};
    config.program = program;
    config.arguments = std::move(arguments);
    config.stdinFd = (*questions)->reader();
    config.stdoutFd = (*answers)->writer();
    config.stderrFd = *errors;
    auto const process = processes().spawn(config);
    processes().closeHandle(*errors);
    if (!process)
        return nullptr;
    // Otherwise neither side would notice the end of the other.
    (*questions)->closeReader();
    (*answers)->closeWriter();
    return std::make_unique<NativeSolverProcess>(*process, *std::move(questions), *std::move(answers));
}

} // namespace endo::verifier
