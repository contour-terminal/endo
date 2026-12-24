// SPDX-License-Identifier: Apache-2.0
#include <core/platform/FileSystem.hpp>
#include <core/platform/PathUtils.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <random>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include <commands/Commands.hpp>
#include <commands/InlineArgParser.hpp>
#include <commands/Rendering.hpp>
#include <platform/FileErrors.hpp>

namespace endo::commands
{

namespace
{
    using core::platform::normalizePath;

    constexpr auto CpHelp =
        std::string_view { "# cp\n"
                           "\n"
                           "Copy SOURCE to DEST, or multiple SOURCE(s) to DIRECTORY.\n"
                           "\n"
                           "## Usage\n"
                           "\n"
                           "`cp [OPTION]... SOURCE... DEST`\n"
                           "\n"
                           "## Options\n"
                           "\n"
                           "| Option | Description |\n"
                           "|--------|-------------|\n"
                           "| `-r`, `-R`, `--recursive` | Copy directories recursively |\n"
                           "| `-f`, `--force` | Force overwrite; remove destination if needed |\n"
                           "| `-n`, `--no-clobber` | Do not overwrite existing files |\n"
                           "| `-v`, `--verbose` | Explain what is being done |\n"
                           "| `--help` | Display this help |\n" };

    constexpr auto LnHelp = std::string_view {
        "# ln\n"
        "\n"
        "Create hard or symbolic links.\n"
        "\n"
        "## Usage\n"
        "\n"
        "`ln [OPTIONS] TARGET`            create a link to TARGET in the current directory\n"
        "`ln [OPTIONS] TARGET LINK_NAME`  create LINK_NAME as a link to TARGET\n"
        "`ln [OPTIONS] TARGET... DIR`     create links to each TARGET inside DIR\n"
        "\n"
        "If LINK_NAME is an existing directory, the link is created inside it,\n"
        "named after TARGET's basename.\n"
        "\n"
        "## Options\n"
        "\n"
        "| Option | Description |\n"
        "|--------|-------------|\n"
        "| `-s` | Create symbolic link |\n"
        "| `-f` | Remove existing destination (including a dangling symlink) |\n"
        "| `-n`, `--no-dereference` | Treat an existing symlink at the destination as a "
        "normal file (replace it rather than follow into it) |\n"
        "| `-t`, `--target-directory=DIR` | Create all links inside DIR |\n"
        "| `-v` | Explain what is being done |\n"
        "| `--help` | Display this help |\n"
    };

    constexpr auto MkdirHelp =
        std::string_view { "# mkdir\n"
                           "\n"
                           "Create the DIRECTORY(ies), if they do not already exist.\n"
                           "\n"
                           "## Usage\n"
                           "\n"
                           "`mkdir [OPTION]... DIRECTORY...`\n"
                           "\n"
                           "## Options\n"
                           "\n"
                           "| Option | Description |\n"
                           "|--------|-------------|\n"
                           "| `-p`, `--parents` | Make parent directories as needed |\n"
                           "| `-v`, `--verbose` | Print a message for each created directory |\n"
                           "| `--help` | Display this help |\n" };

    constexpr auto MktempHelp = std::string_view { "# mktemp\n"
                                                   "\n"
                                                   "Create a temporary file or directory.\n"
                                                   "\n"
                                                   "## Usage\n"
                                                   "\n"
                                                   "`mktemp [OPTIONS]`\n"
                                                   "\n"
                                                   "## Options\n"
                                                   "\n"
                                                   "| Option | Description |\n"
                                                   "|--------|-------------|\n"
                                                   "| `-d` | Create a directory instead of a file |\n"
                                                   "| `-p DIR` | Use DIR as the base directory |\n"
                                                   "| `--help` | Display this help |\n" };

    constexpr auto MvHelp = std::string_view { "# mv\n"
                                               "\n"
                                               "Move SOURCE to DEST, or multiple SOURCE(s) to DIRECTORY.\n"
                                               "\n"
                                               "## Usage\n"
                                               "\n"
                                               "`mv [OPTION]... SOURCE... DEST`\n"
                                               "\n"
                                               "## Options\n"
                                               "\n"
                                               "| Option | Description |\n"
                                               "|--------|-------------|\n"
                                               "| `-f`, `--force` | Do not prompt before overwriting |\n"
                                               "| `-n`, `--no-clobber` | Do not overwrite existing files |\n"
                                               "| `-v`, `--verbose` | Explain what is being done |\n"
                                               "| `-i`, `--interactive` | Prompt before overwrite |\n"
                                               "| `--help` | Display this help |\n" };

    constexpr auto RealpathHelp = std::string_view { "# realpath\n"
                                                     "\n"
                                                     "Resolve path to absolute canonical form.\n"
                                                     "\n"
                                                     "## Usage\n"
                                                     "\n"
                                                     "`realpath PATH...`\n"
                                                     "\n"
                                                     "## Options\n"
                                                     "\n"
                                                     "| Option | Description |\n"
                                                     "|--------|-------------|\n"
                                                     "| `-h`, `--help` | Display this help |\n" };

    constexpr auto RmHelp = std::string_view {
        "# rm\n"
        "\n"
        "Remove (unlink) the FILE(s).\n"
        "\n"
        "## Usage\n"
        "\n"
        "`rm [OPTION]... [FILE]...`\n"
        "\n"
        "## Options\n"
        "\n"
        "| Option | Description |\n"
        "|--------|-------------|\n"
        "| `-f`, `--force` | Ignore nonexistent files, never prompt |\n"
        "| `-i` | Prompt before every removal |\n"
        "| `-r`, `-R`, `--recursive` | Remove directories and their contents recursively |\n"
        "| `-d`, `--dir` | Remove empty directories |\n"
        "| `-v`, `--verbose` | Explain what is being done |\n"
        "| `--help` | Display this help |\n"
    };

