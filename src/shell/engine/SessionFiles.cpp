// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/SessionFiles.hpp>
#include <shell/engine/SlowNotice.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <format>
#include <iterator>
#include <ranges>
#include <tuple>
#include <utility>
#include <vector>

#include <commands/PromptCommands.hpp>
#include <commands/SystemText.hpp>
#include <commands/Table.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/Utf8.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/Modules.hpp>
#include <platform/ProgramSearch.hpp>

namespace endo::engine
{

using commands::CommandError;
using frontend::Layer;
using frontend::PartEnd;
using frontend::SessionFile;

namespace
{
    /// How many names are shown that hide nothing.
    constexpr auto MostNames = std::size_t { 40 };

    constexpr auto CompleterExtension = std::string_view { ".endo" };

    /// @return A name or path for people, on one line. Whoever made it can be a stranger, so as in
    ///         frontend::printable() nothing in it steers the terminal, and there is a placeholder also for a
    ///         tab, for what separates lines, and for characters that show nothing: names that differ look
    ///         different. All names and paths that dirconfig shows come from here.
    [[nodiscard]] std::string shown(std::string_view text)
    {
        auto const printable = frontend::printable(text, frontend::Tabs::Replace);
        auto rest = std::string_view { printable };
        auto result = std::string {};
        while (!rest.empty())
        {
            auto const [character, length] = frontend::firstCharacterOf(rest);
            auto const isHidden = frontend::lookOf(character) == frontend::CharacterLook::Invisible;
            result += isHidden ? "\uFFFD" : rest.substr(0, length);
            rest.remove_prefix(length);
        }
        return result;
    }

    /// @return A path in quotes, so that everybody sees where it begins and ends, however many blanks it has.
    ///         A quote in it is not shown as one.
    [[nodiscard]] std::string inQuotes(std::string_view path)
    {
        auto result = std::string { "'" };
        for (auto const character: shown(path))
            result += character == '\'' ? std::string_view { "\uFFFD" } : std::string_view { &character, 1 };
        return result + '\'';
    }

    [[nodiscard]] std::string inQuotes(std::filesystem::path const& path)
    {
        return inQuotes(std::string_view { commands::fromSystemPath(path) });
    }

    /// @return A text of several lines from somewhere else, each indented. It can quote the path of a
    ///         stranger, with a line feed in it, so no line of it may look like one of endo.
    [[nodiscard]] std::string indented(std::string_view text)
    {
        auto result = std::string {};
        for (auto const line: text | std::views::split('\n'))
            result += std::format("\n  {}", frontend::printable(std::string_view { line }));
        return result;
    }

    [[nodiscard]] std::unexpected<CommandError> mistake(std::string text)
    {
        return std::unexpected { CommandError { .code = EXIT_FAILURE, .message = std::move(text) } };
    }

    /// @return What to do to allow a config. The folder is named only if it can be copied as it is, since
    /// its name can be made by somebody else.
    [[nodiscard]] std::string howToAllow(std::filesystem::path const& config)
    {
        constexpr auto Harmless = std::string_view { "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
                                                     "0123456789/._-:\\" };
        auto const folder = shown(std::string_view { commands::fromSystemPath(config.parent_path()) });
        if (folder.find_first_not_of(Harmless) == std::string::npos)
            return std::format("read it first, then run 'dirconfig allow {}'", folder);
        return "read it first, then run 'dirconfig allow' in its folder";
    }

    /// What a definition is, for people.
    struct KindText
    {
        frontend::DefinedKind kind;
        std::string_view text; ///< Empty if the type says it.
        bool canHideCommand;   ///< Whether a word at the prompt means it.
    };

    constexpr auto KindTexts = std::array {
        KindText { .kind = frontend::DefinedKind::Function, .text = "function", .canHideCommand = true },
        KindText { .kind = frontend::DefinedKind::Value, .text = "", .canHideCommand = true },
        KindText { .kind = frontend::DefinedKind::Property, .text = "property", .canHideCommand = true },
        KindText { .kind = frontend::DefinedKind::Type, .text = "type", .canHideCommand = false },
        KindText { .kind = frontend::DefinedKind::Module, .text = "module", .canHideCommand = false },
        KindText { .kind = frontend::DefinedKind::EnvironmentVariable,
                   .text = "environment variable",
                   .canHideCommand = false },
    };

    [[nodiscard]] KindText const& textOf(frontend::DefinedKind kind)
    {
        for (auto const& row: KindTexts)
            if (row.kind == kind)
                return row;
        std::unreachable();
    }

    /// When the user is told that `init.endo` still runs.
    constexpr auto SlowStart = std::chrono::seconds { 2 };

