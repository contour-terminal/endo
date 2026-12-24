// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <agent/CommandSafetyAnalyzer.hpp>

namespace endo::agent
{

namespace
{
    /// Extracts the base command name from a potentially qualified path.
    /// e.g. "/usr/bin/ls" → "ls", "ls -la" → "ls".
    auto extractBaseCommand(std::string_view segment) -> std::string_view
    {
        // Trim leading whitespace.
        while (!segment.empty() && (segment.front() == ' ' || segment.front() == '\t'))
            segment.remove_prefix(1);

        // Handle env prefix: "env VAR=val cmd" → skip to cmd.
        if (segment.starts_with("env "))
        {
            segment.remove_prefix(4);
            while (!segment.empty() && (segment.front() == ' ' || segment.front() == '\t'))
                segment.remove_prefix(1);
            // Skip VAR=val pairs.
            while (!segment.empty() && segment.find('=') < segment.find(' '))
            {
                auto const space = segment.find(' ');
                if (space == std::string_view::npos)
                    break;
                segment.remove_prefix(space + 1);
                while (!segment.empty() && (segment.front() == ' ' || segment.front() == '\t'))
                    segment.remove_prefix(1);
            }
        }

        // Handle sudo prefix.
        if (segment.starts_with("sudo "))
        {
            segment.remove_prefix(5);
            while (!segment.empty() && (segment.front() == ' ' || segment.front() == '\t'))
                segment.remove_prefix(1);
            // Skip sudo flags like -u, -E, etc.
            while (!segment.empty() && segment.front() == '-')
            {
                auto const space = segment.find(' ');
                if (space == std::string_view::npos)
                    break;
                segment.remove_prefix(space + 1);
                while (!segment.empty() && (segment.front() == ' ' || segment.front() == '\t'))
                    segment.remove_prefix(1);
            }
        }

        // Find end of command word.
        auto const space = segment.find(' ');
        auto const cmdPath = (space != std::string_view::npos) ? segment.substr(0, space) : segment;

        // Strip path prefix: "/usr/bin/ls" → "ls".
        auto const slash = cmdPath.rfind('/');
        return (slash != std::string_view::npos) ? cmdPath.substr(slash + 1) : cmdPath;
    }

    /// Splits a command string into segments by pipes and chain operators.
    auto splitCommandSegments(std::string_view command) -> std::vector<std::string_view>
    {
        auto segments = std::vector<std::string_view> {};
        auto start = size_t { 0 };
        auto inSingleQuote = false;
        auto inDoubleQuote = false;

        for (auto i = size_t { 0 }; i < command.size(); ++i)
        {
            auto const c = command[i];
            if (c == '\'' && !inDoubleQuote)
            {
                inSingleQuote = !inSingleQuote;
            }
            else if (c == '"' && !inSingleQuote)
            {
                inDoubleQuote = !inDoubleQuote;
            }
            else if (!inSingleQuote && !inDoubleQuote)
            {
                if (c == '|' || c == ';')
                {
                    if (i > start)
                        segments.push_back(command.substr(start, i - start));
                    start = i + 1;
                    // Skip "||" as a single operator.
                    if (c == '|' && i + 1 < command.size() && command[i + 1] == '|')
                        ++i, start = i + 1;
                }
                else if (c == '&')
                {
                    if (i > start)
                        segments.push_back(command.substr(start, i - start));
                    start = i + 1;
                    // Skip "&&" as a single operator.
                    if (i + 1 < command.size() && command[i + 1] == '&')
                        ++i, start = i + 1;
                }
            }
        }
        if (start < command.size())
            segments.push_back(command.substr(start));

        return segments;
    }

    /// What the arguments of a read-only command may be. What a rule does not name is asked about.
    enum class ArgumentRule : uint8_t
    {
        Any,        ///< No argument of the command can change anything.
        None,       ///< It is read-only only without arguments.
        ListedOnly, ///< Options have to be listed. At most `maxOperands` words are none.
    };