    constexpr auto TouchHelp = std::string_view { "# touch\n"
                                                  "\n"
                                                  "Create file or update timestamps.\n"
                                                  "\n"
                                                  "## Usage\n"
                                                  "\n"
                                                  "`touch [OPTIONS] FILE...`\n"
                                                  "\n"
                                                  "## Options\n"
                                                  "\n"
                                                  "| Option | Description |\n"
                                                  "|--------|-------------|\n"
                                                  "| `-c`, `--no-create` | Do not create files |\n"
                                                  "| `-h`, `--help` | Display this help |\n" };

    // -----------------------------------------------------------------------
    // Shared by rm, mkdir, cp and mv
    // -----------------------------------------------------------------------

    /// An option without a value.
    template <typename Options>
    struct Switch
    {
        std::string_view letters;          ///< Its short names, without the dash.
        std::string_view longName;         ///< With both dashes; empty if there is none.
        void (*apply)(Options&) = nullptr; ///< Sets it.
    };

    /// Reads the arguments of a command that has only options without a value. Shows the help if that is
    /// wanted, and refuses an unknown option: as an operand, it would name a file.
    /// @param rows All options but help.
    /// @param options Where to set them.
    /// @param help The help of the command.
    /// @return The operands; or the exit code if the command has nothing left to do.
    template <typename Options>
    [[nodiscard]] std::expected<std::vector<std::string>, int> parseSwitches(
        Context& context,
        std::span<CommandWord const> arguments,
        std::span<Switch<Options> const> rows,
        Options& options,
        std::string_view help)
    {
        auto const setLetter = [&](char letter) {
            auto const row = std::ranges::find_if(
                rows, [letter](auto const& each) { return each.letters.contains(letter); });
            if (row != rows.end())
                row->apply(options);
            return row != rows.end();
        };
        auto const setLong = [&](std::string_view name) {
            auto const row = std::ranges::find(rows, name, &Switch<Options>::longName);
            if (row != rows.end())
                row->apply(options);
            return row != rows.end();
        };

        auto operands = std::vector<std::string> {};
        auto rest = arguments.subspan(1);
        while (!rest.empty())
        {
            auto const& argument = takeNext(rest);
            if (argument.isEndOfOptions())
            {
                operands.append_range(textsOf(rest));
                break;
            }
            if (argument.is("--help") || argument.is("-h"))
                return std::unexpected(renderHelp(context, help));
            if (!argument.isOption())
            {
                operands.push_back(argument.text);
                continue;
            }
            if (!(isShortOptions(argument)
                      ? std::ranges::all_of(std::string_view { argument.text }.substr(1), setLetter)
                      : setLong(argument.text)))
            {
                context.error(unknownWordMessage(arguments.front().text, argument.text));
                return std::unexpected(1);
            }
        }
        return operands;
    }

    /// @return @p prefix and ten random letters and digits.
    [[nodiscard]] std::string randomName(std::string_view prefix)
    {
        // From the system and not from the time: two commands that run at once must not choose the same name.
        constexpr auto Characters =
            std::string_view { "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789" };
        auto random = std::random_device {};
        auto choose = std::uniform_int_distribution<std::size_t> { 0, Characters.size() - 1 };
        auto name = std::string { prefix };
        for ([[maybe_unused]] auto const each: std::views::iota(0, 10))
            name += Characters[choose(random)];
        return name;
    }

    /// @return The last part of a path, also if it ends with a separator.
    [[nodiscard]] std::filesystem::path lastPart(std::filesystem::path const& path)
    {
        return path.has_filename() ? path.filename() : path.parent_path().filename();
    }

    /// What a user answered.
    enum class Answer : std::uint8_t
    {
        No,
        Yes,
        Stopped, ///< With Ctrl-C.
    };

    /// Asks a question on the standard error and reads the answer from the standard input.
    /// @return The answer. No if there is no terminal and so nobody who could answer.
    [[nodiscard]] Answer ask(Context& context, std::string_view question)
    {
        std::ignore = platform::writeAll(context.errors, question, context.stop);
        if (!context.terminal.inputIsTerminal)
            return Answer::No;
        auto const line = context.lines().line();
        if (!line)
            return line.error() == ReadError::Stopped ? Answer::Stopped : Answer::No;
        return *line && ((*line)->text.starts_with('y') || (*line)->text.starts_with('Y')) ? Answer::Yes
                                                                                           : Answer::No;
    }

    /// Reports what `-v` asks for. The work goes on even if nobody reads that any more.
    void report(Context& context, std::string_view text)
    {
        std::ignore = context.write(text);
    }

    /// Gives a new file or link the name of an old one.
    /// @param temporary The new one, in the same directory. In any case nothing has this name any more
    /// afterwards.
    /// @return Nothing, or why it failed. The old one is still there then, except on Windows if it was a link
    ///         and only the second attempt failed.
    [[nodiscard]] std::error_code moveIntoPlace(std::filesystem::path const& temporary,
                                                std::filesystem::path const& target)
    {
        namespace fs = std::filesystem;
        auto ignored = std::error_code {};
        auto error = std::error_code {};
        fs::rename(temporary, target, error);
        if (error && fs::is_symlink(fs::symlink_status(target, ignored)))
        {
            // Windows does not replace a link to a directory.
            fs::remove(target, ignored);
            fs::rename(temporary, target, error);
        }
        // Renaming does nothing, without an error, if both are already the same file.
        fs::remove(temporary, ignored);
        return error;
    }

