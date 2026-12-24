// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/engine/ConfigTrust.hpp>
#include <shell/engine/Engine.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/SourceRequests.hpp>

#include <core/Environment.hpp>
#include <core/platform/FileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <commands/CommandError.hpp>
#include <commands/CommandWord.hpp>
#include <frontend/prompt/PromptTypes.hpp>

/// @file SessionFiles.hpp
/// Runs the files that belong to a prompt: `init.endo`, the completers and the directory configs.

namespace endo::engine
{

/// The name of a directory config.
constexpr std::string_view DirectoryConfigName = ".local-env.endo";

/// Where the files are.
struct SessionPlaces
{
    std::optional<std::filesystem::path> initFile; ///< `init.endo`; nothing if it is not wanted.
    /// The folders of the user's completers. Of two files with the same name, that in the earlier folder
    /// runs.
    std::vector<std::filesystem::path> completerFolders;
    /// The same for the completers that Endo ships. Each is named like the only command that it is for.
    std::vector<std::filesystem::path> shippedCompleterFolders;
    /// Where the shell looks for modules, wherever a file lies: the user's own and those that come with Endo.
    std::vector<std::filesystem::path> moduleFolders;
    /// The last folder in which configs are looked for on the way up; without it there are none, and
    /// `dirconfig` refuses to work.
    std::optional<std::filesystem::path> home;
};

/// @param name A name.
/// @param environment Has PATH.
/// @param files Where to look for programs.
/// @return Whether it is a built-in command, a program or a function of the library, so that a definition of
///         this name hides one. Names are compared exactly, also if the disk does not tell `W` from `w`.
[[nodiscard]] bool isCommand(std::string_view name,
                             core::Environment const& environment,
                             core::platform::FileSystem const& files);

/// Runs the session files at their time.
///
/// Directory configs are those in the working directory and above. They run from the outermost to the
/// innermost and are left in the reverse order. One runs only if the user has allowed exactly its text and
/// the texts of its modules, apart from those in the shell's own folders: the texts that are compared are
/// those that run. Of a config about which there is no decision, nothing is read, and nothing runs of one
/// that has a mistake.
///
/// Everything that is shown here is free of control characters.
class SessionFiles final: public PartFollower
{
  public:
    /// What it works with; all of it must outlive this object.
    struct Parts
    {
        Engine& engine;                          ///< Runs the files.
        PromptTrees& trees;                      ///< Reads them.
        TrustStore& trust;                       ///< Which configs are allowed.
        core::platform::FileSystem const& files; ///< Has them.
        /// Decides which configs count. Changes only to undo a change by a config.
        core::platform::WorkingDirectory& directory;
        core::platform::ProcessEnvironment& variables; ///< Has `PWD` and `OLDPWD`, which belong to that.
        SourceRequests& requests;                      ///< What `source` asks for; refused in a config.
        PromptMessages& messages;                      ///< Shows what the user has to know.
        /// Whether a word at the prompt means something that a definition would hide: see isCommand().
        std::function<bool(std::string_view)> isTaken;
        /// Whether a name of any kind is defined in the library, at the prompt, in init.endo or in a config,
        /// besides those of one layer.
        std::function<bool(std::string_view, std::optional<frontend::Layer> besides)> isDefined;
        /// Shows a text that ends with a question, and reads a line as the answer: empty if the user just
        /// presses Enter or Ctrl-C, nothing if there is no terminal.
        std::function<std::optional<std::string>(std::string_view text)> ask;
        /// Says that `init.endo` still runs, once if that takes long. Is called in another thread and must
        /// not throw; empty if nobody waits.
        std::function<void()> tellSlowStart;
    };

    /// @param parts What it works with.
    /// @param places Where the files are.
    SessionFiles(Parts parts, SessionPlaces places);

    /// Runs `init.endo`, and then the configs of the working directory. For the start of a prompt.
    /// @param lines Runs them.
    /// @return The exit code if one of them ends the shell.
    [[nodiscard]] std::optional<int> start(PromptLines& lines);