    /// A command that is read-only if its arguments follow the rule.
    struct ReadOnlyCommand
    {
        std::string_view name;                   ///< The name.
        ArgumentRule rule = ArgumentRule::Any;   ///< What its arguments may be.
        std::string_view letters;                ///< The letters that `-abc` may consist of.
        std::span<std::string_view const> words; ///< Whole options, without what follows a `=`.
        size_t maxOperands = SIZE_MAX;           ///< How many words may be no options.
        char operandStart = 0;                   ///< What each of these has to start with; 0: anything.
    };

    /// `-delete`, `-exec`, `-ok` and `-fprint` are missing: they delete, run programs and write files.
    constexpr auto FindWords = std::to_array<std::string_view>({
        "-a",         "-amin",     "-and",        "-atime",    "-cmin",  "-ctime",  "-daystart", "-depth",
        "-empty",     "-false",    "-group",      "-iname",    "-ipath", "-iregex", "-links",    "-ls",
        "-maxdepth",  "-mindepth", "-mmin",       "-mount",    "-mtime", "-name",   "-newer",    "-not",
        "-o",         "-or",       "-path",       "-perm",     "-print", "-print0", "-printf",   "-prune",
        "-quit",      "-readable", "-regex",      "-samefile", "-size",  "-true",   "-type",     "-user",
        "-wholename", "-writable", "-executable", "-xdev",
    });

    /// `--output` and `--compress-program` are missing, so are abbreviations.
    constexpr auto SortWords = std::to_array<std::string_view>({
        "--field-separator",
        "--general-numeric-sort",
        "--human-numeric-sort",
        "--ignore-case",
        "--key",
        "--numeric-sort",
        "--reverse",
        "--unique",
        "--version-sort",
        "--zero-terminated",
    });

    /// `--set` is missing.
    constexpr auto DateWords = std::to_array<std::string_view>(
        { "--iso-8601", "--rfc-3339", "--rfc-email", "--universal", "--utc" });

    /// `-o` is missing.
    constexpr auto TreeWords =
        std::to_array<std::string_view>({ "--dirsfirst", "--gitignore", "--noreport" });

    /// `--pre` and `--hostname-bin` are missing: they run programs. So is `--follow`, see FollowingOptions.
    constexpr auto RipgrepWords = std::to_array<std::string_view>({
        "--after-context",
        "--before-context",
        "--color",
        "--context",
        "--count",
        "--files",
        "--files-with-matches",
        "--files-without-match",
        "--fixed-strings",
        "--glob",
        "--heading",
        "--hidden",
        "--iglob",
        "--ignore-case",
        "--invert-match",
        "--json",
        "--line-number",
        "--max-count",
        "--max-depth",
        "--multiline",
        "--no-heading",
        "--no-ignore",
        "--no-line-number",
        "--only-matching",
        "--pcre2",
        "--regexp",
        "--smart-case",
        "--sort",
        "--stats",
        "--type",
        "--type-list",
        "--type-not",
        "--word-regexp",
    });

    /// `--exec` and `--exec-batch` are missing, and `--follow`, see FollowingOptions.
    constexpr auto FdWords = std::to_array<std::string_view>({
        "--absolute-path",
        "--extension",
        "--fixed-strings",
        "--full-path",
        "--glob",
        "--hidden",
        "--ignore-case",
        "--max-depth",
        "--max-results",
        "--no-ignore",
        "--type",
    });

    /// `--compile` and `--uncompress` are missing.
    constexpr auto FileWords = std::to_array<std::string_view>(
        { "--brief", "--dereference", "--mime", "--mime-encoding", "--mime-type" });

