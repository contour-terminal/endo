// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <csignal>

#include <platform/Signals.hpp>

namespace endo::platform
{

std::span<NamedSignal const> namedSignals()
{
    static auto const signals = [] {
        auto rows = std::to_array<NamedSignal>({
#if defined(_WIN32)
            // Windows has only some of them. The others get the numbers of Linux.
            { .number = 1, .name = "HUP" },
            { .number = 2, .name = "INT" },
            { .number = 3, .name = "QUIT" },
            { .number = 4, .name = "ILL" },
            { .number = 5, .name = "TRAP" },
            { .number = 6, .name = "ABRT" },
            { .number = 7, .name = "BUS" },
            { .number = 8, .name = "FPE" },
            { .number = 9, .name = "KILL" },
            { .number = 10, .name = "USR1" },
            { .number = 11, .name = "SEGV" },
            { .number = 12, .name = "USR2" },
            { .number = 13, .name = "PIPE" },
            { .number = 14, .name = "ALRM" },
            { .number = 15, .name = "TERM" },
#else
            { .number = SIGHUP, .name = "HUP" },
            { .number = SIGINT, .name = "INT" },
            { .number = SIGQUIT, .name = "QUIT" },
            { .number = SIGILL, .name = "ILL" },
            { .number = SIGTRAP, .name = "TRAP" },
            { .number = SIGABRT, .name = "ABRT" },
            { .number = SIGBUS, .name = "BUS" },
            { .number = SIGFPE, .name = "FPE" },
            { .number = SIGKILL, .name = "KILL" },
            { .number = SIGUSR1, .name = "USR1" },
            { .number = SIGSEGV, .name = "SEGV" },
            { .number = SIGUSR2, .name = "USR2" },
            { .number = SIGPIPE, .name = "PIPE" },
            { .number = SIGALRM, .name = "ALRM" },
            { .number = SIGTERM, .name = "TERM" },
            // These stop a program, let it go on, or only tell it something. Windows has none of them.
            { .number = SIGCONT, .name = "CONT" },
            { .number = SIGSTOP, .name = "STOP" },
            { .number = SIGTSTP, .name = "TSTP" },
            { .number = SIGTTIN, .name = "TTIN" },
            { .number = SIGTTOU, .name = "TTOU" },
            { .number = SIGCHLD, .name = "CHLD" },
            { .number = SIGWINCH, .name = "WINCH" },
            { .number = SIGURG, .name = "URG" },
#endif
        });
        std::ranges::sort(rows, {}, &NamedSignal::number);
        return rows;
    }();
    return signals;
}

std::optional<int> signalNumber(std::string_view name)
{
    if (name.starts_with("SIG"))
        name.remove_prefix(3);
    auto const signals = namedSignals();
    auto const row = std::ranges::find(signals, name, &NamedSignal::name);
    return row != signals.end() ? std::optional { row->number } : std::nullopt;
}

} // namespace endo::platform
