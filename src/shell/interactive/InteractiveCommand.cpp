// SPDX-License-Identifier: Apache-2.0
#include <shell/ShellIntegration.hpp>
#include <shell/TTY.hpp>
#include <shell/engine/ProcessHost.hpp>
#include <shell/interactive/InteractiveCommand.hpp>
#include <shell/interactive/InteractiveShell.hpp>
#include <shell/interactive/PromptSession.hpp>
#include <shell/interactive/TerminalInputLine.hpp>
#include <shell/ui/LineLanguage.hpp>

#include <core/Clock.hpp>
#include <core/platform/MachineId.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/SystemInfo.hpp>
#include <core/platform/UserPaths.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <cstdint>
#include <cstdlib>
#include <functional>
#include <optional>
#include <print>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <platform/SystemInformation.hpp>

namespace endo::interactive
{

namespace
{
    /// @return Gives a new number with each call, for the ids of ShellIntegration.
    std::function<std::uint64_t()> randomNumbers()
    {
        auto device = std::random_device {};
        auto seed = std::seed_seq { device(), device(), device(), device() };
        return [engine = std::mt19937_64 { seed }]() mutable {
            return engine();
        };
    }

    /// Stands in for the strict language until the session gives the prompt its names: a line is only text.
    class PlainLines final: public LineLanguage
    {
      public:
        [[nodiscard]] std::vector<core::tui::HighlightCategory> coloursOf(std::string_view text) override
        {
            // At least one for each grapheme cluster, and all are the same.
            return std::vector(text.size(), core::tui::HighlightCategory::Default);
        }

        [[nodiscard]] std::vector<LineMistake> mistakesIn(std::string const& /*text*/) override { return {}; }

        [[nodiscard]] bool isIncomplete(std::string const& /*text*/) override { return false; }

        [[nodiscard]] std::optional<std::string> describe(std::string const& /*text*/,
                                                          TextPlace /*place*/) override
        {
            return std::nullopt;
        }

        [[nodiscard]] bool canComplete() const override { return false; }

        [[nodiscard]] std::vector<core::tui::completer::CompletionItem> complete(
            std::string_view /*text*/, std::size_t /*cursor*/) override
        {
            return {};
        }

        [[nodiscard]] std::optional<std::string> suggest(std::string_view /*text*/,
                                                         std::size_t /*cursor*/) override
        {
            return std::nullopt;
        }

        [[nodiscard]] std::string wordBefore(std::string_view /*text*/, std::size_t /*cursor*/) override
        {
            return {};
        }

        [[nodiscard]] EditedLine inserted(std::string_view text,
                                          std::size_t cursor,
                                          std::string_view /*candidate*/) override
        {
            return { .text = std::string { text }, .cursor = cursor };
        }

        [[nodiscard]] std::set<std::string> const& builtinCommandNames() const override { return _noNames; }

        [[nodiscard]] std::vector<std::string> takeCompletionErrors() override { return {}; }

      private:
        std::set<std::string> _noNames;
    };
} // namespace

int runInteractive()
{
#if defined(_WIN32)
    auto& tty = WindowsTTY::instance();
#else
    auto& tty = RealTTY::instance();
#endif
    if (!tty.isTerminal())
    {
        std::println(stderr, "endo: interactive mode requires a terminal.");
        return EXIT_FAILURE;
    }

    auto const& files = core::platform::NativeFileSystem::instance();
    auto const variables = core::platform::nativeProcessEnvironment();
    auto const directory = core::platform::nativeWorkingDirectory();
    auto integration =
        ShellIntegration { tty,
                           *variables,
                           ShellIntegration::Identity {
                               .user = core::platform::userName(*variables).value_or(""),
                               .hostName = core::platform::cachedHostName(),
                               .machineId = core::platform::readMachineId(files),
                               .pid = static_cast<int>(platform::nativeSystemInformation().ownProcess()),
                           },
                           randomNumbers() };
    integration.setInteractive(true);

    // In this order: Ctrl-C before the other signals; the terminal, which init.endo can set up, before the
    // session.
    auto const catcher = engine::InterruptCatcher { engine::IgnoredInterrupt::IsCaught };
    auto language = PlainLines {};
    auto input = TerminalInputLine { { .language = language,
                                       .integration = integration,
                                       .environment = *variables,
                                       .workingDirectory = *directory,
                                       .files = files } };
    auto const session =
        PromptSession::create({ .tty = tty, .variables = *variables, .workingDirectory = *directory });
    if (!session)
    {
        std::println(stderr, "endo: {}", session.error());
        return EXIT_FAILURE;
    }
    return InteractiveShell {
        { .input = input,
          .session = **session,
          .integration = integration,
          .tty = tty,
          .clock = core::defaultSteadyClock() }
    }.run();
}

} // namespace endo::interactive
