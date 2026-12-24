// SPDX-License-Identifier: Apache-2.0

#include <charconv>
#include <format>
#include <utility>

#include <commands/TimeoutCommand.hpp>
#include <platform/Signals.hpp>

namespace endo::timeout
{

namespace
{
    /// Tries to consume an option value from an --option=value or next arg.
    std::expected<std::string, std::string> consumeOptionValue(std::string_view name,
                                                               std::string_view equalsValue,
                                                               std::span<commands::CommandWord const> args,
                                                               size_t& i)
    {
        if (!equalsValue.empty())
            return std::string(equalsValue);
        if (i + 1 < args.size())
            return args[++i].text;
        return std::unexpected(std::format("{} requires a value", name));
    }

} // namespace

std::expected<double, std::string> parseDuration(std::string_view str)
{
    if (str.empty())
        return std::unexpected(std::string("empty duration"));

    // Find where the numeric part ends
    auto numEnd = str.size();
    double multiplier = 1.0;

    if (!str.empty() && std::isalpha(static_cast<unsigned char>(str.back())))
    {
        auto const suffix = str.back();
        numEnd = str.size() - 1;
        switch (suffix)
        {
            case 's': multiplier = 1.0; break;
            case 'm': multiplier = 60.0; break;
            case 'h': multiplier = 3600.0; break;
            case 'd': multiplier = 86400.0; break;
            default: return std::unexpected(std::format("invalid duration suffix '{}'", suffix));
        }
    }

    auto const numPart = str.substr(0, numEnd);
    if (numPart.empty())
        return std::unexpected(std::string("missing numeric value in duration"));

    double value = 0.0;
    auto const [ptr, ec] = std::from_chars(numPart.data(), numPart.data() + numPart.size(), value);
    if (ec != std::errc {} || ptr != numPart.data() + numPart.size())
        return std::unexpected(std::format("invalid duration: '{}'", str));

    if (value < 0.0)
        return std::unexpected(std::format("negative duration: '{}'", str));

    return value * multiplier;
}

std::expected<int, std::string> parseSignalSpec(std::string_view str)
{
    if (str.empty())
        return std::unexpected(std::string("empty signal specification"));

    // Try numeric first
    int sigNum = 0;
    auto const [ptr, ec] = std::from_chars(str.data(), str.data() + str.size(), sigNum);
    if (ec == std::errc {} && ptr == str.data() + str.size())
    {
        if (sigNum < 1 || sigNum > 64)
            return std::unexpected(std::format("signal number out of range: {}", sigNum));
        return sigNum;
    }

    if (auto const number = platform::signalNumber(str))
        return *number;

    return std::unexpected(std::format("unknown signal: '{}'", str));
}

std::expected<TimeoutOptions, std::string> parseTimeoutArgs(std::span<commands::CommandWord const> args)
{
    auto opts = TimeoutOptions {};
    auto durationSeen = false;
    auto optionsDone = false;

    for (auto i = size_t { 0 }; i < args.size(); ++i)
    {
        auto const& word = args[i];
        auto const& arg = word.text;

        // After --, everything is part of the command; also a -- behind its name
        if (optionsDone || !opts.command.empty() || (!word.isOption() && !word.is("-") && !durationSeen))
        {
            if (!durationSeen)
            {
                auto const dur = parseDuration(arg);
                if (!dur.has_value())
                    return std::unexpected(dur.error());
                opts.durationSeconds = dur.value();
                durationSeen = true;
                continue;
            }
            opts.command.push_back(word);
            continue;
        }

        if (word.isEndOfOptions())
        {
            optionsDone = true;
            continue;
        }

        // Once duration is seen, remaining args go to command
        if (durationSeen)
        {
            opts.command.push_back(word);
            continue;
        }

        // Parse options (only before DURATION)
        auto equalsValue = std::string_view {};
        auto optName = std::string_view(arg);
        if (auto const eq = arg.find('='); eq != std::string::npos && arg.starts_with("--"))
        {
            optName = std::string_view(arg).substr(0, eq);
            equalsValue = std::string_view(arg).substr(eq + 1);
        }

        if (optName == "--signal" || optName == "-s")
        {
            auto val = consumeOptionValue(optName, equalsValue, args, i);
            if (!val.has_value())
                return std::unexpected(val.error());
            auto sig = parseSignalSpec(val.value());
            if (!sig.has_value())
                return std::unexpected(sig.error());
            opts.signal = sig.value();
        }
        else if (optName == "--kill-after" || optName == "-k")
        {
            auto val = consumeOptionValue(optName, equalsValue, args, i);
            if (!val.has_value())
                return std::unexpected(val.error());
            auto dur = parseDuration(val.value());
            if (!dur.has_value())
                return std::unexpected(dur.error());
            opts.killAfterSeconds = dur.value();
        }
        else if (word.is("--preserve-status"))
        {
            opts.preserveStatus = true;
        }
        else if (word.is("--foreground"))
        {
            opts.foreground = true;
        }
        else if (word.is("-v") || word.is("--verbose"))
        {
            opts.verbose = true;
        }
        else if (word.is("-h") || word.is("--help"))
        {
            opts.showHelp = true;
            return opts;
        }
        else
        {
            // Unknown option — treat as start of DURATION
            auto const dur = parseDuration(arg);
            if (!dur.has_value())
                return std::unexpected(std::format("unrecognized option: '{}'", arg));
            opts.durationSeconds = dur.value();
            durationSeen = true;
        }
    }

    if (opts.showHelp)
        return opts;

    if (!durationSeen)
        return std::unexpected(std::string("missing duration"));

    if (opts.command.empty())
        return std::unexpected(std::string("missing command"));

    return opts;
}

std::vector<commands::CommandWord> programOf(std::span<commands::CommandWord const> args)
{
    auto options = parseTimeoutArgs(args);
    return options ? std::move(options->command) : std::vector<commands::CommandWord> {};
}

} // namespace endo::timeout