    // clang-format off
    constexpr auto ReadOnlyCommands = std::to_array<ReadOnlyCommand>({
        { .name = "basename" }, { .name = "cat" }, { .name = "column" }, { .name = "cut" },
        { .name = "date", .rule = ArgumentRule::ListedOnly, .letters = "IRu", .words = DateWords, .operandStart = '+' },
        { .name = "df" }, { .name = "diff" }, { .name = "dirname" }, { .name = "du" }, { .name = "echo" },
        { .name = "egrep" },
        { .name = "env", .rule = ArgumentRule::None }, // With arguments it runs a program.
        { .name = "exa" }, { .name = "expr" }, { .name = "false" },
        { .name = "fd", .rule = ArgumentRule::ListedOnly, .letters = "FHIadegistu0123456789", .words = FdWords },
        { .name = "fgrep" },
        { .name = "file", .rule = ArgumentRule::ListedOnly, .letters = "0Lbhikrs", .words = FileWords },
        { .name = "find", .rule = ArgumentRule::ListedOnly, .letters = "HP", .words = FindWords },
        { .name = "free" }, { .name = "grep" }, { .name = "groups" }, { .name = "head" },
        { .name = "hostname", .rule = ArgumentRule::None }, // With an argument it sets the name.
        { .name = "id" }, { .name = "jq" }, { .name = "ls" }, { .name = "md5sum" }, { .name = "nproc" },
        { .name = "paste" }, { .name = "printenv" }, { .name = "ps" }, { .name = "pwd" },
        { .name = "readlink" }, { .name = "realpath" },
        { .name = "rg", .rule = ArgumentRule::ListedOnly, .letters = "ABCFHINPSUacegilmnopqstuvwx0123456789", .words = RipgrepWords },
        { .name = "seq" }, { .name = "sha256sum" },
        { .name = "sort", .rule = ArgumentRule::ListedOnly, .letters = "MRVbcdfghiknrstuz0123456789,.", .words = SortWords },
        { .name = "stat" }, { .name = "tail" }, { .name = "test" }, { .name = "tr" },
        { .name = "tree", .rule = ArgumentRule::ListedOnly, .letters = "CDFILPadfghinprstu", .words = TreeWords },
        { .name = "true" }, { .name = "type" }, { .name = "uname" },
        // Its second operand is the file that it writes.
        { .name = "uniq", .rule = ArgumentRule::ListedOnly, .letters = "cdiuz", .maxOperands = 1 },
        { .name = "uptime" }, { .name = "wc" }, { .name = "which" }, { .name = "whoami" }, { .name = "yes" },
    });

    /// Commands for which the user can allow all further calls at once. None whose purpose is to run a text
    /// that it is given: such a text says anything, so it is asked about each time. Also not `tar`, `unzip` and
    /// `patch`, since which files they write is told by the file that they read.
    constexpr auto MutatingCommands = std::array {
        "make", "cmake", "ninja", "cargo", "npm", "yarn", "pnpm",
        "pip", "pip3", "poetry", "pipenv", "conda",
        "cp", "mv", "mkdir", "touch", "chmod", "chown", "chgrp",
        "zip", "gzip", "bzip2", "xz",
        "gcc", "g++", "clang", "clang++", "rustc", "go",
        "ln", "install",
        "ctest", "pytest", "jest", "mocha",
    };

    constexpr auto InteractiveCommands = std::array {
        "vim", "vi", "nvim", "emacs", "nano", "pico", "joe", "micro",
        "top", "htop", "btop", "atop", "glances",
        "man", "info",
        "less", "more",
        "ssh", "telnet", "ftp", "sftp",
        "mysql", "psql", "sqlite3", "redis-cli", "mongo", "mongosh",
        "python", "python3",
        "irb", "ghci", "lua", "R",
        "gdb", "lldb",
    };
    // clang-format on

    /// An option with which a command follows the links that it finds, so that it can leave the project.
    /// Commands whose rule is ArgumentRule::ListedOnly do not list theirs.
    struct FollowingOption
    {
        std::string_view command; ///< The command.
        char letter;              ///< The short option.
        std::string_view word;    ///< The long option.
    };