    /// Copies a symbolic link itself, and not what it leads to. FileSystem cannot do that, so this uses the
    /// real file system.
    [[nodiscard]] std::expected<void, std::string> copyLink(std::filesystem::path const& from,
                                                            std::filesystem::path const& target)
    {
        auto error = std::error_code {};
        // The link would take the place of the very file it leads to.
        if (!std::filesystem::is_symlink(std::filesystem::symlink_status(target, error))
            && std::filesystem::equivalent(from, target, error))
            return std::unexpected(std::format("it leads to '{}'", normalizePath(target)));
        auto const temporary = target.parent_path() / randomName(".link.");
        error.clear();
        std::filesystem::copy_symlink(from, temporary, error);
        if (!error)
            error = moveIntoPlace(temporary, target);
        if (error)
            return std::unexpected(
                std::format("Cannot copy the link '{}': {}", normalizePath(from), error.message()));
        return {};
    }

    /// Why a file or directory was not copied.
    struct CopyFailure
    {
        std::string_view action;    ///< What did not work: `create directory` or `copy`.
        std::filesystem::path path; ///< What that was done with.
        std::string reason;         ///< Why.
    };

    /// Copies one entry of a directory tree.
    /// @param target Where it goes to. Missing directories on the way are created.
    [[nodiscard]] std::expected<void, CopyFailure> copyEntry(
        Context& context,
        core::platform::FileSystem::DirectoryEntry const& entry,
        std::filesystem::path const& target,
        core::platform::OverwritePolicy policy)
    {
        auto const& directory = entry.isDirectory ? target : target.parent_path();
        if (auto const created = context.files.createDirectories(directory); !created)
            return std::unexpected(
                CopyFailure { .action = "create directory", .path = directory, .reason = created.error() });
        if (entry.isDirectory)
            return {};
        if (auto const copied = context.files.copyFile(entry.path, target, policy); !copied)
            return std::unexpected(
                CopyFailure { .action = "copy", .path = entry.path, .reason = copied.error() });
        return {};
    }
} // namespace

// ---------------------------------------------------------------------------
// rm
// ---------------------------------------------------------------------------

namespace
{
    struct RmOptions
    {
        bool recursive = false;
        bool force = false;
        bool emptyDirectories = false;
        bool verbose = false;
        bool interactive = false;
    };

    constexpr Switch<RmOptions> RmSwitches[] = {
        { .letters = "rR", .longName = "--recursive", .apply = [](RmOptions& o) { o.recursive = true; } },
        { .letters = "f", .longName = "--force", .apply = [](RmOptions& o) { o.force = true; } },
        { .letters = "d", .longName = "--dir", .apply = [](RmOptions& o) { o.emptyDirectories = true; } },
        { .letters = "v", .longName = "--verbose", .apply = [](RmOptions& o) { o.verbose = true; } },
        { .letters = "i", .longName = {}, .apply = [](RmOptions& o) { o.interactive = true; } },
    };

    /// Removes a file or an empty directory.
    /// @param name What to call it.
    /// @param unknown The reason to give if the file system has none.
    /// @return Whether it is gone. If not, that is reported.
    [[nodiscard]] bool removeOne(Context& context,
                                 std::filesystem::path const& path,
                                 std::string_view name,
                                 RmOptions const& options,
                                 std::string_view unknown = "Unknown error")
    {
        auto const removed = context.files.remove(path);
        if (!removed || !*removed)
        {
            context.error(
                std::format("rm: cannot remove '{}': {}", name, removed ? unknown : removed.error()));
            return false;
        }
        if (options.verbose)
            report(context, std::format("removed '{}'\n", name));
        return true;
    }

    /// Removes a directory and everything in it.
    /// @return Whether it is gone, if not that is reported; or that the command has to end.
    [[nodiscard]] std::expected<bool, ReadError> removeTree(Context& context,
                                                            std::string const& path,
                                                            RmOptions const& options)
    {
        // Collect first: removing entries of a directory while it is read is undefined.
        auto walkError = std::error_code {};
        auto entries = std::vector<std::filesystem::path> {};
        for (auto const& entry: context.files.walkDirectoryRecursive(path, &walkError))
        {
            if (context.stop())
                return std::unexpected(ReadError::Stopped);
            entries.push_back(entry.path);
        }
        // Remove nothing if not all of it is known, rather than a part.
        if (walkError)
        {
            context.error(std::format("rm: cannot remove '{}': {}", path, walkError.message()));
            return false;
        }

        // Children come after their parents.
        for (auto const& entry: entries | std::views::reverse)
        {
            if (context.stop())
                return std::unexpected(ReadError::Stopped);
            if (!removeOne(context, entry, normalizePath(entry), options))
                return false;
        }
        return removeOne(context, path, path, options);
    }

