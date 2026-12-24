// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <format>
#include <string>

#include <commands/InlineArgParser.hpp>

namespace endo::commands
{

bool ParsedInlineArgs::hasFlag(std::string_view flag) const
{
    return std::ranges::any_of(flags, [flag](auto const& p) { return p.first == flag; });
}

std::optional<std::string_view> ParsedInlineArgs::getFlagValue(std::string_view flag) const
{
    for (auto const& [f, v]: flags)
    {
        if (f == flag)
            return std::string_view(v);
    }
    return std::nullopt;
}

namespace
{

    /// Find the option definition matching a short flag character (e.g., 'r' matches "-r").
    InlineOptionDef const* findShortOption(char ch, std::span<InlineOptionDef const> options)
    {
        for (auto const& opt: options)
        {
            if (opt.shortFlag.size() == 2 && opt.shortFlag[1] == ch)
                return &opt;
        }
        return nullptr;
    }

    /// Find the option definition matching a long flag.
    InlineOptionDef const* findLongOption(std::string_view longFlag, std::span<InlineOptionDef const> options)
    {
        for (auto const& opt: options)
        {
            if (!opt.longFlag.empty() && opt.longFlag == longFlag)
                return &opt;
        }
        return nullptr;
    }

    /// Get the canonical flag name for an option (prefer short, fallback to long).
    std::string_view canonicalFlag(InlineOptionDef const& opt)
    {
        return opt.shortFlag.empty() ? opt.longFlag : opt.shortFlag;
    }

} // namespace

ParsedInlineArgs parseInlineArgs(std::span<CommandWord const> args, std::span<InlineOptionDef const> options)
{
    ParsedInlineArgs result;
    bool endOfOptions = false;

    for (size_t i = 1; i < args.size(); ++i)
    {
        auto const& word = args[i];
        auto const arg = std::string_view { word.text };

        // After --, everything is positional
        if (endOfOptions)
        {
            result.positionalArgs.push_back(word);
            continue;
        }

        // End-of-options marker
        if (word.isEndOfOptions())
        {
            endOfOptions = true;
            result.endOfOptionsAt = result.positionalArgs.size();
            continue;
        }

        // Help flags (always recognized)
        if (word.is("-h") || word.is("--help"))
        {
            result.helpRequested = true;
            return result;
        }

        // Long flags: --flag or --flag=value
        if (word.isOption() && arg.starts_with("--") && arg.size() > 2)
        {
            auto const eqPos = arg.find('=');
            auto const flagName = (eqPos != std::string_view::npos) ? arg.substr(0, eqPos) : arg;
            auto const* opt = findLongOption(flagName, options);
            if (opt)
            {
                if (opt->takesValue)
                {
                    if (eqPos != std::string_view::npos)
                    {
                        result.flags.emplace_back(canonicalFlag(*opt), std::string(arg.substr(eqPos + 1)));
                    }
                    else if (i + 1 < args.size())
                    {
                        result.flags.emplace_back(canonicalFlag(*opt), args[++i].text);
                    }
                    // else: missing value, treat as positional
                }
                else
                {
                    result.flags.emplace_back(canonicalFlag(*opt), std::string {});
                }
                continue;
            }
            // Unknown long flag — treat as positional
            result.positionalArgs.push_back(word);
            continue;
        }

        // Short flags: -x or combined -rfv
        if (isShortOptions(word))
        {
            // Two-pass: validate all chars first, then add flags
            // This prevents partial recording when e.g. -rx has valid -r but invalid -x
            struct PendingFlag
            {
                InlineOptionDef const* opt;
                size_t charIndex;
            };

            std::vector<PendingFlag> pending;
            bool allValid = true;
            bool hasValueFlag = false;

            for (size_t j = 1; j < arg.size() && !hasValueFlag; ++j)
            {
                auto const* opt = findShortOption(arg[j], options);
                if (!opt)
                {
                    allValid = false;
                    break;
                }
                pending.push_back({ .opt = opt, .charIndex = j });
                if (opt->takesValue)
                {
                    hasValueFlag = true;
                }
            }

            if (allValid && !pending.empty())
            {
                for (auto const& [opt, idx]: pending)
                {
                    if (opt->takesValue)
                    {
                        if (idx + 1 < arg.size())
                            result.flags.emplace_back(canonicalFlag(*opt), std::string(arg.substr(idx + 1)));
                        else if (i + 1 < args.size())
                            result.flags.emplace_back(canonicalFlag(*opt), args[++i].text);
                    }
                    else
                    {
                        result.flags.emplace_back(canonicalFlag(*opt), std::string {});
                    }
                }
                continue;
            }

            // Unknown short flag — treat whole arg as positional
            result.positionalArgs.push_back(word);
            continue;
        }

        // Plain positional argument
        result.positionalArgs.push_back(word);
    }

    return result;
}

namespace
{
    /// An option that a command knows.
    struct KnownOption
    {
        InlineOptionDef const* valueOf = nullptr; ///< The option whose value is the next word; null if none.
    };