    constexpr auto FollowingOptions = std::to_array<FollowingOption>({
        { .command = "diff", .letter = 'r', .word = "--recursive" },
        { .command = "du", .letter = 'L', .word = "--dereference" },
        { .command = "egrep", .letter = 'R', .word = "--dereference-recursive" },
        { .command = "fgrep", .letter = 'R', .word = "--dereference-recursive" },
        { .command = "grep", .letter = 'R', .word = "--dereference-recursive" },
        { .command = "ls", .letter = 'L', .word = "--dereference" },
    });

    /// They open no file that they are given, so only what the shell itself looks up can tell something.
    constexpr auto TextCommands = std::to_array<std::string_view>({ "basename",
                                                                    "date",
                                                                    "dirname",
                                                                    "echo",
                                                                    "expr",
                                                                    "false",
                                                                    "seq",
                                                                    "tr",
                                                                    "true",
                                                                    "type",
                                                                    "which",
                                                                    "yes" });

    /// Checks if a full command segment contains destructive patterns.
    auto hasDestructivePattern(std::string_view segment) -> bool
    {
        // rm -rf / or rm -rf /*
        if (segment.find("rm") != std::string_view::npos)
        {
            if (segment.find("-rf /") != std::string_view::npos
                || segment.find("-rf /*") != std::string_view::npos
                || segment.find("--no-preserve-root") != std::string_view::npos)
                return true;
        }

        // mkfs
        if (segment.find("mkfs") != std::string_view::npos)
            return true;

        // dd writing to block devices
        if (segment.find("dd ") != std::string_view::npos || segment.starts_with("dd "))
        {
            if (segment.find("of=/dev/") != std::string_view::npos)
                return true;
        }

        // Fork bombs: :(){ :|:& };:
        if (segment.find(":(){ :|:& };:") != std::string_view::npos)
            return true;
        if (segment.find("./$0|./$0&") != std::string_view::npos)
            return true;

        // Shutdown/reboot
        auto const baseCmd = extractBaseCommand(segment);
        if (baseCmd == "shutdown" || baseCmd == "reboot" || baseCmd == "poweroff" || baseCmd == "halt"
            || baseCmd == "init")
            return true;

        // chmod -R 777 /
        if (segment.find("chmod") != std::string_view::npos)
        {
            if (segment.find("-R") != std::string_view::npos
                && segment.find("777 /") != std::string_view::npos)
                return true;
        }

        // Destructive git operations (for shell_execute running git directly)
        if (segment.find("git") != std::string_view::npos)
        {
            if (segment.find("push --force") != std::string_view::npos
                || segment.find("push -f") != std::string_view::npos
                || segment.find("reset --hard") != std::string_view::npos
                || segment.find("clean -f") != std::string_view::npos)
                return true;
        }

        return false;
    }

