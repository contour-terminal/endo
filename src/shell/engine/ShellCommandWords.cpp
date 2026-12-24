// SPDX-License-Identifier: Apache-2.0
#include <shell/completion/BuiltinArgumentCompleter.hpp>
#include <shell/completion/BuiltinSpecs.hpp>
#include <shell/completion/CommandCompleter.hpp>
#include <shell/completion/CompletionAdapter.hpp>
#include <shell/completion/FileCompleter.hpp>
#include <shell/completion/HistoryCompleter.hpp>
#include <shell/engine/ShellCommandWords.hpp>

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <utility>

#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/check/ClosestName.hpp>

namespace endo::engine
{

using ide::CompletionPlace;

namespace
{
    /// How long an answer of a function of the user is used again.
    constexpr auto KeepsAnswer = std::chrono::seconds { 5 };
    /// How likely an answer of such a function is meant, before the word so far counts.
    constexpr auto RegisteredScore = 60;
    /// How many files in the search path may be read just to say what a command could have been.
    constexpr auto MostFilesToRead = std::size_t { 5000 };

    /// How likely a built-in command is meant: less than a name of the user, but more than a program.
    constexpr auto BuiltinCommandScore = 80;

    /// @return The commands that Endo implements itself.
    [[nodiscard]] std::vector<CompletionCandidate> builtinCommands()
    {
        return frontend::BuiltinCommands | std::views::transform([](auto const& builtin) {
                   return CompletionCandidate { .text = std::string { builtin.name },
                                                .displayText = std::string { builtin.name },
                                                .description = "built-in command",
                                                .detail = {},
                                                .kind = CompletionKind::Command };
               })
               | std::ranges::to<std::vector>();
    }

    /// @return The kind of the place as today's completers call it.
    [[nodiscard]] CompletionContextType typeOf(ide::CompletionSpot const& spot)
    {
        if (spot.place == CompletionPlace::Program)
            return CompletionContextAnalyzer::looksLikeFilePath(spot.prefix) ? CompletionContextType::FilePath
                                                                             : CompletionContextType::Command;
        if (spot.place == CompletionPlace::Path)
            return CompletionContextType::Redirect;
        if (spot.prefix.starts_with('-'))
            return CompletionContextType::Option;
        return CompletionContextAnalyzer::looksLikeFilePath(spot.prefix) ? CompletionContextType::FilePath
                                                                         : CompletionContextType::Argument;
    }
} // namespace

ShellCommandWords::ShellCommandWords(core::platform::ProcessEnvironment const& environment,
                                     core::platform::WorkingDirectory const& workingDirectory,
                                     History const& history,
                                     core::platform::FileSystem const& files,
                                     RegisteredCompletion registered):
    _processes { createNativeProcessProvider() },
    _programs { environment, files },
    _files { std::make_unique<FileCompleter>(environment, files) },
    _earlierLines { std::make_unique<HistoryCompleter>(history, environment, workingDirectory, files) },
    _registered { std::move(registered) }
{
    _providers.push_back(std::make_unique<CommandCompleter>(
        _programs, environment, history, builtinCommands(), BuiltinCommandScore));
    _providers.push_back(std::make_unique<BuiltinArgumentCompleter>());
    _providers.push_back(createCommandSpecCompleter(
        *_processes, _programs, environment, commands::Availability::StrictLanguage));
}

std::vector<CompletionItem> ShellCommandWords::complete(ide::CompletionSpot const& spot,
                                                        std::string_view text,
                                                        std::size_t cursor,
                                                        Purpose purpose)
{
    auto items = std::vector<CompletionItem> {};
    if (spot.place == CompletionPlace::Argument && purpose == Purpose::List)
    {
        auto shown = std::vector<CompletionCandidate> {};
        for (auto const& each: offeredFor(spot))
            shown.push_back({ .text = each.text,
                              .displayText = each.text,
                              .description = each.description,
                              .detail = each.detail,
                              .kind = CompletionKind::EnumValue });
        items = applyFuzzyScoring(shown, spot.prefix, RegisteredScore);
        if (!items.empty())
            return items;
    }

    // In quotes, a `~` is a file of that name, and not the home directory.
    auto const isTildeName = spot.prefix.starts_with('~') && !spot.written.starts_with('~');
    auto const context = CompletionContext {
        .type = typeOf(spot),
        .prefix = isTildeName ? "./" + spot.prefix : spot.prefix,
        .prefixStart = cursor - spot.written.size(),
        .cursorPosition = cursor,
        .command = spot.command.empty() ? std::nullopt : std::optional { spot.command },
        .fullInput = std::string { text },
    };
    for (auto const& provider: _providers)
    {
        if (!provider->canHandle(context.type))
            continue;
        auto more = provider->complete(context);
        if (!more.empty() && provider->isExclusiveFor(context))
            return more;
        std::ranges::move(more, std::back_inserter(items));
    }
    if (_files->canHandle(context.type))
        std::ranges::move(filesFor(context), std::back_inserter(items));
    return items;
}

std::vector<CompletionItem> ShellCommandWords::filesFor(CompletionContext const& context)
{
    auto items = _files->complete(context);
    for (auto& item: items)
        // Such a name would be an option, or the home directory.
        if (item.text.starts_with('-') || (item.text.starts_with('~') && !context.prefix.starts_with('~')))
            item.text.insert(0, "./");
    return items;
}

std::optional<std::string> ShellCommandWords::earlierLine(std::string_view text)
{
    auto const context = CompletionContext {
        .type = CompletionContextType::Command,
        .prefix = std::string { text },
        .prefixStart = 0,
        .cursorPosition = text.size(),
        .command = std::nullopt,
        .fullInput = std::string { text },
    };
    for (auto& item: _earlierLines->complete(context))
        if (item.text.starts_with(text) && item.text.size() > text.size())
            return std::move(item.text);
    return std::nullopt;
}

std::string ShellCommandWords::closestCommand(std::string_view name) const
{
    // The first of several equally close ones counts.
    auto closest = frontend::ClosestName { name };
    for (auto const& builtin: frontend::BuiltinCommands)
        closest.consider(builtin.name);
    for (auto const& [program, path]: _programs.entriesIfFast(MostFilesToRead))
        closest.consider(program);
    return closest.best();
}

std::vector<Completion> const& ShellCommandWords::offeredFor(ide::CompletionSpot const& spot)
{
    auto const now = std::chrono::steady_clock::now();
    auto const isOption = spot.prefix.starts_with('-');
    if (!_offered || _offered->command != spot.command || _offered->arguments != spot.arguments
        || _offered->isOption != isOption || now - _offered->time >= KeepsAnswer)
    {
        auto answer = _registered(spot.command, spot.arguments, spot.prefix);
        if (!answer.errors.empty())
            _errors = std::move(answer.errors);
        _offered = Offered { .command = spot.command,
                             .arguments = spot.arguments,
                             .isOption = isOption,
                             .suggestions = std::move(answer.suggestions),
                             .time = now };
    }
    return _offered->suggestions;
}

} // namespace endo::engine
