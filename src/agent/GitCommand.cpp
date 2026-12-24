// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <agent/GitCommand.hpp>

namespace endo::agent
{

namespace
{
    /// What the arguments of a subcommand may be.
    enum class GitArguments : uint8_t
    {
        AnyButOutput, ///< Any, but none that writes a file or runs another program.
        ListedOnly,   ///< Only the listed ones.
        PatternsToo,  ///< The listed ones, and with one of them also names and patterns.
    };

    /// A way to call git that changes nothing.
    struct ReadOnlyCall
    {
        std::string_view subcommand;              ///< The subcommand.
        GitArguments rule {};                     ///< What the arguments may be.
        std::span<std::string_view const> listed; ///< The listed arguments.
        std::string_view first;                   ///< If not empty: what the first argument has to be.
    };

    constexpr auto BranchOptions = std::to_array<std::string_view>(
        { "-a", "-r", "-v", "-vv", "--all", "--remotes", "--show-current", "--verbose" });
    constexpr auto BranchListOptions = std::to_array<std::string_view>(
        { "--list", "-a", "-r", "-v", "-vv", "--all", "--remotes", "--verbose" });
    constexpr auto TagListOptions = std::to_array<std::string_view>({ "--list", "-l", "-n" });
    constexpr auto RemoteOptions = std::to_array<std::string_view>({ "-v", "--verbose" });
    constexpr auto RemoteUrlOptions = std::to_array<std::string_view>({ "get-url", "--all", "--push" });
    constexpr auto StashListOptions = std::to_array<std::string_view>({ "list", "--oneline" });
    constexpr auto StashShowOptions = std::to_array<std::string_view>({ "show", "-p", "--patch", "--stat" });

    /// A call has to fit one of the rows. `git branch x`, `git tag x`, `git remote add` and `git stash` alone
    /// change the repository, so they fit none.
    constexpr auto ReadOnlyCalls = std::to_array<ReadOnlyCall>({
        { .subcommand = "blame" },
        { .subcommand = "branch", .rule = GitArguments::ListedOnly, .listed = BranchOptions },
        { .subcommand = "branch",
          .rule = GitArguments::PatternsToo,
          .listed = BranchListOptions,
          .first = "--list" },
        { .subcommand = "diff" },
        { .subcommand = "log" },
        { .subcommand = "remote", .rule = GitArguments::ListedOnly, .listed = RemoteOptions },
        { .subcommand = "remote",
          .rule = GitArguments::PatternsToo,
          .listed = RemoteUrlOptions,
          .first = "get-url" },
        { .subcommand = "rev-parse" },
        { .subcommand = "show" },
        { .subcommand = "stash",
          .rule = GitArguments::ListedOnly,
          .listed = StashListOptions,
          .first = "list" },
        { .subcommand = "stash",
          .rule = GitArguments::PatternsToo,
          .listed = StashShowOptions,
          .first = "show" },
        { .subcommand = "status" },
        { .subcommand = "tag", .rule = GitArguments::ListedOnly, .listed = TagListOptions },
        { .subcommand = "tag",
          .rule = GitArguments::PatternsToo,
          .listed = TagListOptions,
          .first = "--list" },
        { .subcommand = "tag", .rule = GitArguments::PatternsToo, .listed = TagListOptions, .first = "-l" },
    });

    /// They only add to the repository, so the user can allow all of them at once.
    constexpr auto AddingSubcommands = std::to_array<std::string_view>({ "add", "commit", "mv" });

    /// A call that is never allowed.
    struct BlockedCall
    {
        std::string_view subcommand; ///< The subcommand.
        std::string_view argument;   ///< With this argument.
    };

    constexpr auto BlockedCalls = std::to_array<BlockedCall>({
        { .subcommand = "push", .argument = "--force" },
        { .subcommand = "push", .argument = "-f" },
        { .subcommand = "reset", .argument = "--hard" },
        { .subcommand = "clean", .argument = "-f" },
        { .subcommand = "clean", .argument = "--force" },
        { .subcommand = "branch", .argument = "-D" },
    });