    /// Checks if a command is interactive based on the base command and arguments.
    auto checkInteractive(std::string_view segment) -> bool
    {
        auto const baseCmd = extractBaseCommand(segment);
        for (auto const& cmd: InteractiveCommands)
        {
            if (baseCmd == cmd)
            {
                // Special cases: some interactive commands become non-interactive with arguments.
                if (baseCmd == "less" && segment.find('|') != std::string_view::npos)
                    return false; // less as pipe target is OK.
                if (baseCmd == "python" || baseCmd == "python3")
                {
                    // python with a script argument or -c flag is non-interactive.
                    if (segment.find(" -c ") != std::string_view::npos
                        || segment.find(".py") != std::string_view::npos)
                        return false;
                }
                if (baseCmd == "ssh")
                {
                    // ssh with a command is non-interactive.
                    // Count non-flag arguments: "ssh host command" has >=2 args after ssh.
                    auto argCount = 0;
                    auto rest = segment;
                    // Skip past "ssh"
                    if (auto const space = rest.find(' '); space != std::string_view::npos)
                        rest = rest.substr(space + 1);
                    else
                        return true;
                    // Simple heuristic: if there are multiple non-flag words, assume command follows host.
                    while (!rest.empty())
                    {
                        while (!rest.empty() && rest.front() == ' ')
                            rest.remove_prefix(1);
                        if (rest.empty())
                            break;
                        if (rest.front() != '-')
                        {
                            ++argCount;
                        }
                        else
                        {
                            // Skip flag and its value.
                            if (auto const space = rest.find(' '); space != std::string_view::npos)
                                rest = rest.substr(space + 1);
                            else
                                break;
                            continue;
                        }
                        if (auto const space = rest.find(' '); space != std::string_view::npos)
                            rest = rest.substr(space + 1);
                        else
                            break;
                    }
                    return argCount < 2; // Only host = interactive; host + command = non-interactive.
                }
                return true;
            }
        }

        // git rebase -i / git add -i / git add -p
        if (auto const baseCmd2 = extractBaseCommand(segment); baseCmd2 == "git")
        {
            if (segment.find("rebase -i") != std::string_view::npos
                || segment.find("rebase --interactive") != std::string_view::npos
                || segment.find("add -i") != std::string_view::npos
                || segment.find("add --interactive") != std::string_view::npos
                || segment.find("add -p") != std::string_view::npos
                || segment.find("add --patch") != std::string_view::npos)
                return true;
        }

        return false;
    }

    /// The words of a segment.
    struct SegmentWords
    {
        std::vector<std::string> words; ///< Without their quotes.
        bool isNameQuoted = false;      ///< Whether the first word has quotes.
    };

    /// @return The read-only command of a name, or null.
    auto findCommand(std::string_view name) -> ReadOnlyCommand const*
    {
        for (auto const& command: ReadOnlyCommands)
            if (command.name == name)
                return &command;
        return nullptr;
    }

    /// @return The words of a segment whose quotes are closed.
    auto wordsOf(std::string_view segment) -> SegmentWords
    {
        auto result = SegmentWords {};
        auto quote = '\0';
        auto isInWord = false;
        for (auto const c: segment)
        {
            if (quote == '\0' && c == ' ')
            {
                isInWord = false;
                continue;
            }
            if (!isInWord)
                result.words.emplace_back();
            isInWord = true;
            if (quote == '\0' ? (c == '\'' || c == '"') : c == quote)
            {
                quote = quote == '\0' ? c : '\0';
                result.isNameQuoted = result.isNameQuoted || result.words.size() == 1;
            }
            else
            {
                result.words.back() += c;
            }
        }
        return result;
    }

    /// @return Whether an option is one that the rule of the command lists.
    auto isListedOption(ReadOnlyCommand const& command, std::string_view option) -> bool
    {
        if (std::ranges::contains(command.words, option.substr(0, option.find('='))))
            return true;
        return !option.starts_with("--") && std::ranges::all_of(option.substr(1), [&](char letter) {
            return command.letters.contains(letter);
        });
    }

    /// @return Whether the arguments follow the rule of the command.
    auto followsRule(ReadOnlyCommand const& command, std::span<std::string const> arguments) -> bool
    {
        switch (command.rule)
        {
            case ArgumentRule::Any: return true;
            case ArgumentRule::None: return arguments.empty();
            case ArgumentRule::ListedOnly: break;
        }
        auto operands = size_t { 0 };
        for (auto const& argument: arguments)
        {
            // The elements of a list are written words, so each can be any option.
            if (argument.starts_with("..."))
                return false;
            if (argument.size() > 1 && argument.starts_with('-'))
            {
                if (!isListedOption(command, argument))
                    return false;
                continue;
            }
            if (command.operandStart != 0 && !argument.starts_with(command.operandStart))
                return false;
            ++operands;
        }
        return operands <= command.maxOperands;
    }

