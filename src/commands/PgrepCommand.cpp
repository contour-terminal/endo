// SPDX-License-Identifier: Apache-2.0

#include <format>
#include <string_view>

#include <commands/PgrepCommand.hpp>
#include <commands/ProcessMatch.hpp>

namespace endo::pgrep_cmd
{

namespace
{

    /// Consumes the value for an option that requires one, returning the consumed string
    /// or an error describing the missing operand.
    std::expected<std::string, std::string> takeValue(std::span<commands::CommandWord const> args,
                                                      size_t& i,
                                                      std::string_view flag)
    {
        if (i + 1 >= args.size())
            return std::unexpected(std::format("pgrep: option requires an argument -- '{}'", flag));
        ++i;
        return args[i].text;
    }

} // namespace

std::expected<PgrepOptions, std::string> parsePgrepArgs(std::span<commands::CommandWord const> args)
{
    auto opts = PgrepOptions {};

    for (size_t i = 0; i < args.size(); ++i)
    {
        auto const& word = args[i];
        auto const& arg = word.text;

        if (word.is("-h") || word.is("--help"))
        {
            opts.showHelp = true;
            return opts;
        }

        if (word.isEndOfOptions())
        {
            if (i + 1 < args.size())
                opts.pattern = args[i + 1].text;
            if (i + 2 < args.size())
                return std::unexpected(std::string("pgrep: too many arguments"));
            if (opts.pattern.empty())
                return std::unexpected(std::string("pgrep: missing pattern"));
            return opts;
        }

        if (word.is("-f"))
        {
            opts.fullMatch = true;
            continue;
        }
        if (word.is("-x"))
        {
            opts.exactMatch = true;
            continue;
        }
        if (word.is("-i"))
        {
            opts.caseInsensitive = true;
            continue;
        }
        if (word.is("-v"))
        {
            opts.invert = true;
            continue;
        }
        if (word.is("-c"))
        {
            opts.countOnly = true;
            continue;
        }
        if (word.is("-l"))
        {
            opts.listName = true;
            continue;
        }
        if (word.is("-n"))
        {
            opts.newestOnly = true;
            continue;
        }
        if (word.is("-o"))
        {
            opts.oldestOnly = true;
            continue;
        }

        if (word.is("-u"))
        {
            auto val = takeValue(args, i, "u");
            if (!val.has_value())
                return std::unexpected(val.error());
            opts.userFilter = process_match::splitCommaList(*val);
            if (opts.userFilter.empty())
                return std::unexpected(std::string("pgrep: -u requires at least one user"));
            continue;
        }

        if (word.is("-d"))
        {
            auto val = takeValue(args, i, "d");
            if (!val.has_value())
                return std::unexpected(val.error());
            opts.delimiter = *val;
            continue;
        }

        if (word.isOption())
            return std::unexpected(std::format("pgrep: invalid option '{}'", arg));

        // First non-option positional is the pattern; any further positionals are an error.
        if (opts.pattern.empty())
        {
            opts.pattern = arg;
            continue;
        }
        return std::unexpected(std::string("pgrep: too many arguments"));
    }

    if (opts.newestOnly && opts.oldestOnly)
        return std::unexpected(std::string("pgrep: -n and -o are mutually exclusive"));

    if (opts.pattern.empty())
        return std::unexpected(std::string("pgrep: missing pattern"));

    return opts;
}

} // namespace endo::pgrep_cmd