    /// Runs the completers that a command needs and that have not run yet. For each completion of arguments.
    ///
    /// If one of the user's is named like the command, it is that one only. Otherwise all of the user's run,
    /// as each can be for any command, and then the shipped one of this name, unless there is a function for
    /// the command by then. `$?` stays. After Ctrl-C the next call goes on with the one that was stopped.
    /// @param lines Runs them.
    /// @param command The command, as it is typed.
    void needCompleters(PromptLines& lines, std::string_view command);

    /// Leaves and enters directory configs if the part has changed the working directory or the trust.
    /// @param lines Runs them.
    /// @param result That of the part. Changes only if a config is stopped or ends the shell.
    void follow(PromptLines& lines, PromptLines::Result& result) override;

    /// Does what the command `dirconfig` asks for. Runs nothing: what changes for the configs that count is
    /// done by the next follow().
    /// @param arguments Its arguments, without its name.
    /// @return What it prints, with line ends; or what is wrong.
    [[nodiscard]] std::expected<std::string, commands::CommandError> runDirconfig(
        std::span<commands::CommandWord const> arguments);

  private:
    using Answer = std::expected<std::string, commands::CommandError>;

    /// Whether the user has agreed to a config with the command itself, by `--yes`.
    enum class Consent : uint8_t
    {
        Asked,
        Given,
    };

    /// Whether a config that is not allowed is mentioned.
    enum class Mention : uint8_t
    {
        No,
        Yes,
    };

    /// A directory config that counts here.
    struct Config
    {
        std::filesystem::path path;           ///< See configPath().
        std::optional<frontend::Layer> layer; ///< What it has defined; nothing if it does not run.
    };

    /// A config about which the user has decided anew.
    struct Redecided
    {
        std::filesystem::path path;
        Mention mention {};
    };

    /// A subcommand of `dirconfig`.
    struct Subcommand;

    [[nodiscard]] static std::span<Subcommand const> subcommands();

    /// Calls something that runs files, and then sets `$?` again.
    void keepingExitCode(std::function<void()> const& run);

    /// @return The configs that count in a folder, the outermost first.
    [[nodiscard]] std::vector<std::filesystem::path> configsAt(std::filesystem::path const& folder) const;

    /// Leaves the configs that do not count any more, and enters the others.
    /// @param lines Runs them.
    /// @param wanted Those that count.
    /// @param redecided Those that are entered again although they counted before.
    /// @return What has stopped it, if anything did.
    std::optional<PromptLines::Result> change(PromptLines& lines,
                                              std::vector<std::filesystem::path> const& wanted,
                                              std::span<Redecided const> redecided);

    /// Runs the first file of a name in some folders, unless it has run.
    /// @return Whether there is one.
    bool runCompleterOf(PromptLines& lines,
                        std::span<std::filesystem::path const> folders,
                        std::filesystem::path const& name);

    /// Runs all completers of the user that have not run yet.
    void runOwnCompleters(PromptLines& lines);

    /// Runs a completer, unless one with its name has run.
    /// @return How it ended.
    frontend::PartEnd runCompleter(PromptLines& lines, std::filesystem::path const& path);

    void leave(PromptLines& lines, Config const& config);

    /// Calls something that runs code of a config. If that changes the working directory, goes back and says
    /// so: the user would be somewhere else than they asked for, and the config would be left at once.
    void keepingFolder(Config const& config, std::function<void()> const& run);

    /// Runs a config if it is allowed.
    /// @param lines Runs it.
    /// @param config The config; gets its layer if it has run to its end.
    /// @param mention Whether to say so if it is not allowed.
    /// @return How it ended; nothing if it did not run.
    std::optional<PromptLines::Result> enter(PromptLines& lines, Config& config, Mention mention);

    /// What the user has decided about a config as it is now.
    enum class Trust : uint8_t
    {
        Undecided, ///< Nothing; or it was denied, and has changed since.
        Denied,
        Changed, ///< It was allowed, but was different then.
        Allowed,
    };