    /// Removes what one operand of `rm` names.
    /// @return Whether there was no error, which is reported; or that the command has to end.
    [[nodiscard]] std::expected<bool, ReadError> removeOperand(Context& context,
                                                               std::string const& path,
                                                               RmOptions const& options)
    {
        auto const canonical = std::filesystem::path(path).lexically_normal();
        if (canonical == "/" || canonical == "//" || canonical.string() == "\\")
        {
            context.error("rm: it is dangerous to operate recursively on '/'");
            return false;
        }
        if (auto const name = canonical.filename().string(); name == "." || name == "..")
        {
            context.error(std::format("rm: refusing to remove '.' or '..' directory: skipping '{}'", path));
            return false;
        }
        // `link/` stands for the directory behind the link, which must keep what is in it.
        if (!canonical.has_filename() && context.files.isSymlink(canonical.parent_path()))
        {
            context.error(std::format("rm: cannot remove '{}': Not a directory", path));
            return false;
        }
        if (!context.files.exists(path))
        {
            if (!options.force)
                context.error(std::format("rm: cannot remove '{}': No such file or directory", path));
            return options.force;
        }

        auto const isDirectory = context.files.isDirectory(path);
        if (options.interactive && !options.force)
        {
            auto const answer =
                ask(context, std::format("rm: remove {} '{}'? ", isDirectory ? "directory" : "file", path));
            if (answer == Answer::Stopped)
                return std::unexpected(ReadError::Stopped);
            if (answer == Answer::No)
                return true;
        }

        if (!isDirectory || context.files.isSymlink(path))
            return removeOne(context, path, path, options);
        if (options.recursive)
            return removeTree(context, path, options);
        if (options.emptyDirectories)
            return removeOne(context, path, path, options, "Directory not empty");
        context.error(std::format("rm: cannot remove '{}': Is a directory", path));
        return false;
    }
} // namespace

int runRm(Context& context, std::span<CommandWord const> arguments)
{
    auto options = RmOptions {};
    auto const paths = parseSwitches<RmOptions>(context, arguments, RmSwitches, options, RmHelp);
    if (!paths)
        return paths.error();
    if (paths->empty() && !options.force)
    {
        context.error("rm: missing operand");
        return 1;
    }

    auto exitCode = 0;
    for (auto const& path: *paths)
    {
        auto const removed = removeOperand(context, path, options);
        if (!removed)
            return exitCodeOf(removed.error());
        if (!*removed)
            exitCode = 1;
    }
    return exitCode;
}

// ---------------------------------------------------------------------------
// mkdir
// ---------------------------------------------------------------------------

namespace
{
    struct MkdirOptions
    {
        bool parents = false;
        bool verbose = false;
    };

    constexpr Switch<MkdirOptions> MkdirSwitches[] = {
        { .letters = "p", .longName = "--parents", .apply = [](MkdirOptions& o) { o.parents = true; } },
        { .letters = "v", .longName = "--verbose", .apply = [](MkdirOptions& o) { o.verbose = true; } },
    };
} // namespace

int runMkdir(Context& context, std::span<CommandWord const> arguments)
{
    auto options = MkdirOptions {};
    auto const paths = parseSwitches<MkdirOptions>(context, arguments, MkdirSwitches, options, MkdirHelp);
    if (!paths)
        return paths.error();
    if (paths->empty())
    {
        context.error("mkdir: missing operand");
        return 1;
    }

    auto exitCode = 0;
    for (auto const& path: *paths)
    {
        if (!options.parents && context.files.exists(path))
        {
            context.error(std::format("mkdir: cannot create directory '{}': File exists", path));
            exitCode = 1;
            continue;
        }
        auto const created =
            options.parents ? context.files.createDirectories(path) : context.files.createDirectory(path);
        if (!created)
        {
            context.error(std::format("mkdir: cannot create directory '{}': {}", path, created.error()));
            exitCode = 1;
        }
        else if (options.verbose)
        {
            report(context, std::format("mkdir: created directory '{}'\n", path));
        }
    }
    return exitCode;
}

// ---------------------------------------------------------------------------
// cp
// ---------------------------------------------------------------------------

namespace
{
    struct CpOptions
    {
        bool recursive = false;
        bool noClobber = false;
        bool verbose = false;

        [[nodiscard]] core::platform::OverwritePolicy policy() const noexcept
        {
            return noClobber ? core::platform::OverwritePolicy::Refuse
                             : core::platform::OverwritePolicy::Replace;
        }
    };

    constexpr Switch<CpOptions> CpSwitches[] = {
        { .letters = "rR", .longName = "--recursive", .apply = [](CpOptions& o) { o.recursive = true; } },
        { .letters = "f", .longName = "--force", .apply = [](CpOptions& o) { o.noClobber = false; } },
        { .letters = "n", .longName = "--no-clobber", .apply = [](CpOptions& o) { o.noClobber = true; } },
        { .letters = "v", .longName = "--verbose", .apply = [](CpOptions& o) { o.verbose = true; } },
    };

    /// @return Whether there is something at @p path, be it a link that leads nowhere.
    [[nodiscard]] bool isTaken(core::platform::FileSystem const& files, std::filesystem::path const& path)
    {
        return files.exists(path) || files.isSymlink(path);
    }

    /// @return Whether @p path is @p directory or would be somewhere below it.
    [[nodiscard]] bool isWithin(Context const& context,
                                std::filesystem::path const& path,
                                std::filesystem::path const& directory)
    {
        // Some libraries leave a relative path relative if nothing of it exists.
        auto const current = context.workingDirectory.currentDirectory();
        auto const inner = context.files.weaklyCanonical(current / path);
        auto outer = context.files.weaklyCanonical(current / directory);
        if (!outer.has_filename())
            outer = outer.parent_path();
        return std::ranges::mismatch(outer, inner).in1 == outer.end();
    }