    /// Said with each question about the trust, whatever the config defines: its names do not tell what it
    /// does, and the hash covers only what it is made of.
    constexpr std::string_view WhatItCanDo = "it runs commands, and can change variables and settings of the "
                                             "shell; the programs that it runs are not checked";

    /// Refuses `source` while code of a config runs: the hash does not cover what it would run, and its names
    /// would stay when the config is left.
    class SourceRefused
    {
      public:
        explicit SourceRefused(SourceRequests& requests): _requests { &requests }
        {
            requests.setRefusal("a directory config cannot use it; 'import' can be used instead");
        }

        ~SourceRefused() { _requests->setRefusal(std::nullopt); }

        SourceRefused(SourceRefused const&) = delete;
        SourceRefused(SourceRefused&&) = delete;
        SourceRefused& operator=(SourceRefused const&) = delete;
        SourceRefused& operator=(SourceRefused&&) = delete;

      private:
        SourceRequests* _requests;
    };

    /// Sets a flag, and puts it back at the end.
    class ScopedFlag
    {
      public:
        explicit ScopedFlag(bool& flag): _flag { &flag }, _before { std::exchange(flag, true) } {}

        ~ScopedFlag() { *_flag = _before; }

        ScopedFlag(ScopedFlag const&) = delete;
        ScopedFlag(ScopedFlag&&) = delete;
        ScopedFlag& operator=(ScopedFlag const&) = delete;
        ScopedFlag& operator=(ScopedFlag&&) = delete;