    /// Finds what makes the text of a line mean more than its words say.
    /// @return Why it cannot be judged by its words; empty if it can.
    auto whatIsUnclear(std::string_view line) -> std::string_view
    {
        // `$`, backquotes, brackets and `>` run commands, compute values or write files, and a `#` hides the
        // rest. In quotes some of them mean nothing, but it costs only a question to treat them the same.
        constexpr auto Special = std::string_view { "$`\\<>(){}#!" };
        constexpr auto Operators = std::string_view { "|&;" };
        auto quote = '\0';
        for (auto const c: line)
        {
            if (auto const byte = static_cast<uint8_t>(c); byte < 0x20 || byte >= 0x7f)
                return "The command has control characters, several lines or characters that are not ASCII";
            if (Special.contains(c))
                return "The command computes a value, redirects or has a comment";
            if (quote == '\0' && (c == '\'' || c == '"'))
                quote = c;
            else if (c == quote)
                quote = '\0';
            else if (quote != '\0' && Operators.contains(c))
                return "The command has an operator in quotes";
        }
        return quote == '\0' ? std::string_view {} : "The command has an open quote";
    }

    /// @return The name of the command if it is one of the system: `ls`, but also `/usr/bin/ls`. Empty for
    ///         any other path, whose program can be anything.
    auto trustedName(std::string_view word) -> std::string_view
    {
        for (auto const folder: { std::string_view { "/usr/bin/" }, std::string_view { "/bin/" } })
            if (word.starts_with(folder))
                word.remove_prefix(folder.size());
        return word.contains('/') ? std::string_view {} : word;
    }

    /// @return Whether an argument is an option with which the command follows links.
    auto followsLinks(std::string_view name, std::string_view argument) -> bool
    {
        return argument.size() > 1 && argument.starts_with('-')
               && std::ranges::any_of(FollowingOptions, [&](FollowingOption const& option) {
                      if (option.command != name)
                          return false;
                      // The beginning of a long option is enough.
                      return argument.starts_with("--")
                                 ? argument.size() > 2 && option.word.starts_with(argument)
                                 : argument.contains(option.letter);
                  });
    }

    /// Finds the argument with which a command reaches files that need a question.
    /// @param name The command.
    /// @param risk Its risk apart from that.
    /// @param arguments Its arguments.
    /// @param project Where it runs.
    /// @return Why it needs one; empty if it does not.
    auto whyFilesNeedQuestion(std::string_view name,
                              ToolRisk risk,
                              std::span<std::string const> arguments,
                              std::optional<ProjectFolder> const& project) -> std::string
    {
        auto const isText = std::ranges::contains(TextCommands, name);
        for (auto const& argument: arguments)
        {
            if (followsLinks(name, argument))
                return std::format(
                    "With {}, {} follows links, which can lead out of the project", argument, name);
            if (isText && argument.find_first_of("*?[~") == std::string::npos && !argument.starts_with("..."))
                continue;
            auto const place = placeOfWord(project, argument);
            if (place == PathPlace::Outside)
                return std::format("{} can lead out of the project", argument);
            if (place == PathPlace::Protected && risk != ToolRisk::ReadOnly)
                return std::format("A program obeys {} by itself", argument);
        }
        return {};
    }

