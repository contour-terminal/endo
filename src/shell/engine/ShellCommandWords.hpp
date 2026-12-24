// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/completion/CompletionProvider.hpp>
#include <shell/completion/PathCommandIndex.hpp>
#include <shell/engine/Engine.hpp>
#include <shell/engine/StrictLineLanguage.hpp>
#include <shell/history/History.hpp>

#include <core/platform/FileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <platform/ProcessProvider.hpp>

namespace endo::engine
{

/// What a function that is registered for a command offers.
struct RegisteredAnswer
{
    std::vector<Completion> suggestions; ///< None if there is no such function, or if it failed.
    std::vector<std::string> errors;     ///< What went wrong, also in the files that register functions.
};

/// Asks the function that is registered for a command, see Engine::complete().
using RegisteredCompletion = std::function<RegisteredAnswer(
    std::string const& command, std::vector<std::string> const& arguments, std::string const& prefix)>;

/// Offers what the completers know about commands: programs, files, options and earlier lines. It tells
/// them what the place is, so they do not read the line for that. It also knows the variables of the
/// environment.
class ShellCommandWords final: public CommandWords
{
  public:
    /// @param environment Has the search path and the home directory; must outlive this object, as the
    /// others.
    /// @param workingDirectory The working directory.
    /// @param history The earlier lines.
    /// @param files The file system.
    /// @param registered Asks the functions of the user.
    ShellCommandWords(core::platform::ProcessEnvironment const& environment,
                      core::platform::WorkingDirectory const& workingDirectory,
                      History const& history,
                      core::platform::FileSystem const& files,
                      RegisteredCompletion registered);

    [[nodiscard]] std::vector<CompletionItem> complete(ide::CompletionSpot const& spot,
                                                       std::string_view text,
                                                       std::size_t cursor,
                                                       Purpose purpose) override;
    [[nodiscard]] std::optional<std::string> earlierLine(std::string_view text) override;

    [[nodiscard]] std::vector<std::string> takeErrors() override { return std::exchange(_errors, {}); }

    /// Finds what somebody probably meant, by the measure that the front end has for names. If the search
    /// path has very many files and completion has not read it yet, only built-in commands count.
    /// @param name A command that does not exist.
    /// @return The closest built-in command or program; empty if none is close.
    [[nodiscard]] std::string closestCommand(std::string_view name) const;

    /// Finds the folder that somebody probably meant, by the same measure for the first part of the path
    /// that does not exist.
    /// @param folder A folder that does not exist, as it was written.
    /// @return It with that part corrected; empty if no other name is close or that does not exist either.
    [[nodiscard]] std::string closestFolder(std::string_view folder) const;

  private:
    /// What a function of the user has offered.
    struct Offered
    {
        std::string command;                        ///< The command that it was asked for.
        std::vector<std::string> arguments;         ///< Its arguments.
        bool isOption = false;                      ///< Whether an option was asked for.
        std::vector<Completion> suggestions;        ///< What it offered.
        std::chrono::steady_clock::time_point time; ///< When.
    };

    /// @return What the function of the user offers for the place; none if there is no function.
    [[nodiscard]] std::vector<Completion> const& offeredFor(ide::CompletionSpot const& spot);

    /// @return Files, written so that none is an option or the home directory.
    [[nodiscard]] std::vector<CompletionItem> filesFor(CompletionContext const& context);

    /// @return The variables of the environment, with their values unless one looks like a secret.
    [[nodiscard]] std::vector<CompletionItem> variablesFor(ide::CompletionSpot const& spot) const;

    core::platform::ProcessEnvironment const& _environment;
    core::platform::WorkingDirectory const& _workingDirectory;
    core::platform::FileSystem const& _fileSystem;
    std::unique_ptr<ProcessProvider> _processes;                 ///< For the names of running programs.
    PathCommandIndex _programs;                                  ///< The programs in the search path.
    std::vector<std::unique_ptr<CompletionProvider>> _providers; ///< In the order in which they are asked.
    std::unique_ptr<CompletionProvider> _files;                  ///< Asked last.
    std::unique_ptr<CompletionProvider> _earlierLines;
    RegisteredCompletion _registered;
    std::optional<Offered> _offered; ///< The last answer, used again while a word is typed.
    std::vector<std::string> _errors;
};

} // namespace endo::engine
