// SPDX-License-Identifier: Apache-2.0
#include <core/platform/FileSystem.hpp>
#include <core/platform/PathUtils.hpp>

#include <algorithm>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>

#include <commands/Commands.hpp>
#include <commands/FindExpression.hpp>
#include <commands/Rendering.hpp>
#include <commands/StopCheck.hpp>

namespace endo::commands
{

namespace
{
    using core::platform::FileSystem;

    constexpr auto FindHelp = std::string_view {
        "# find\n"
        "\n"
        "Search for files in a directory hierarchy.\n"
        "\n"
        "## Usage\n"
        "\n"
        "`find [PATH...] [EXPRESSION]`\n"
        "\n"
        "If no PATH is given, the current directory is used.\n"
        "\n"
        "## Options\n"
        "\n"
        "| Option | Description |\n"
        "|--------|-------------|\n"
        "| `-maxdepth N` | Descend at most N levels |\n"
        "| `-mindepth N` | Do not apply tests at levels less than N |\n"
        "| `-print0` | Print entries separated by null instead of newline |\n"
        "| `--help` | Display this help |\n"
        "\n"
        "## Predicates\n"
        "\n"
        "| Predicate | Description |\n"
        "|-----------|-------------|\n"
        "| `-name PATTERN` | Match filename against glob pattern |\n"
        "| `-iname PATTERN` | Like `-name` but case-insensitive |\n"
        "| `-path PATTERN` | Match full path against glob pattern |\n"
        "| `-ipath PATTERN` | Like `-path` but case-insensitive |\n"
        "| `-type TYPE` | Match file type: `f` (file), `d` (directory), `l` (symlink) |\n"
        "| `-size [+\\|-]N[c\\|k\\|M\\|G]` | Match file size (c=bytes, k=KiB, M=MiB, G=GiB) |\n"
        "| `-mtime [+\\|-]N` | Match modification time in 24-hour periods |\n"
        "| `-newer FILE` | Match files newer than FILE |\n"
        "| `-empty` | Match empty files or directories |\n"
        "\n"
        "## Operators\n"
        "\n"
        "| Operator | Description |\n"
        "|----------|-------------|\n"
        "| `-a`, `-and` | Logical AND (implicit between predicates) |\n"
        "| `-o`, `-or` | Logical OR |\n"
        "| `-not`, `!` | Logical NOT |\n"
        "| `( expr )` | Group expressions |\n"
    };

    [[nodiscard]] std::filesystem::file_type typeOf(FileSystem::DirectoryEntry const& entry)
    {
        if (entry.isSymlink)
            return std::filesystem::file_type::symlink;
        if (entry.isDirectory)
            return std::filesystem::file_type::directory;
        if (entry.isRegularFile)
            return std::filesystem::file_type::regular;
        return std::filesystem::file_type::unknown;
    }

    /// Whether @p entry is one of those the expression selects.
    /// @param expression Null selects all.
    [[nodiscard]] bool isSelected(FileSystem const& files,
                                  FileSystem::DirectoryEntry const& entry,
                                  find::Expr const* expression)
    {
        if (expression == nullptr)
            return true;
        // Size and time cost a system call each, so ask only if the expression needs them.
        auto const needsSize = expression->requiresSize() && entry.isRegularFile;
        return expression->evaluate(find::FindEntry {
            .path = entry.path,
            .filename = entry.path.filename().string(),
            .type = typeOf(entry),
            .size = needsSize ? files.fileSize(entry.path).value_or(0) : 0,
            .mtime = expression->requiresMtime()
                         ? files.lastWriteTime(entry.path).value_or(std::filesystem::file_time_type {})
                         : std::filesystem::file_time_type {},
            .depth = entry.depth,
            // Asked of the file system the command was given. The whole directory is listed: a walk could
            // stop at the first entry, but would show one that cannot be read as empty.
            .isEmptyDirectory = find::DirectoryEmptiness { [&files, &entry] {
                return files.listDirectory(entry.path)
                    .transform([](auto const& entries) { return entries.empty(); })
                    .value_or(false);
            } },
        });
    }
} // namespace

namespace
{
    /// @param words The arguments of `find`, without its name.
    [[nodiscard]] bool wantsHelp(std::span<CommandWord const> words)
    {
        return std::ranges::any_of(
            words, [](CommandWord const& word) { return word.is("--help") || word.is("-h"); });
    }
} // namespace

bool refusesFind(std::span<CommandWord const> words)
{
    return !wantsHelp(words) && !find::parseFindArgs(words);
}

int runFind(Context& context, std::span<CommandWord const> arguments)
{
    if (wantsHelp(arguments.subspan(1)))
        return renderHelp(context, FindHelp);

    auto const parsed = find::parseFindArgs(arguments.subspan(1));
    if (!parsed)
    {
        context.error(std::format("find: {}", parsed.error()));
        return 1;
    }
    auto const& [options, expression] = *parsed;
    auto const minDepth = options.minDepth.value_or(0);

    // Writes the entry if it is selected.
    // Returns whether that worked.
    auto const visit = [&](FileSystem::DirectoryEntry const& entry) {
        if (entry.depth < minDepth || !isSelected(context.files, entry, expression.get()))
            return true;
        return context.write(core::platform::normalizePath(entry.path) + (options.print0 ? '\0' : '\n'));
    };

    auto stop = StopCheck { context.stop };
    auto exitCode = 0;
    for (auto const& root: options.searchPaths)
    {
        if (minDepth <= 0)
        {
            if (!context.files.exists(root))
            {
                context.error(std::format("find: '{}': No such file or directory",
                                          core::platform::normalizePath(root)));
                exitCode = 1;
                continue;
            }
            if (!visit({ .path = root,
                         .isDirectory = context.files.isDirectory(root),
                         .isRegularFile = context.files.isRegularFile(root) && !context.files.isSymlink(root),
                         .isSymlink = context.files.isSymlink(root) }))
                return 0;
        }
        if (options.maxDepth == 0)
            continue;
        for (auto const& entry: context.files.walkDirectoryRecursive(root))
        {
            if (stop())
                return StoppedExitCode;
            if ((!options.maxDepth || entry.depth <= *options.maxDepth) && !visit(entry))
                return 0;
        }
    }
    return exitCode;
}

} // namespace endo::commands