    /// How a state is told by `dirconfig status`.
    struct TrustText;

    /// A config and the decision about it.
    struct Judged
    {
        Trust trust {};
        std::unique_ptr<ResolvedConfig> config; ///< Null if there never was a decision: then nothing is read.
    };

    /// @return What the user has decided about a config; or a message why that or the config is not known.
    [[nodiscard]] std::expected<Judged, std::string> judge(std::filesystem::path const& config) const;

    /// @return A config if it is allowed. If not, says so.
    [[nodiscard]] std::unique_ptr<ResolvedConfig> allowedConfig(std::filesystem::path const& config,
                                                                Mention mention);

    /// Runs a file that needs no trust.
    /// @return How it ended; nothing if there is none, or it cannot be read.
    std::optional<PromptLines::Result> runTrusted(PromptLines& lines,
                                                  std::filesystem::path const& path,
                                                  frontend::SessionFile kind);

    /// Shows what a config defines, asks the user, and keeps the decision.
    [[nodiscard]] Answer allow(std::filesystem::path const& config, Consent consent);
    [[nodiscard]] Answer deny(std::filesystem::path const& config);
    [[nodiscard]] Answer revoke(std::filesystem::path const& config);
    [[nodiscard]] Answer list() const;
    /// Tells of each config that counts here whether it is allowed and runs.
    [[nodiscard]] Answer status() const;
    [[nodiscard]] Answer reload();

    /// @return A config as it is now; or what is wrong.
    [[nodiscard]] std::expected<std::unique_ptr<ResolvedConfig>, commands::CommandError> resolved(
        std::filesystem::path const& config) const;

    /// A shell keeps the first version of a module that it has read, also if the file changes.
    /// @return Which module of a config is another one than on the disk, for a message; nothing if none is.
    [[nodiscard]] std::optional<std::string> moduleNotOnDisk(ResolvedConfig const& texts) const;

    /// Keeps a decision about exactly these texts, and lets the next follow() act on it.
    [[nodiscard]] std::expected<void, commands::CommandError> decide(std::filesystem::path const& config,
                                                                     ResolvedConfig const& texts,
                                                                     TrustDecision decision);

    /// @return The config that an argument of `dirconfig` means, that of the working directory without one.
    [[nodiscard]] std::expected<std::filesystem::path, commands::CommandError> configOf(
        std::span<std::string const> argument) const;

    /// @param config The config; what it has defined itself while it is active is hidden by nothing.
    /// @param imports What it imports of its own files.
    /// @param names  The names that it defines.
    /// @return A line for each name. First come all variables of the environment and all names that hide or
    ///         replace something; of the others there are at most MostNames, and the rest is counted.
    [[nodiscard]] std::string describe(std::filesystem::path const& config,
                                       std::span<frontend::NeededImport const> imports,
                                       std::span<frontend::DefinedName const> names) const;

    /// @param name    The name of a module.
    /// @param imports What a config imports of its own files.
    /// @return Whether the shell has another module of this name in its folders.
    [[nodiscard]] bool hidesModule(std::string_view name,
                                   std::span<frontend::NeededImport const> imports) const;

    void say(std::string_view text);

    Parts _parts;
    SessionPlaces _places;
    std::vector<Config> _configs;                 ///< Those that count, the outermost first.
    std::optional<std::filesystem::path> _folder; ///< The working directory for which they were looked up.
    std::vector<Redecided> _redecided;            ///< What the next follow() has to enter again.
    bool _isReloadWanted = false;                 ///< Whether it has to enter all of them again.
    bool _isRunningFiles = false;                 ///< Whether follow() was called by a file that runs here.
    bool _haveOwnCompletersRun = false;           ///< Whether all those of the user have.
    std::set<std::filesystem::path> _completers;  ///< The file names of those that have run.
};

} // namespace endo::engine