    /// @param word A word that begins with a dash and is longer than that.
    /// @param valueInWord Whether the command knows values in the same word.
    /// @return The option, or std::nullopt if the command does not know it.
    std::optional<KnownOption> readOption(std::string_view word,
                                          std::span<InlineOptionDef const> options,
                                          SystemProgram::ValueInWord valueInWord)
    {
        auto const knowsValues = valueInWord == SystemProgram::ValueInWord::Known;
        auto const* option = static_cast<InlineOptionDef const*>(nullptr);
        if (word[1] != '-')
        {
            for (auto const letter: word.substr(1))
            {
                if (option != nullptr && option->takesValue)
                    return knowsValues ? std::optional { KnownOption {} } : std::nullopt;
                option = findShortOption(letter, options);
                if (option == nullptr)
                    return std::nullopt;
            }
        }
        else
        {
            auto const equals = std::min(word.find('='), word.size());
            option = findLongOption(word.substr(0, equals), options);
            if (option != nullptr && equals < word.size())
                return option->takesValue && knowsValues ? std::optional { KnownOption {} } : std::nullopt;
        }
        if (option == nullptr)
            return std::nullopt;
        return KnownOption { .valueOf = option->takesValue ? option : nullptr };
    }
} // namespace

std::optional<std::string_view> findUnknownWord(CommandDescription const& command,
                                                std::span<CommandWord const> words)
{
    auto const& program = command.systemProgram.value();
    auto const operands = program.operands;
    auto const shortHelp = program.shortHelp;
    auto const valueInWord = program.valueInWord;
    while (!words.empty())
    {
        auto const& word = takeNext(words);
        if (word.isEndOfOptions())
            return operands == SystemProgram::Operands::None && !words.empty()
                       ? std::optional { std::string_view { words.front().text } }
                       : std::nullopt;
        if (word.is("--help") || (word.is("-h") && shortHelp == SystemProgram::ShortHelp::Known))
            continue;
        if (!word.isOption())
        {
            if (operands == SystemProgram::Operands::None)
                return std::string_view { word.text };
            if (operands == SystemProgram::Operands::BehindFirst)
                return std::nullopt;
            continue;
        }
        auto const option = readOption(word.text, command.options, valueInWord);
        if (!option)
            return std::string_view { word.text };
        if (option->valueOf == nullptr || words.empty())
            continue;
        if (auto const value = std::string_view { takeNext(words).text };
            option->valueOf->knowsValue != nullptr && !option->valueOf->knowsValue(value))
            return value;
    }
    return std::nullopt;
}

std::optional<int> parseNumber(std::string_view text) noexcept
{
    auto value = 0;
    auto const [stoppedAt, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc {} || stoppedAt != text.data() + text.size())
        return std::nullopt;
    return value;
}

std::optional<std::size_t> parseLineCount(std::string_view text) noexcept
{
    auto const number = parseNumber(text);
    return number && !text.starts_with('-') ? std::optional { static_cast<std::size_t>(*number) }
                                            : std::nullopt;
}

std::optional<int> parseSortKey(std::string_view text) noexcept
{
    auto const comma = std::min(text.find(','), text.size());
    auto const first = parseNumber(text.substr(0, comma));
    auto const isOneField = comma == text.size() || parseNumber(text.substr(comma + 1)) == first;
    return first && isOneField && *first > 0 ? first : std::nullopt;
}

std::optional<std::time_t> parseEpoch(std::string_view text) noexcept
{
    if (!text.starts_with('@'))
        return std::nullopt;
    text.remove_prefix(1);
    auto seconds = 0LL;
    auto const [stoppedAt, error] = std::from_chars(text.data(), text.data() + text.size(), seconds);
    if (error != std::errc {} || stoppedAt != text.data() + text.size())
        return std::nullopt;
    return static_cast<std::time_t>(seconds);
}

CommandWord const& takeNext(std::span<CommandWord const>& rest)
{
    auto const& next = rest.front();
    rest = rest.subspan(1);
    return next;
}

bool isShortOptions(CommandWord const& argument) noexcept
{
    return argument.isOption() && argument.text[1] != '-';
}

namespace
{
    /// Whether @p program would read @p word, which comes from a value, as anything but a text.
    bool isReadAsSyntax(SystemProgram const& program, CommandWord const& word)
    {
        if (word.origin == WordOrigin::Written || word.text.empty())
            return false;
        return program.plainWords == SystemProgram::PlainWords::Options
               || program.dataBeginnings.contains(word.text.front())
               || (word.text.size() == 1 && program.dataSigns.contains(word.text.front()));
    }
} // namespace

std::optional<WordNotPassedOn> findWordNotPassedOn(CommandDescription const& command,
                                                   std::span<CommandWord const> words)
{
    auto const program = command.systemProgram.value_or(SystemProgram {});
    auto isValue = false; // Whether an option in front takes the next word.
    for (auto const& word: words)
    {
        if (isReadAsSyntax(program, word))
            return WordNotPassedOn { .word = &word, .would = {} };
        if (!program.operandsWould.empty() && !isValue && word.origin != WordOrigin::Written)
            return WordNotPassedOn { .word = &word, .would = program.operandsWould };
        auto const option = !isValue && word.isOption()
                                ? readOption(word.text, command.options, program.valueInWord)
                                : std::nullopt;
        isValue = option && option->valueOf != nullptr;
    }
    return std::nullopt;
}

bool wantsSystemProgram(CommandDescription const& command, std::span<CommandWord const> words)
{
    if (!command.systemProgram)
        return false;
    // Such a word is no option to the command, so it asks about its words with a plain one in its place.
    auto asked = std::vector<CommandWord> { words.begin(), words.end() };
    for (auto& word: asked)
        if (isReadAsSyntax(*command.systemProgram, word))
            word.text = "x";
    if (command.systemProgram->refuses != nullptr)
        return command.systemProgram->refuses(asked);
    return findUnknownWord(command, asked).has_value();
}

std::string unknownWordMessage(std::string_view command, std::string_view word)
{
    return std::format("{0}: unknown {1} '{2}'; to run the {0} of the system, write \"{0}\" in quotes",
                       command,
                       word.starts_with('-') ? "option" : "argument",
                       word);
}

std::optional<std::vector<CommandWord>> operandsUnlessHelp(std::span<CommandWord const> arguments)
{
    auto operands = std::vector<CommandWord> {};
    auto rest = arguments.subspan(1);
    while (!rest.empty())
    {
        auto const& argument = takeNext(rest);
        if (argument.isEndOfOptions())
        {
            operands.insert(operands.end(), rest.begin(), rest.end());
            break;
        }
        if (argument.is("--help") || argument.is("-h"))
            return std::nullopt;
        operands.push_back(argument);
    }
    return operands;
}

// ---------------------------------------------------------------------------
// Help text generation
// ---------------------------------------------------------------------------

std::string generateInlineHelp(CommandDescription const& description)
{
    std::string md;
    md.reserve(512);

    // Title
    md += "# ";
    md += description.name;
    md += "\n\n";

    // Description
    md += description.briefDescription;
    md += "\n\n";

    // Usage
    md += "## Usage\n\n`";
    md += description.usageLine;
    md += "`\n";

    // Options table (if any options beyond implicit -h/--help)
    if (!description.options.empty())
    {
        md += "\n## Options\n\n";
        md += "| Option | Description |\n";
        md += "|--------|-------------|\n";

        for (auto const& opt: description.options)
        {
            md += "| ";
            if (!opt.shortFlag.empty() && !opt.longFlag.empty())
            {
                md += '`';
                md += opt.shortFlag;
                if (opt.takesValue)
                    md += " VALUE";
                md += "`, `";
                md += opt.longFlag;
                if (opt.takesValue)
                    md += "=VALUE";
                md += '`';
            }
            else if (!opt.shortFlag.empty())
            {
                md += '`';
                md += opt.shortFlag;
                if (opt.takesValue)
                    md += " VALUE";
                md += '`';
            }
            else
            {
                md += '`';
                md += opt.longFlag;
                if (opt.takesValue)
                    md += "=VALUE";
                md += '`';
            }
            md += " | ";
            md += opt.description;
            md += " |\n";
        }

        // Always add -h/--help
        md += "| `-h`, `--help` | Display this help |\n";
    }

    return md;
}

} // namespace endo::commands