    /// Classifies a single command segment, see CommandSafetyAnalyzer::classify().
    auto classifySegment(std::string_view segment,
                         CommandPlace const& place,
                         std::span<std::string const> extraBlockedPatterns) -> CommandAnalysis
    {
        // Trim whitespace.
        while (!segment.empty() && (segment.front() == ' ' || segment.front() == '\t'))
            segment.remove_prefix(1);
        while (!segment.empty() && (segment.back() == ' ' || segment.back() == '\t'))
            segment.remove_suffix(1);

        if (segment.empty())
            return { .risk = ToolRisk::ReadOnly, .reason = "Empty command", .isInteractive = false };

        // Check extra blocked patterns first.
        for (auto const& pattern: extraBlockedPatterns)
        {
            if (segment.find(pattern) != std::string_view::npos)
                return { .risk = ToolRisk::Blocked,
                         .reason = "Matches blocked pattern: " + pattern,
                         .isInteractive = false };
        }

        // Check interactive.
        if (checkInteractive(segment))
            return { .risk = ToolRisk::Blocked,
                     .reason = "Interactive command requires terminal",
                     .isInteractive = true };

        // Check destructive.
        if (hasDestructivePattern(segment))
            return { .risk = ToolRisk::Destructive,
                     .reason = "Destructive command pattern detected",
                     .isInteractive = false };

        // Check the name and the arguments.
        auto const [words, isNameQuoted] = wordsOf(segment);
        auto const name = isNameQuoted || words.empty() ? std::string_view {} : trustedName(words.front());

        // With its path, it means that file, whatever is defined.
        if (!name.empty() && name.size() == words.front().size() && !isUsualCommand(place.meaningOf, name))
            return { .risk = ToolRisk::Unknown,
                     .reason = std::string(name) + " can be something else than the usual command here",
                     .isInteractive = false };

        auto const judged = [&](ToolRisk risk, std::string reason) {
            auto why = whyFilesNeedQuestion(name, risk, std::span { words }.subspan(1), place.project);
            return CommandAnalysis { .risk = why.empty() ? risk : ToolRisk::Unknown,
                                     .reason = why.empty() ? std::move(reason) : std::move(why),
                                     .isInteractive = false };
        };

        if (auto const* const command = findCommand(name))
        {
            if (followsRule(*command, std::span { words }.subspan(1)))
                return judged(ToolRisk::ReadOnly, std::string(name) + " is a read-only command");
            return { .risk = ToolRisk::Unknown,
                     .reason = std::string(name) + " can change something with these arguments",
                     .isInteractive = false };
        }

        if (std::ranges::contains(MutatingCommands, name))
            return judged(ToolRisk::Mutating, std::string(name) + " may modify files or state");

        // Whatever is not known has to be asked about each time.
        return { .risk = ToolRisk::Unknown, .reason = "The command is not known", .isInteractive = false };
    }

} // namespace

auto CommandSafetyAnalyzer::classify(std::string_view command,
                                     CommandPlace const& place,
                                     std::span<std::string const> extraBlockedPatterns) -> CommandAnalysis
{
    if (command.empty())
        return { .risk = ToolRisk::ReadOnly, .reason = "Empty command", .isInteractive = false };

    auto const segments = splitCommandSegments(command);
    if (segments.empty())
        return { .risk = ToolRisk::ReadOnly, .reason = "Empty command", .isInteractive = false };

    // Classify each segment and return the highest risk.
    auto worstResult = CommandAnalysis { .risk = ToolRisk::ReadOnly,
                                         .reason = "All segments are safe",
                                         .isInteractive = false };

    for (auto const& segment: segments)
    {
        auto const result = classifySegment(segment, place, extraBlockedPatterns);
        if (result.risk > worstResult.risk)
            worstResult = result;
        if (result.isInteractive)
            worstResult.isInteractive = true;
    }

    // The words of an unclear line can still show that it is destructive or blocked, but never that it is
    // harmless.
    if (auto const reason = whatIsUnclear(command); !reason.empty() && worstResult.risk < ToolRisk::Unknown)
        worstResult = { .risk = ToolRisk::Unknown,
                        .reason = std::string(reason),
                        .isInteractive = worstResult.isInteractive };

    return worstResult;
}

auto CommandSafetyAnalyzer::isInteractive(std::string_view command) -> bool
{
    auto const segments = splitCommandSegments(command);
    return std::ranges::any_of(segments, [](auto const& seg) { return checkInteractive(seg); });
}

} // namespace endo::agent