    /// Copies everything in a directory.
    /// @param source The directory as the user named it.
    /// @return Whether there was no error, which is reported; or that the command has to end.
    [[nodiscard]] std::expected<bool, ReadError> copyTree(Context& context,
                                                          std::string const& source,
                                                          std::filesystem::path const& target,
                                                          CpOptions const& options)
    {
        auto const from = std::filesystem::path(source);
        if (isWithin(context, target, from))
        {
            context.error(std::format(
                "cp: cannot copy a directory, '{}', into itself, '{}'", source, normalizePath(target)));
            return false;
        }
        if (auto const created = context.files.createDirectories(target); !created)
        {
            context.error(
                std::format("cp: cannot create directory '{}': {}", normalizePath(target), created.error()));
            return false;
        }

        auto allCopied = true;
        auto walkError = std::error_code {};
        // Parents come before what is in them.
        for (auto const& entry: context.files.walkDirectoryRecursive(from, &walkError))
        {
            if (context.stop())
                return std::unexpected(ReadError::Stopped);
            auto const entryTarget = target / entry.path.lexically_relative(from);
            auto const isDirectory = entry.isDirectory && !entry.isSymlink;
            if (!isDirectory && options.noClobber && isTaken(context.files, entryTarget))
                continue;
            auto const copied =
                entry.isSymlink
                    ? copyLink(entry.path, entryTarget).transform_error([&](std::string const& reason) {
                          return CopyFailure { .action = "copy", .path = entry.path, .reason = reason };
                      })
                    : copyEntry(context, entry, entryTarget, options.policy());
            if (!copied)
            {
                auto const& [action, path, reason] = copied.error();
                context.error(std::format("cp: cannot {} '{}': {}", action, normalizePath(path), reason));
                allCopied = false;
            }
            else if (options.verbose && !isDirectory)
            {
                report(context,
                       std::format("'{}' -> '{}'\n", normalizePath(entry.path), normalizePath(entryTarget)));
            }
        }
        if (walkError)
        {
            context.error(std::format("cp: cannot copy '{}': {}", source, walkError.message()));
            allCopied = false;
        }
        return allCopied;
    }

    /// Copies what one operand of `cp` names.
    /// @param target Where it goes to.
    /// @return Whether there was no error, which is reported; or that the command has to end.
    [[nodiscard]] std::expected<bool, ReadError> copyOperand(Context& context,
                                                             std::string const& source,
                                                             std::filesystem::path const& target,
                                                             CpOptions const& options)
    {
        auto const from = std::filesystem::path(source);
        // A link that is named is followed, also with -r: a backup must not become a link to the original.
        if (!context.files.exists(from))
        {
            context.error(std::format("cp: cannot stat '{}': No such file or directory", source));
            return false;
        }
        auto const isDirectory = context.files.isDirectory(from);
        if (isDirectory && !options.recursive)
        {
            context.error(std::format("cp: -r not specified; omitting directory '{}'", source));
            return false;
        }

        if (isDirectory)
            return copyTree(context, source, target, options);
        if (options.noClobber && isTaken(context.files, target))
            return true;
        if (auto const copied = context.files.copyFile(from, target, options.policy()); !copied)
        {
            context.error(std::format(
                "cp: cannot copy '{}' to '{}': {}", source, normalizePath(target), copied.error()));
            return false;
        }
        if (options.verbose)
            report(context, std::format("'{}' -> '{}'\n", source, normalizePath(target)));
        return true;
    }
} // namespace

int runCp(Context& context, std::span<CommandWord const> arguments)
{
    auto options = CpOptions {};
    auto const paths = parseSwitches<CpOptions>(context, arguments, CpSwitches, options, CpHelp);
    if (!paths)
        return paths.error();
    if (paths->empty())
    {
        context.error("cp: missing file operand");
        return 1;
    }
    if (paths->size() < 2)
    {
        context.error(std::format("cp: missing destination file operand after '{}'", paths->front()));
        return 1;
    }

    auto const destination = std::filesystem::path(paths->back());
    auto const sources = std::span { *paths }.first(paths->size() - 1);
    // Decided once: a directory that vanishes meanwhile must not become a file that gets all the sources.
    auto const intoDirectory = context.files.isDirectory(destination);
    if (sources.size() > 1 && !intoDirectory)
    {
        context.error(std::format("cp: target '{}' is not a directory", normalizePath(destination)));
        return 1;
    }

    auto exitCode = 0;
    for (auto const& source: sources)
    {
        // `foo/` goes into the directory as `foo`, `foo/.` and `foo/..` go there without a name of their own.
        auto const name = lastPart(source);
        auto const target = intoDirectory && name != "." && name != ".." ? destination / name : destination;
        auto const copied = copyOperand(context, source, target, options);
        if (!copied)
            return exitCodeOf(copied.error());
        if (!*copied)
            exitCode = 1;
    }
    return exitCode;
}

// ---------------------------------------------------------------------------
// mv
// ---------------------------------------------------------------------------

namespace
{
    struct MvOptions
    {
        /// What to do if the target exists. The last option wins.
        enum class Existing : std::uint8_t
        {
            Replace,
            Keep,
            Ask,
        };

        Existing existing = Existing::Replace;
        bool verbose = false;
    };

    constexpr Switch<MvOptions> MvSwitches[] = {
        { .letters = "f",
          .longName = "--force",
          .apply = [](MvOptions& o) { o.existing = MvOptions::Existing::Replace; } },
        { .letters = "n",
          .longName = "--no-clobber",
          .apply = [](MvOptions& o) { o.existing = MvOptions::Existing::Keep; } },
        { .letters = "v", .longName = "--verbose", .apply = [](MvOptions& o) { o.verbose = true; } },
        { .letters = "i",
          .longName = "--interactive",
          .apply = [](MvOptions& o) { o.existing = MvOptions::Existing::Ask; } },
    };

    /// Why copying ended early.
    struct MoveFailure
    {
        ReadError error = ReadError::Failed; ///< Whether it was asked to end.
        std::string reason;                  ///< What failed otherwise.
    };

