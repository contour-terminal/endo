// SPDX-License-Identifier: Apache-2.0
#include <csignal>

#include <sys/ioctl.h>

#include <termios.h>
#include <unistd.h>

#include <commands/NativeTerminal.hpp>

namespace endo::commands
{

namespace
{
    class PosixTerminalMode final: public TerminalMode
    {
      public:
        explicit PosixTerminalMode(termios const& settings) noexcept: _settings { settings } {}

        [[nodiscard]] termios const& settings() const noexcept { return _settings; }

      private:
        termios _settings;
    };

    class PosixJobTerminal final: public JobTerminal
    {
      public:
        explicit PosixJobTerminal(core::platform::NativeHandle terminal) noexcept: _terminal { terminal } {}

        [[nodiscard]] core::platform::NativeHandle handle() const override { return _terminal; }

        // If one of these fails, the terminal or the job is gone, and there is nothing to do about it.
        void giveTo(core::platform::ProcessId group) override { tcsetpgrp(_terminal, group); }

        void takeBack() override { tcsetpgrp(_terminal, getpgrp()); }

        [[nodiscard]] std::unique_ptr<TerminalMode> mode() const override
        {
            auto settings = termios {};
            if (tcgetattr(_terminal, &settings) != 0)
                return nullptr;
            return std::make_unique<PosixTerminalMode>(settings);
        }

        [[nodiscard]] bool readsLines() const override
        {
            auto settings = termios {};
            return tcgetattr(_terminal, &settings) == 0 && (settings.c_lflag & ICANON) != 0;
        }

        void setMode(TerminalMode const& mode) override
        {
            // At once: waiting for the output would take for ever after Ctrl-S.
            if (auto const* const own = dynamic_cast<PosixTerminalMode const*>(&mode))
                tcsetattr(_terminal, TCSANOW, &own->settings());
        }

      private:
        core::platform::NativeHandle _terminal;
    };
} // namespace

std::unique_ptr<JobTerminal> nativeJobTerminal(core::platform::NativeHandle terminal)
{
    // Fails also for a terminal that does not control this process, which could not be given away.
    if (tcgetpgrp(terminal) == -1)
        return nullptr;
    std::signal(SIGTTOU, SIG_IGN);
    return std::make_unique<PosixJobTerminal>(terminal);
}

TerminalProperties nativeTerminalProperties(core::platform::NativeHandle input,
                                            core::platform::NativeHandle output)
{
    auto properties = TerminalProperties { .inputIsTerminal = core::platform::isTerminal(input) };
    auto size = winsize {};
    if (ioctl(output, TIOCGWINSZ, &size) == 0)
    {
        properties.columns = size.ws_col;
        properties.rows = size.ws_row;
        properties.widthInPixels = size.ws_xpixel;
        properties.heightInPixels = size.ws_ypixel;
    }
    return properties;
}

} // namespace endo::commands