      private:
        bool* _flag;
        bool _before;
    };
} // namespace

bool isCommand(std::string_view name,
               core::Environment const& environment,
               core::platform::FileSystem const& files)
{
    // On a disk that does not tell `W` from `w`, a search for one finds the other.
    auto const hasThisName = [&](std::filesystem::path const& program) {
        auto const entries = files.listDirectory(program.parent_path());
        return !entries || std::ranges::any_of(*entries, [&](auto const& entry) {
            auto const file = commands::fromSystemPath(entry.path.filename());
            // On Windows, `w` can be `w.exe`.
            return file == name
                   || (file.starts_with(name) && file.substr(name.size()).starts_with('.')
                       && commands::fromSystemPath(program.filename()) != name);
        });
    };
    return commands::findCommand(name) != nullptr || commands::isPromptCommand(name)
           || frontend::Catalogue::builtIn().findFunction(name) != nullptr
           || std::ranges::any_of(platform::searchPath(environment, files, name, platform::SearchExtent::All),
                                  hasThisName);
}

SessionFiles::SessionFiles(Parts parts, SessionPlaces places):
    _parts { std::move(parts) }, _places { std::move(places) }
{
}

void SessionFiles::say(std::string_view text)
{
    _parts.messages.show(text);
}

void SessionFiles::keepingExitCode(std::function<void()> const& run)
{
    auto const before = _parts.engine.lastExitCode();
    auto const running = ScopedFlag { _isRunningFiles };
    run();
    _parts.engine.setLastExitCode(before);
}

std::optional<int> SessionFiles::start(PromptLines& lines)
{
    auto shellExit = std::optional<int> {};
    keepingExitCode([&] {
        if (!_places.initFile)
            return;
        auto const& path = *_places.initFile;
        if (!_parts.files.exists(path))
        {
            // Such as one whose target has moved. Without the file, all is as it should be.
            if (_parts.files.isSymlink(path))
                say(std::format("endo: init.endo does not run: {} is a link that leads to no file",
                                inQuotes(path)));
            return;
        }
        if (_parts.files.isDirectory(path))
        {
            say(std::format("endo: init.endo does not run: {} is a folder", inQuotes(path)));
            return;
        }
        auto const result = [&] {
            auto notice = std::optional<SlowNotice> {};
            if (_parts.tellSlowStart)
                notice.emplace(SlowStart, _parts.tellSlowStart);
            return runTrusted(lines, path, SessionFile::Init);
        }();
        if (!result)
            return;
        shellExit = result->shellExit;
        if (!result->stop)
        {
            if (result->status == frontend::InputStatus::Ready && result->exitCode != EXIT_SUCCESS
                && !shellExit)
                say("endo: init.endo did not run to its end");
            return;
        }
        auto const& skipped = result->stop->skipped;
        say(std::format("endo: {}{}{}",
                        describeStop("init.endo", *result->stop),
                        skipped ? "; " : "",
                        skipped ? describeSkipped(*skipped) : ""));
        if (skipped && result->stop->cause == StopCause::Failure)
            say("endo: to go on after a failure, write ignore (& cmd), or try … with");
    });
    if (shellExit)
        return shellExit;
    auto result = PromptLines::Result {};
    follow(lines, result);
    return result.shellExit;
}

void SessionFiles::needCompleters(PromptLines& lines, std::string_view command)
{
    keepingExitCode([&] {
        // No file is named like a path.
        auto const isName = !command.empty() && command.find_first_of("/\\") == std::string_view::npos;
        auto const file = isName ? commands::toSystemPath(std::string { command }.append(CompleterExtension))
                                 : std::optional<std::filesystem::path> {};
        if (file && runCompleterOf(lines, _places.completerFolders, *file))
            return;
        if (_parts.engine.completes(command))
            return;
        if (!_haveOwnCompletersRun)
            runOwnCompleters(lines);
        if (file && _haveOwnCompletersRun && !_parts.engine.completes(command))
            runCompleterOf(lines, _places.shippedCompleterFolders, *file);
    });
}

bool SessionFiles::runCompleterOf(PromptLines& lines,
                                  std::span<std::filesystem::path const> folders,
                                  std::filesystem::path const& name)
{
    // A module is only for the completers that import it.
    auto const found = std::ranges::find_if(folders, [&](std::filesystem::path const& folder) {
        return _parts.files.isRegularFile(folder / name)
               && frontend::fileKindOf(folder / name) != typedtree::FileKind::Module;
    });
    if (found == folders.end())
        return false;
    runCompleter(lines, *found / name);
    return true;
}

void SessionFiles::runOwnCompleters(PromptLines& lines)
{
    for (auto const& folder: _places.completerFolders)
    {
        auto entries = _parts.files.listDirectory(folder);
        if (!entries)
            continue;
        std::ranges::sort(*entries, {}, &core::platform::FileSystem::DirectoryEntry::path);
        for (auto const& entry: *entries)
            if (entry.isRegularFile && entry.path.extension() == CompleterExtension
                && frontend::fileKindOf(entry.path) != typedtree::FileKind::Module
                && runCompleter(lines, entry.path) == PartEnd::Stopped)
                return;
    }
    _haveOwnCompletersRun = true;
}

PartEnd SessionFiles::runCompleter(PromptLines& lines, std::filesystem::path const& path)
{
    if (_completers.contains(path.filename()))
        return PartEnd::Succeeded;
    auto const result = runTrusted(lines, path, SessionFile::Completer);
    // Ctrl-C is meant for the completion as a whole. `exit` in a completer ends only the completer.
    if (result && result->end == PartEnd::Stopped && !result->shellExit)
        return PartEnd::Stopped;
    _completers.insert(path.filename());
    return PartEnd::Succeeded;
}

std::optional<PromptLines::Result> SessionFiles::runTrusted(PromptLines& lines,
                                                            std::filesystem::path const& path,
                                                            SessionFile kind)
{
    auto const text = _parts.files.readFile(path);
    if (!text)
    {
        say(std::format(
            "endo: warning: cannot read {}: {}", inQuotes(path), frontend::printable(text.error())));
        return std::nullopt;
    }
    return lines.runFile(*text, path, kind, Layer::Prompt);
}

// {{{ Directory configs

std::vector<std::filesystem::path> SessionFiles::configsAt(std::filesystem::path const& folder) const
{
    if (!_places.home)
        return {};
    auto const& files = _parts.files;
    auto const home = files.weaklyCanonical(*_places.home);
    auto configs = std::vector<std::filesystem::path> {};
    auto current = files.weaklyCanonical(folder);
    while (true)
    {
        // Nothing but a file: reading a pipe would never end.
        if (auto config = current / DirectoryConfigName; files.isRegularFile(config))
            configs.push_back(std::move(config));
        if (current == home || current == current.parent_path())
            break;
        current = current.parent_path();
    }
    std::ranges::reverse(configs);
    return configs;
}

void SessionFiles::follow(PromptLines& lines, PromptLines::Result& result)
{
    if (_isRunningFiles || result.shellExit)
        return;
    auto const folder = commands::currentDirectory(_parts.directory);
    auto const hasMoved = folder && folder != _folder;
    if (!hasMoved && !_isReloadWanted && _redecided.empty())
        return;

    // Without a working directory the configs stay that were there, unless they are asked for again.
    auto const before = [&] {
        return _configs | std::views::transform(&Config::path) | std::ranges::to<std::vector>();
    };
    auto const wanted = folder ? configsAt(*folder) : before();
    if (folder)
        _folder = *folder;
    auto const redecided = std::exchange(_redecided, {});
    keepingExitCode([&] {
        if (std::exchange(_isReloadWanted, false))
            change(lines, {}, {});
        if (auto const stopped = change(lines, wanted, redecided))
        {
            result.end = PartEnd::Stopped;
            result.shellExit = stopped->shellExit;
            result.exitCode = stopped->exitCode;
        }
    });
    if (result.end == PartEnd::Stopped)
        _parts.engine.setLastExitCode(result.exitCode);
}

std::optional<PromptLines::Result> SessionFiles::change(PromptLines& lines,
                                                        std::vector<std::filesystem::path> const& wanted,
                                                        std::span<Redecided const> redecided)
{
    auto const isRedecided = [&](std::filesystem::path const& path) {
        return std::ranges::contains(redecided, path, &Redecided::path);
    };
    // Those inside of one that changes are entered again too, as they may hide something of it.
    auto const firstChange =
        std::ranges::mismatch(_configs, wanted, [&](Config const& config, auto const& path) {
            return config.path == path && !isRedecided(path);
        }).in1;
    auto const kept = std::ranges::distance(_configs.begin(), firstChange);
    for (auto const& config: _configs | std::views::drop(kept) | std::views::reverse)
        leave(lines, config);
    _configs.erase(firstChange, _configs.end());

    // All of them count from now on, also if entering them is stopped: they are not tried at each line.
    std::ranges::transform(wanted | std::views::drop(kept),
                           std::back_inserter(_configs),
                           [](auto const& path) { return Config { .path = path, .layer = std::nullopt }; });
    for (auto& config: _configs | std::views::drop(kept))
    {
        auto const decision = std::ranges::find(redecided, config.path, &Redecided::path);
        auto const mention = decision == redecided.end() ? Mention::Yes : decision->mention;
        if (auto const result = enter(lines, config, mention); result && result->end == PartEnd::Stopped)
            return result;
    }
    return std::nullopt;
}

void SessionFiles::leave(PromptLines& lines, Config const& config)
{
    if (!config.layer)
        return;
    // Its closing functions run here.
    auto const refused = SourceRefused { _parts.requests };
    keepingFolder(config, [&] { lines.show(_parts.engine.leave(*config.layer)); });
    _parts.engine.release(_parts.trees.closeLayer(*config.layer));
}

void SessionFiles::keepingFolder(Config const& config, std::function<void()> const& run)
{
    constexpr auto Names = std::array { "OLDPWD", "PWD" };
    auto const before = commands::currentDirectory(_parts.directory);
    auto const values = Names
                        | std::views::transform([&](auto const* name) { return _parts.variables.get(name); })
                        | std::ranges::to<std::vector>();
    run();
    // Without a folder there is none to go back to.
    if (!before || commands::currentDirectory(_parts.directory) == before)
        return;
    if (auto const changed = _parts.directory.changeDirectory(*before); !changed)
    {
        say(std::format("endo: {} changed the folder, and there is no way back to {}: {}",
                        inQuotes(config.path),
                        inQuotes(*before),
                        toString(changed.error())));
        return;
    }
    for (auto const& [name, value]: std::views::zip(Names, values))
        std::ignore = value ? _parts.variables.setAndExport(name, *value) : _parts.variables.unset(name);
    say(std::format(
        "endo: {} changed the folder; you are in {} again", inQuotes(config.path), inQuotes(*before)));
}

struct SessionFiles::TrustText
{
    Trust trust;
    std::string_view text;
};

std::expected<SessionFiles::Judged, std::string> SessionFiles::judge(
    std::filesystem::path const& config) const
{
    auto const entry = _parts.trust.find(config);
    if (!entry)
        return std::unexpected { std::format(
            "{} does not run, since it is not known whether you trust it: {}",
            inQuotes(config),
            frontend::printable(entry.error())) };
    if (!*entry)
        return Judged { .trust = Trust::Undecided, .config = nullptr };
    auto texts = _parts.trees.resolveConfig(config);
    if (!texts)
        return std::unexpected { std::format(
            "warning: cannot read {}: {}", inQuotes(config), frontend::printable(texts.error())) };
    auto const isAllowed = (*entry)->decision == TrustDecision::Allowed;
    auto const isSame = hashOf(config.parent_path(), (*texts)->files()) == (*entry)->hash;
    auto trust = Trust::Undecided;
    if (isSame)
        trust = isAllowed ? Trust::Allowed : Trust::Denied;
    else if (isAllowed)
        trust = Trust::Changed;
    return Judged { .trust = trust, .config = *std::move(texts) };
}

std::unique_ptr<ResolvedConfig> SessionFiles::allowedConfig(std::filesystem::path const& config,
                                                            Mention mention)
{
    auto judged = judge(config);
    if (!judged)
    {
        say("endo: " + judged.error());
        return nullptr;
    }
    if (judged->trust == Trust::Allowed)
        return std::move(judged->config);
    if (judged->trust == Trust::Changed || (judged->trust == Trust::Undecided && mention == Mention::Yes))
    {
        // The path of a config has no links in it, unlike that of the folder.
        auto const isHere = _folder && _parts.files.weaklyCanonical(*_folder) == config.parent_path();
        auto const what = std::format("{} has a file with settings for the shell, {}",
                                      isHere ? "this folder" : "a folder above this one",
                                      inQuotes(config));
        say(judged->trust == Trust::Changed
                ? std::format("endo: {}; it has changed since you allowed it, and does not run until you "
                              "allow it again",
                              what)
                : std::format("endo: {}; it does not run until you allow it", what));
        say(std::format("endo: {}", WhatItCanDo));
        say(std::format("endo: {}", howToAllow(config)));
    }
    return nullptr;
}

std::optional<PromptLines::Result> SessionFiles::enter(PromptLines& lines, Config& config, Mention mention)
{
    auto const texts = allowedConfig(config.path, mention);
    if (!texts)
        return std::nullopt;

    auto const layer = _parts.trees.openLayer();
    auto const forget = [&] {
        _parts.engine.release(_parts.trees.closeLayer(layer));
    };
    auto const input = texts->read(layer);
    auto const source = frontend::PromptSource { .file = frontend::pathForMessage(config.path),
                                                 .text = texts->files().front().text };
    // One that was allowed can get a mistake later, if a module in the shell's own folders has changed.
    if (input->status() == frontend::InputStatus::Faulty
        || input->status() == frontend::InputStatus::Incomplete)
    {
        forget();
        lines.show(input->diagnostics(), source);
        say(std::format("endo: {} has mistakes, so nothing of it runs", inQuotes(config.path)));
        return std::nullopt;
    }
    auto result = PromptLines::Result {};
    keepingFolder(config, [&] {
        auto const refused = SourceRefused { _parts.requests };
        result = lines.runRead(*input, source);
    });
    if (result.end == PartEnd::Succeeded)
    {
        config.layer = layer;
        return result;
    }
    // The engine has closed what it had opened.
    forget();
    if (!result.shellExit)
        say(std::format("endo: {}, so nothing of it is active; 'dirconfig reload' tries again",
                        result.stop ? describeStop(inQuotes(config.path), *result.stop)
                                    : inQuotes(config.path) + " did not run to its end"));
    return result;
}

// }}}
// {{{ dirconfig

struct SessionFiles::Subcommand
{
    std::string_view name;
    std::string_view arguments; ///< For the help.
    std::string_view text;      ///< What it does, for the help.
    bool takesPath;             ///< Whether a path can follow.
    bool takesYes;              ///< Whether it asks unless `--yes` is there.
    Answer (*run)(SessionFiles& self, std::filesystem::path const& config, Consent consent);
};

std::span<SessionFiles::Subcommand const> SessionFiles::subcommands()
{
    static constexpr auto All = std::array {
        Subcommand { .name = "allow",
                     .arguments = "[--yes] [path]",
                     .text = "Show what a directory config defines, and run it if you agree",
                     .takesPath = true,
                     .takesYes = true,
                     .run = [](SessionFiles& self,
                               std::filesystem::path const& config,
                               Consent consent) { return self.allow(config, consent); } },
        Subcommand { .name = "deny",
                     .arguments = "[path]",
                     .text = "Never run a directory config as it is now",
                     .takesPath = true,
                     .takesYes = false,
                     .run = [](SessionFiles& self,
                               std::filesystem::path const& config,
                               Consent /*consent*/) { return self.deny(config); } },
        Subcommand { .name = "revoke",
                     .arguments = "[path]",
                     .text = "Forget the decision about a directory config",
                     .takesPath = true,
                     .takesYes = false,
                     .run = [](SessionFiles& self,
                               std::filesystem::path const& config,
                               Consent /*consent*/) { return self.revoke(config); } },
        Subcommand { .name = "list",
                     .arguments = "",
                     .text = "List all decisions",
                     .takesPath = false,
                     .takesYes = false,
                     .run = [](SessionFiles& self,
                               std::filesystem::path const& /*config*/,
                               Consent /*consent*/) { return self.list(); } },
        Subcommand { .name = "status",
                     .arguments = "",
                     .text = "Tell which directory configs count here, and whether they are active",
                     .takesPath = false,
                     .takesYes = false,
                     .run = [](SessionFiles& self,
                               std::filesystem::path const& /*config*/,
                               Consent /*consent*/) { return self.status(); } },
        Subcommand { .name = "reload",
                     .arguments = "",
                     .text = "Leave all directory configs and run them again",
                     .takesPath = false,
                     .takesYes = false,
                     .run = [](SessionFiles& self,
                               std::filesystem::path const& /*config*/,
                               Consent /*consent*/) { return self.reload(); } },
    };
    return All;
}

SessionFiles::Answer SessionFiles::runDirconfig(std::span<commands::CommandWord const> arguments)
{
    auto const names = [] {
        return subcommands() | std::views::transform(&Subcommand::name) | std::views::join_with('|')
               | std::ranges::to<std::string>();
    };
    // The front end refuses this in files too, but not what a function in them calls.
    if (_isRunningFiles)
        return mistake("dirconfig: this works only in a line that you type");
    if (arguments.empty())
        return mistake(std::format("usage: dirconfig <{}> [path]", names()));
    auto const& first = arguments.front();
    auto const& name = first.text;
    if (first.is("-h") || first.is("--help"))
    {
        auto help = std::format("usage: dirconfig <{}> [path]\n\n", names());
        for (auto const& subcommand: subcommands())
            help += std::format("  {:<22} {}\n",
                                std::format("{} {}", subcommand.name, subcommand.arguments),
                                subcommand.text);
        return help + std::format("\nWithout a path: {} in the working directory.\n", DirectoryConfigName);
    }
    // Where no config runs, nobody can agree to one either.
    if (!_places.home)
        return mistake("dirconfig: this shell runs no directory configs");
    auto const subcommand = std::ranges::find(subcommands(), name, &Subcommand::name);
    if (subcommand == subcommands().end())
        return mistake(
            std::format("dirconfig: unknown subcommand '{}' (use: {})", frontend::printable(name), names()));
    auto rest = arguments | std::views::drop(1) | std::ranges::to<std::vector>();
    // Only who writes `--yes` agrees with it, not a value.
    auto const isYes = [](commands::CommandWord const& word) {
        return word.is("--yes");
    };
    auto const consent =
        subcommand->takesYes && std::erase_if(rest, isYes) != 0 ? Consent::Given : Consent::Asked;
    if (auto const option = std::ranges::find_if(rest, &commands::CommandWord::isOption);
        option != rest.end())
        return mistake(std::format(
            "dirconfig {}: unknown option '{}'", subcommand->name, shown(std::string_view { option->text })));
    if (rest.size() > (subcommand->takesPath ? 1U : 0U))
        return mistake(std::format("dirconfig {}: too many arguments", subcommand->name));
    if (!subcommand->takesPath)
        return subcommand->run(*this, {}, consent);
    return configOf(commands::textsOf(rest)).and_then([&](std::filesystem::path const& config) {
        return subcommand->run(*this, config, consent);
    });
}

std::expected<std::filesystem::path, CommandError> SessionFiles::configOf(
    std::span<std::string const> argument) const
{
    auto path = std::filesystem::path { DirectoryConfigName };
    if (!argument.empty())
    {
        auto written = commands::toSystemPath(argument.front());
        if (!written)
            return mistake("dirconfig: this is no path");
        path = *std::move(written);
    }
    if (path.is_relative())
    {
        auto const folder = commands::currentDirectory(_parts.directory);
        if (!folder)
            return mistake(std::format("dirconfig: {}", frontend::printable(folder.error())));
        path = *folder / path;
    }
    // Only a config of this name runs. So everything else is a folder, also if it is not there any more.
    if (path.filename() != DirectoryConfigName)
    {
        if (_parts.files.exists(path) && !_parts.files.isDirectory(path))
            return mistake(std::format("dirconfig: {} is no directory config, which is called {}",
                                       inQuotes(path),
                                       DirectoryConfigName));
        path /= DirectoryConfigName;
    }
    return configPath(_parts.files, path);
}

std::expected<std::unique_ptr<ResolvedConfig>, CommandError> SessionFiles::resolved(
    std::filesystem::path const& config) const
{
    if (!_parts.files.isRegularFile(config))
        return mistake(std::format("endo: config file not found: {}", inQuotes(config)));
    return _parts.trees.resolveConfig(config).transform_error([&](std::string const& reason) {
        return CommandError { .code = EXIT_FAILURE,
                              .message = std::format("endo: error reading {}: {}",
                                                     inQuotes(config),
                                                     frontend::printable(reason)) };
    });
}

std::optional<std::string> SessionFiles::moduleNotOnDisk(ResolvedConfig const& texts) const
{
    auto const files = texts.files();
    for (auto const& module: files | std::views::drop(1))
    {
        // Read only to compare it: what is shown and what runs is the text that the shell has.
        if (auto const now = _parts.files.readFile(module.path); now && *now == module.text)
            continue;
        auto const imports = files | std::views::transform(&frontend::NeededFile::imports) | std::views::join;
        auto const import = std::ranges::find(imports, module.path, &frontend::NeededImport::path);
        auto const name =
            import != imports.end() ? import->name : commands::fromSystemPath(module.path.stem());
        return std::format("the module {} ({})", inQuotes(std::string_view { name }), inQuotes(module.path));
    }
    return std::nullopt;
}

std::expected<void, CommandError> SessionFiles::decide(std::filesystem::path const& config,
                                                       ResolvedConfig const& texts,
                                                       TrustDecision decision)
{
    return _parts.trust
        .keep(config, { .hash = hashOf(config.parent_path(), texts.files()), .decision = decision })
        .transform([&] { _redecided.push_back({ .path = config, .mention = Mention::Yes }); })
        .transform_error([](std::string const& reason) {
            return CommandError { .code = EXIT_FAILURE,
                                  .message = std::format("endo: cannot keep the decision: {}",
                                                         frontend::printable(reason)) };
        });
}

SessionFiles::Answer SessionFiles::allow(std::filesystem::path const& config, Consent consent)
{
    return resolved(config).and_then([&](std::unique_ptr<ResolvedConfig> const& texts) -> Answer {
        // Nobody can agree to a text that cannot be read any more.
        if (auto const module = moduleNotOnDisk(*texts))
            return mistake(std::format(
                "endo: {} has changed since this shell read it; start a new shell, then allow it there",
                *module));
        auto const names = texts->definedNames();
        if (!names)
            return mistake(std::format("endo: {} cannot be trusted, as it does not run:{}",
                                       inQuotes(config),
                                       indented(names.error())));
        // The file that was read. If somebody turns a link elsewhere now, this still names the right one.
        auto const& file = texts->files().front().path;
        auto const link =
            file == config ? std::string {} : std::format("endo: it is a link to {}\n", inQuotes(file));
        auto text = std::format("endo: {}\n{}endo: {}\n{}{}",
                                inQuotes(config),
                                link,
                                WhatItCanDo,
                                consent == Consent::Asked ? "endo: read the file before you agree\n" : "",
                                describe(config, texts->files().front().imports, *names));
        if (consent == Consent::Asked)
        {
            auto const answer = _parts.ask(text + "Trust it as it is now, and run it? [y/N] ");
            if (!answer)
                return mistake(
                    "dirconfig allow: there is no terminal to ask you; look at the config, and then use "
                    "'dirconfig allow --yes'");
            if (*answer != "y" && *answer != "Y" && *answer != "yes")
                return mistake(std::format("endo: nothing has changed for {}", inQuotes(config)));
            text.clear();
        }
        return decide(config, *texts, TrustDecision::Allowed).transform([&] {
            return std::format("{}endo: trusted {}\n", text, inQuotes(config));
        });
    });
}

SessionFiles::Answer SessionFiles::deny(std::filesystem::path const& config)
{
    return resolved(config)
        .and_then([&](std::unique_ptr<ResolvedConfig> const& texts) {
            return decide(config, *texts, TrustDecision::Denied);
        })
        .transform([&] { return std::format("endo: denied {}\n", inQuotes(config)); });
}

SessionFiles::Answer SessionFiles::revoke(std::filesystem::path const& config)
{
    auto const wasThere = _parts.trust.forget(config);
    if (!wasThere)
        return mistake(
            std::format("endo: cannot forget the decision: {}", frontend::printable(wasThere.error())));
    if (!*wasThere)
        return mistake(
            std::format("endo: there is no decision about {}, see 'dirconfig list'", inQuotes(config)));
    _redecided.push_back({ .path = config, .mention = Mention::No });
    return std::format("endo: revoked trust for {}\n", inQuotes(config));
}

SessionFiles::Answer SessionFiles::list() const
{
    auto const all = _parts.trust.list();
    if (!all)
        return mistake(std::format("dirconfig: {}", frontend::printable(all.error())));
    if (all->empty())
        return "No directory configs registered.\n";
    auto text = std::string {};
    for (auto const& [config, decision]: *all)
        text += std::format("{} [{}]\n",
                            inQuotes(std::string_view { config }),
                            decision == TrustDecision::Allowed ? "allowed" : "denied");
    return text;
}

SessionFiles::Answer SessionFiles::status() const
{
    static constexpr auto Texts = std::array {
        TrustText { .trust = Trust::Undecided, .text = "not trusted" },
        TrustText { .trust = Trust::Denied, .text = "denied" },
        TrustText { .trust = Trust::Changed, .text = "changed since you trusted it" },
        TrustText { .trust = Trust::Allowed, .text = "allowed" },
    };
    if (_configs.empty())
        return "There is no directory config here.\n";
    auto text = std::string {};
    for (auto const& [path, layer]: _configs)
    {
        auto const judged = judge(path);
        auto const state = judged.transform([](Judged const& known) {
            return std::string { std::ranges::find(Texts, known.trust, &TrustText::trust)->text };
        });
        // What runs is what was there when the directory was entered.
        text += std::format("{} [{}] {}\n",
                            inQuotes(path),
                            state ? *state : "unknown",
                            layer ? "is active" : "is not active");
        if (!state)
            text += std::format("  {}\n", state.error());
        else if (judged->config)
            if (auto const module = moduleNotOnDisk(*judged->config))
                text += std::format("  {} has changed on the disk; this shell keeps what it read\n", *module);
    }
    return text;
}

SessionFiles::Answer SessionFiles::reload()
{
    _isReloadWanted = true;
    return std::string {};
}

bool SessionFiles::hidesModule(std::string_view name, std::span<frontend::NeededImport const> imports) const
{
    return std::ranges::any_of(imports, [&](frontend::NeededImport const& import) {
        if (import.name != name && !import.name.starts_with(std::format("{}.", name)))
            return false;
        // `Tools.Text` is the file `Tools/Text.endo`, and brings the name `Tools`.
        auto path = std::filesystem::path {};
        for (auto const part: import.name | std::views::split('.'))
            path /= commands::toSystemPath(std::string_view { part }).value_or(std::filesystem::path {});
        path += ".endo";
        return std::ranges::any_of(_places.moduleFolders, [&](std::filesystem::path const& folder) {
            auto const other = folder / path;
            return _parts.files.exists(other) && _parts.files.weaklyCanonical(other) != import.path;
        });
    });
}

std::string SessionFiles::describe(std::filesystem::path const& config,
                                   std::span<frontend::NeededImport const> imports,
                                   std::span<frontend::DefinedName const> names) const
{
    if (names.empty())
        return "It defines no names, but what it runs can still change the shell.\n";
    auto const active = std::ranges::find(_configs, config, &Config::path);
    auto const ownLayer = active != _configs.end() ? active->layer : std::nullopt;
    // `let export` defines a variable and a value with its name; people know that as one thing.
    auto const isVariable = [&](std::string_view name) {
        return std::ranges::any_of(names, [&](frontend::DefinedName const& each) {
            return each.kind == frontend::DefinedKind::EnvironmentVariable && each.name == name;
        });
    };
    auto const hasValue = [&](std::string_view name) {
        return std::ranges::any_of(names, [&](frontend::DefinedName const& each) {
            return each.kind == frontend::DefinedKind::Value && each.name == name;
        });
    };
    constexpr auto Replaces = "   <- replaces your value";
    auto const hasVariable = [&](std::string const& name) {
        auto const before = ownLayer ? _parts.engine.hadVariable(*ownLayer, name) : std::nullopt;
        return before.value_or(_parts.variables.get(name).has_value());
    };
    auto harmless = std::vector<std::string> {};
    auto text = std::string { "It defines:\n" };
    for (auto const& [name, kind, type]: names)
    {
        auto const isEnvironment = kind == frontend::DefinedKind::EnvironmentVariable;
        if (kind == frontend::DefinedKind::Value && isVariable(name))
            continue;
        auto const& row = textOf(kind);
        auto line =
            std::format("  {}: {}",
                        shown(std::string_view { name }),
                        row.text.empty() ? shown(std::string_view { type }) : std::string { row.text });
        // A project can put any number of names in front, so what matters does not count with them.
        if ((row.canHideCommand || (isEnvironment && hasValue(name))) && _parts.isTaken(name))
            text += line + "   <- hides the command or function of this name\n";
        else if (kind == frontend::DefinedKind::Module && hidesModule(name, imports))
            text += line + "   <- hides the module of this name\n";
        else if (isEnvironment)
            text += line + (hasVariable(name) || _parts.isDefined(name, ownLayer) ? Replaces : "") + '\n';
        else if (_parts.isDefined(name, ownLayer))
            text +=
                line
                + (kind == frontend::DefinedKind::Value ? Replaces : "   <- hides what this name means now")
                + '\n';
        else
            harmless.push_back(std::move(line));
    }
    for (auto const& line: harmless | std::views::take(MostNames))
        text += line + '\n';
    if (harmless.size() > MostNames)
    {
        auto const more = harmless.size() - MostNames;
        text += std::format("  and {} more {}\n",
                            more,
                            more == 1 ? "name, which hides nothing" : "names, which hide nothing");
    }
    return text;
}

// }}}

} // namespace endo::engine