    /// Copies a file or a directory to another file system. Links stay links. Ends at the first error, since
    /// a source that was copied only in part must not be removed.
    [[nodiscard]] std::expected<void, MoveFailure> copyForMove(Context& context,
                                                               std::filesystem::path const& from,
                                                               std::filesystem::path const& target)
    {
        using core::platform::OverwritePolicy;
        auto const failed = [](std::string reason) {
            return std::unexpected(MoveFailure { .reason = std::move(reason) });
        };
        auto const isLink = context.files.isSymlink(from);
        if (isLink || !context.files.isDirectory(from))
        {
            auto const copied = isLink ? copyLink(from, target)
                                       : context.files.copyFile(from, target, OverwritePolicy::Replace);
            return copied.transform_error(
                [](std::string const& reason) { return MoveFailure { .reason = reason }; });
        }
        if (auto const created = context.files.createDirectories(target); !created)
            return failed(created.error());

        auto walkError = std::error_code {};
        for (auto const& entry: context.files.walkDirectoryRecursive(from, &walkError))
        {
            if (context.stop())
                return std::unexpected(MoveFailure { .error = ReadError::Stopped });
            auto const entryTarget = target / entry.path.lexically_relative(from);
            if (entry.isSymlink)
            {
                if (auto const copied = copyLink(entry.path, entryTarget); !copied)
                    return failed(copied.error());
                continue;
            }
            auto const copied = copyEntry(context, entry, entryTarget, OverwritePolicy::Replace);
            if (!copied)
                return failed(copied.error().reason);
        }
        if (walkError)
            return failed(walkError.message());
        return {};
    }

    /// Whether @p from and @p to are two names of one file that differ only in case.
    ///
    /// Where case matters, `foo` and `Foo` can both be there, and then the directory lists both.
    [[nodiscard]] bool isChangeOfCase(core::platform::FileSystem const& files,
                                      std::filesystem::path const& from,
                                      std::filesystem::path const& to)
    {
        if (!core::platform::isCaseOnlyRename(from, to))
            return false;
        auto const parent = (from.has_filename() ? from : from.parent_path()).parent_path();
        auto const entries = files.listDirectory(parent.empty() ? "." : parent);
        if (!entries)
            return false;
        auto const lists = [&](std::filesystem::path const& path) {
            return std::ranges::any_of(
                *entries, [&](auto const& entry) { return entry.path.filename() == lastPart(path); });
        };
        return !lists(from) || !lists(to);
    }

    /// Moves what one operand of `mv` names.
    /// @param target Where it goes to.
    /// @return Whether there was no error, which is reported; or that the command has to end.
    [[nodiscard]] std::expected<bool, ReadError> moveTo(Context& context,
                                                        std::string const& source,
                                                        std::filesystem::path const& target,
                                                        MvOptions const& options)
    {
        auto const from = std::filesystem::path(source);
        auto const fail = [&](std::string_view reason) {
            context.error(
                std::format("mv: cannot move '{}' to '{}': {}", source, normalizePath(target), reason));
            return false;
        };

        if (auto const renamed = context.files.rename(from, target); !renamed)
        {
            auto const& reason = renamed.error();
            if (!platform::isOtherFileSystem(reason))
                return fail(reason);

            if (auto const copied = copyForMove(context, from, target); !copied)
            {
                if (copied.error().error == ReadError::Stopped)
                    return std::unexpected(ReadError::Stopped);
                return fail(copied.error().reason);
            }
            if (auto const removed = context.files.removeAll(from); !removed)
            {
                context.error(std::format("mv: moved '{}' to '{}' but failed to remove source: {}",
                                          source,
                                          normalizePath(target),
                                          removed.error()));
                return false;
            }
        }
        if (options.verbose)
            report(context, std::format("'{}' -> '{}'\n", source, normalizePath(target)));
        return true;
    }
} // namespace

int runMv(Context& context, std::span<CommandWord const> arguments)
{
    using Existing = MvOptions::Existing;

    auto options = MvOptions {};
    auto const paths = parseSwitches<MvOptions>(context, arguments, MvSwitches, options, MvHelp);
    if (!paths)
        return paths.error();
    if (paths->empty())
    {
        context.error("mv: missing file operand");
        return 1;
    }
    if (paths->size() == 1)
    {
        context.error(std::format("mv: missing destination file operand after '{}'", paths->front()));
        return 1;
    }

    auto const destination = std::filesystem::path(paths->back());
    auto const sources = std::span { *paths }.first(paths->size() - 1);
    auto const intoDirectory = context.files.isDirectory(destination);
    if (sources.size() > 1 && !intoDirectory)
    {
        context.error(std::format("mv: target '{}' is not a directory", normalizePath(destination)));
        return 1;
    }

    // `mv foo Foo` only changes the case of a name. Where case does not matter, `Foo` exists already, as it
    // is the source itself: it must neither be moved into itself nor count as something to overwrite.
    auto const onlyChangesCase =
        sources.size() == 1 && isChangeOfCase(context.files, sources.front(), destination);

    auto exitCode = 0;
    for (auto const& source: sources)
    {
        auto const from = std::filesystem::path(source);
        if (!context.files.exists(from))
        {
            context.error(std::format("mv: cannot stat '{}': No such file or directory", source));
            exitCode = 1;
            continue;
        }

        auto const target = intoDirectory && !onlyChangesCase ? destination / lastPart(from) : destination;
        if (options.existing != Existing::Replace && !onlyChangesCase && context.files.exists(target))
        {
            if (options.existing == Existing::Keep)
                continue;
            auto const answer = ask(context, std::format("mv: overwrite '{}'? ", normalizePath(target)));
            if (answer == Answer::Stopped)
                return StoppedExitCode;
            if (answer == Answer::No)
                continue;
        }

        auto const moved = moveTo(context, source, target, options);
        if (!moved)
            return exitCodeOf(moved.error());
        if (!*moved)
            exitCode = 1;
    }
    return exitCode;
}

// ---------------------------------------------------------------------------
// realpath, touch, ln
//
// FileSystem can neither resolve a path that has to exist, nor set times, nor create links. So these three
// use the real file system.
// ---------------------------------------------------------------------------

int runRealpath(Context& context, std::span<CommandWord const> arguments)
{
    auto const operands = operandsUnlessHelp(arguments);
    auto const paths = operands.transform(textsOf);
    if (!paths)
        return renderHelp(context, RealpathHelp);
    if (paths->empty())
    {
        context.error("realpath: missing operand");
        return 1;
    }

    auto exitCode = 0;
    for (auto const& path: *paths)
    {
        auto error = std::error_code {};
        auto const canonical = std::filesystem::canonical(path, error);
        if (error)
        {
            context.error(std::format("realpath: {}: {}", path, error.message()));
            exitCode = 1;
        }
        else if (!context.write(normalizePath(canonical) + "\n"))
        {
            break;
        }
    }
    return exitCode;
}

int runTouch(Context& context, std::span<CommandWord const> arguments)
{
    auto createsFiles = true;
    auto files = std::vector<std::string> {};
    auto rest = arguments.subspan(1);
    while (!rest.empty())
    {
        auto const& argument = takeNext(rest);
        if (argument.isEndOfOptions())
        {
            files.append_range(textsOf(rest));
            break;
        }
        if (argument.is("-h") || argument.is("--help"))
            return renderHelp(context, TouchHelp);
        if (argument.is("-c") || argument.is("--no-create"))
        {
            createsFiles = false;
        }
        else if (argument.isOption())
        {
            context.error(unknownWordMessage("touch", argument.text));
            return 1;
        }
        else
        {
            files.push_back(argument.text);
        }
    }
    if (files.empty())
    {
        context.error("touch: missing file operand");
        return 1;
    }

    auto exitCode = 0;
    for (auto const& file: files)
    {
        auto const path = std::filesystem::path(file);
        auto error = std::error_code {};
        if (std::filesystem::exists(path, error))
        {
            std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), error);
            if (error)
            {
                context.error(std::format("touch: cannot touch '{}': {}", file, error.message()));
                exitCode = 1;
            }
        }
        else if (createsFiles && !std::ofstream { path })
        {
            context.error(std::format("touch: cannot touch '{}': Permission denied", file));
            exitCode = 1;
        }
    }
    return exitCode;
}