    /// @return Whether an argument can be `--output`, `--ext-diff` or `--textconv`, which write a file or run
    ///         a program. Git also takes the beginning of an option for the whole one.
    auto canWriteOrRun(std::string_view argument) -> bool
    {
        auto const option = argument.substr(0, argument.find('='));
        if (option == "--o")
            return true;
        return std::ranges::any_of(std::to_array<std::string_view>({ "--ou", "--ext", "--textc" }),
                                   [&](std::string_view start) { return option.starts_with(start); });
    }

    /// @return Whether a call fits a row.
    auto fits(GitCall const& call, ReadOnlyCall const& row) -> bool
    {
        if (call.subcommand != row.subcommand)
            return false;
        if (!row.first.empty() && (call.args.empty() || call.args.front() != row.first))
            return false;
        return std::ranges::all_of(call.args, [&](std::string const& argument) {
            switch (row.rule)
            {
                case GitArguments::AnyButOutput: return !canWriteOrRun(argument);
                case GitArguments::ListedOnly: return std::ranges::contains(row.listed, argument);
                case GitArguments::PatternsToo:
                    return !argument.starts_with('-') || std::ranges::contains(row.listed, argument);
            }
            return false;
        });
    }

    /// @return Whether a text means itself without quotes.
    auto isPlainWord(std::string_view text) -> bool
    {
        constexpr auto Plain = std::string_view { "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
                                                  "0123456789-_./:=@,+" };
        return !text.empty() && std::ranges::all_of(text, [&](char c) { return Plain.contains(c); })
               && !text.starts_with("...") && !text.contains("//");
    }

    /// @return The risk of a call by its subcommand and options alone.
    auto riskOfOptions(GitCall const& call) -> ToolRisk
    {
        if (std::ranges::any_of(BlockedCalls, [&](BlockedCall const& blocked) {
                return call.subcommand == blocked.subcommand
                       && std::ranges::contains(call.args, blocked.argument);
            }))
            return ToolRisk::Blocked;
        if (std::ranges::any_of(ReadOnlyCalls, [&](ReadOnlyCall const& row) { return fits(call, row); }))
            return ToolRisk::ReadOnly;
        // It changes what others see.
        if (call.subcommand == "push")
            return ToolRisk::Destructive;
        if (std::ranges::contains(AddingSubcommands, call.subcommand))
            return ToolRisk::Mutating;
        return ToolRisk::Unknown;
    }
} // namespace

auto gitCall(nlohmann::json const& arguments) -> GitCall
{
    auto call = GitCall { .subcommand = arguments.value("subcommand", std::string {}), .args = {} };
    if (auto const args = arguments.find("args"); args != arguments.end() && args->is_array())
        for (auto const& arg: *args)
            if (arg.is_string())
                call.args.push_back(arg.get<std::string>());
    return call;
}

auto classifyGitCall(GitCall const& call, std::optional<ProjectFolder> const& project) -> ToolRisk
{
    auto const risk = riskOfOptions(call);
    if (risk > ToolRisk::Mutating)
        return risk;
    auto const needed = risk == ToolRisk::ReadOnly ? PathPlace::Protected : PathPlace::Inside;
    return std::ranges::all_of(call.args,
                               [&](std::string const& arg) { return placeOfWord(project, arg) >= needed; })
               ? risk
               : ToolRisk::Unknown;
}

auto gitCommandLine(GitCall const& call) -> std::string
{
    auto line = std::format("git {}", quotedWord(call.subcommand));
    for (auto const& argument: call.args)
        line += std::format(" {}", quotedWord(argument));
    return line;
}

auto quotedWord(std::string_view text) -> std::string
{
    if (isPlainWord(text))
        return std::string(text);
    auto result = std::string { '"' };
    for (auto const c: text)
    {
        if (std::string_view { "\"\\$`" }.contains(c))
            result += '\\';
        result += c;
    }
    return result + '"';
}

} // namespace endo::agent