namespace
{
    struct LnOptions
    {
        bool help = false;
        bool symbolic = false;
        bool force = false;
        bool noDereference = false;
        bool verbose = false;
        std::optional<std::string> directory; ///< `-t`: where all links go.
        std::vector<std::string> operands;
    };

    /// Reads the arguments of `ln`.
    /// @return The options, or what is wrong with them.
    [[nodiscard]] std::expected<LnOptions, std::string> parseLnArguments(
        std::span<CommandWord const> arguments)
    {
        constexpr auto DirectoryOption = std::string_view { "--target-directory=" };

        auto options = LnOptions {};
        auto rest = arguments.subspan(1);
        while (!rest.empty())
        {
            auto const& argument = takeNext(rest);
            if (argument.isEndOfOptions())
            {
                options.operands.append_range(textsOf(rest));
                break;
            }
            if (argument.is("--help"))
            {
                options.help = true;
                break;
            }
            if (argument.is("--no-dereference"))
            {
                options.noDereference = true;
                continue;
            }
            if (argument.isOption() && argument.text.starts_with(DirectoryOption))
            {
                options.directory = argument.text.substr(DirectoryOption.size());
                continue;
            }
            if (!argument.isOption())
            {
                options.operands.push_back(argument.text);
                continue;
            }
            if (!isShortOptions(argument))
                return std::unexpected(unknownWordMessage("ln", argument.text));
            for (auto const letter: std::string_view { argument.text }.substr(1))
            {
                switch (letter)
                {
                    case 's': options.symbolic = true; break;
                    case 'f': options.force = true; break;
                    case 'n': options.noDereference = true; break;
                    case 'v': options.verbose = true; break;
                    case 't':
                        if (rest.empty())
                            return std::unexpected("ln: option requires an argument -- 't'");
                        options.directory = takeNext(rest).text;
                        break;
                    default: return std::unexpected(unknownWordMessage("ln", argument.text));
                }
            }
        }
        return options;
    }

    /// Whether two paths are the same entry of the same directory. Two links to one file are not.
    [[nodiscard]] bool isSameEntry(std::filesystem::path const& left, std::filesystem::path const& right)
    {
        auto error = std::error_code {};
        if (core::platform::isCaseOnlyRename(left, right))
            return std::filesystem::equivalent(left, right, error);
        return lastPart(left) == lastPart(right)
               && std::filesystem::equivalent(left.parent_path() / ".", right.parent_path() / ".", error);
    }

    /// Creates a link where there is nothing yet.
    [[nodiscard]] std::error_code makeLink(std::filesystem::path const& target,
                                           std::filesystem::path const& link,
                                           LnOptions const& options)
    {
        auto error = std::error_code {};
        if (options.symbolic)
            std::filesystem::create_symlink(target, link, error);
        else
            std::filesystem::create_hard_link(target, link, error);
        return error;
    }

    /// Puts a link in the place of a file or another link, which is gone only once the new link is there.
    /// @param status What is there now.
    /// @return Nothing, or why it failed. The old file is still there then.
    [[nodiscard]] std::expected<void, std::string> replaceByLink(std::filesystem::path const& target,
                                                                 std::filesystem::path const& link,
                                                                 std::filesystem::file_status const& status,
                                                                 LnOptions const& options)
    {
        namespace fs = std::filesystem;

        if (fs::is_directory(status))
            return std::unexpected("Is a directory");
        // What a symbolic link says starts at the link.
        if (isSameEntry(options.symbolic ? link.parent_path() / target : target, link))
            return std::unexpected("They are the same file");
        auto error = std::error_code {};
        if (!options.symbolic && !fs::is_symlink(status) && fs::equivalent(target, link, error))
            return {}; // Already done.

        auto const temporary = link.parent_path() / randomName(".ln.");
        if (error = makeLink(target, temporary, options); error)
            return std::unexpected(error.message());
        if (error = moveIntoPlace(temporary, link); error)
            return std::unexpected(error.message());
        return {};
    }

    /// Creates one link.
    /// @return The exit code. An error is reported.
    [[nodiscard]] int createLink(Context& context,
                                 std::string const& target,
                                 std::string const& link,
                                 LnOptions const& options)
    {
        namespace fs = std::filesystem;

        // exists() would follow a link, and so overlook one that leads nowhere.
        auto error = std::error_code {};
        auto const status = fs::symlink_status(link, error);
        auto const isReplaced =
            fs::exists(status) && (options.force || (options.noDereference && fs::is_symlink(status)));

        auto created = std::expected<void, std::string> {};
        if (isReplaced)
            created = replaceByLink(target, link, status, options);
        else if (auto const failure = makeLink(target, link, options); failure)
            created = std::unexpected(failure.message());
        if (!created)
        {
            context.error(
                std::format("ln: failed to create link '{}' -> '{}': {}", link, target, created.error()));
            return 1;
        }
        if (options.verbose)
            report(context, std::format("'{}' -> '{}'\n", link, target));
        return 0;
    }

    /// @return The path of a link in @p directory that is called like its target.
    [[nodiscard]] std::string linkIn(std::string const& directory, std::string const& target)
    {
        return (std::filesystem::path(directory) / lastPart(target)).string();
    }

    /// Creates a link in @p directory to each of the targets.
    /// @return The exit code. Errors are reported.
    [[nodiscard]] int createLinksIn(Context& context,
                                    std::string const& directory,
                                    std::span<std::string const> targets,
                                    LnOptions const& options)
    {
        auto error = std::error_code {};
        if (!std::filesystem::is_directory(directory, error))
        {
            context.error(std::format("ln: target directory '{}' is not a directory", directory));
            return 1;
        }
        auto exitCode = 0;
        for (auto const& target: targets)
            if (createLink(context, target, linkIn(directory, target), options) != 0)
                exitCode = 1;
        return exitCode;
    }
} // namespace

int runLn(Context& context, std::span<CommandWord const> arguments)
{
    namespace fs = std::filesystem;

    auto const options = parseLnArguments(arguments);
    if (!options)
    {
        context.error(options.error());
        return 1;
    }
    if (options->help)
        return renderHelp(context, LnHelp);

    auto const operands = std::span { options->operands };
    if (operands.empty())
    {
        context.error("ln: missing file operand");
        return 1;
    }
    if (options->directory)
        return createLinksIn(context, *options->directory, operands, *options);
    if (operands.size() == 1)
        return createLink(context, operands.front(), lastPart(operands.front()).string(), *options);
    if (operands.size() > 2)
        return createLinksIn(context, operands.back(), operands.first(operands.size() - 1), *options);

    // With -n, a link to a directory is something to replace, and not where the new link goes.
    auto const& target = operands[0];
    auto const& destination = operands[1];
    auto error = std::error_code {};
    auto const isPlainLink = options->noDereference && fs::is_symlink(fs::symlink_status(destination, error));
    auto const intoDirectory = !isPlainLink && fs::is_directory(destination, error);
    return createLink(context, target, intoDirectory ? linkIn(destination, target) : destination, *options);
}

// ---------------------------------------------------------------------------
// mktemp
// ---------------------------------------------------------------------------

int runMktemp(Context& context, std::span<CommandWord const> arguments)
{
    auto createsDirectory = false;
    auto parent = std::filesystem::path {};
    auto rest = arguments.subspan(1);
    while (!rest.empty())
    {
        auto const& argument = takeNext(rest);
        if (argument.is("--help"))
            return renderHelp(context, MktempHelp);
        if (argument.is("-d"))
        {
            createsDirectory = true;
        }
        else if (argument.is("-p"))
        {
            if (rest.empty())
            {
                context.error("mktemp: -p requires an argument");
                return 1;
            }
            parent = takeNext(rest).text;
        }
        else
        {
            context.error(unknownWordMessage("mktemp", argument.text));
            return 1;
        }
    }
    if (parent.empty())
        parent = context.system.temporaryDirectory(context.environment);

    // Only the owner may look at what is in it.
    auto const path = parent / randomName("tmp.");
    if (createsDirectory)
    {
        auto const created = context.files.createDirectory(path).and_then(
            [&] { return context.files.setPermissions(path, std::filesystem::perms::owner_all); });
        if (!created)
        {
            context.error(std::format(
                "mktemp: failed to create directory '{}': {}", normalizePath(path), created.error()));
            return 1;
        }
    }
    else if (!context.files.createNewFile(path))
    {
        context.error(std::format("mktemp: failed to create file '{}'", normalizePath(path)));
        return 1;
    }
    std::ignore = context.write(normalizePath(path) + "\n");
    return 0;
}

} // namespace endo::commands
