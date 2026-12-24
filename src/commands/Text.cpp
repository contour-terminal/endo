// SPDX-License-Identifier: Apache-2.0
#include <core/platform/FileSystem.hpp>
#include <core/platform/PathUtils.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ostream>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <fcntl.h>

#include <commands/Commands.hpp>
#include <commands/InlineArgParser.hpp>
#include <commands/InputFile.hpp>
#include <commands/Opening.hpp>
#include <commands/Rendering.hpp>
#include <platform/Process.hpp>
#include <platform/Streams.hpp>

namespace endo::commands
{

namespace
{
    // -----------------------------------------------------------------------
    // Lines
    // -----------------------------------------------------------------------

    /// Whether a function that looks at one line after another wants more of them.
    enum class Visit : std::uint8_t
    {
        Stop,
        Continue,
    };

    /// @return Continue if writing went well, Stop if the output is gone.
    [[nodiscard]] Visit visitAfter(bool written)
    {
        return written ? Visit::Continue : Visit::Stop;
    }

    [[nodiscard]] std::string_view withoutCarriageReturn(std::string_view line)
    {
        return line.ends_with('\r') ? line.substr(0, line.size() - 1) : line;
    }

    /// Writes one line and a line break.
    [[nodiscard]] bool writeLine(Context& context, std::string_view line)
    {
        auto text = std::string {};
        text.reserve(line.size() + 1);
        text += line;
        text += '\n';
        return context.write(text);
    }

    /// Writes many lines that are all known already.
    /// @return The exit code of the command.
    [[nodiscard]] int writeLines(Context& context, std::ranges::input_range auto const& lines)
    {
        constexpr auto BlockSize = std::size_t { 16 } * 1024;
        auto block = std::string {};
        for (auto const& line: lines)
        {
            block += line;
            block += '\n';
            if (block.size() < BlockSize)
                continue;
            if (context.stop())
                return StoppedExitCode;
            if (!context.write(block))
                return 0;
            block.clear();
        }
        std::ignore = context.write(block);
        return 0;
    }

    /// Calls @p visit with each line of @p reader, without its line break, until the input ends or it wants
    /// no more.
    /// @return What @p visit returned last, or why reading failed.
    [[nodiscard]] std::expected<Visit, ReadError> visitLines(
        LineReader& reader, std::invocable<std::string_view> auto const& visit)
    {
        while (true)
        {
            auto const line = reader.line();
            if (!line)
                return std::unexpected(line.error());
            if (!*line)
                return Visit::Continue;
            if (visit(withoutCarriageReturn((*line)->text)) == Visit::Stop)
                return Visit::Stop;
        }
    }

    /// Calls @p visit with each line of the files a command names, one file after another; `-` is the
    /// standard input, and so is no file at all. If any name is wrong, nothing is read.
    /// @param command The name of the command, for messages.
    /// @return The exit code: 1 if a file could not be read, which is reported.
    [[nodiscard]] int visitLinesOfFiles(Context& context,
                                        std::string_view command,
                                        std::vector<CommandWord> files,
                                        std::invocable<std::string_view> auto const& visit)
    {
        if (files.empty())
            files.push_back(CommandWord { .text = "-" });

        auto const report = [&](std::string_view file, std::string_view reason) {
            context.error(std::format("{}: {}: {}", command, file, reason));
        };
        // Check all first, so that errors come before any output. They cannot stay open meanwhile, since so
        // many may be named.
        auto exitCode = 0;
        for (auto const& word: files)
        {
            auto const& file = word.text;
            if (word.isStandardInput())
                continue;
            if (auto const reason = InputFile::whyUnreadable(context, file))
            {
                report(file, *reason);
                exitCode = 1;
            }
        }
        if (exitCode != 0)
            return exitCode;

        for (auto const& word: files)
        {
            auto const& file = word.text;
            auto opened = std::unique_ptr<InputFile> {};
            if (!word.isStandardInput())
            {
                auto result = InputFile::open(context, file);
                if (!result)
                {
                    report(file, result.error());
                    exitCode = 1;
                    continue;
                }
                opened = std::move(*result);
            }
            auto const visited = visitLines(opened ? opened->lines() : context.lines(), visit);
            if (!visited)
                return exitCodeOf(visited.error());
            if (*visited == Visit::Stop)
                break;
        }
        return exitCode;
    }

    // -----------------------------------------------------------------------
    // Help
    // -----------------------------------------------------------------------

    constexpr auto BasenameHelp = std::string_view { "# basename\n"
                                                     "\n"
                                                     "Strip directory and optional suffix from path.\n"
                                                     "\n"
                                                     "## Usage\n"
                                                     "\n"
                                                     "`basename PATH [SUFFIX]`\n"
                                                     "\n"
                                                     "## Options\n"
                                                     "\n"
                                                     "| Option | Description |\n"
                                                     "|--------|-------------|\n"
                                                     "| `--help` | Display this help |\n" };

    constexpr auto CutHelp =
        std::string_view { "# cut\n"
                           "\n"
                           "Extract fields or characters from lines.\n"
                           "\n"
                           "## Usage\n"
                           "\n"
                           "`cut [OPTIONS] [FILE...]`\n"
                           "\n"
                           "## Options\n"
                           "\n"
                           "| Option | Description |\n"
                           "|--------|-------------|\n"
                           "| `-d DELIM` | Use DELIM as field delimiter (default: tab) |\n"
                           "| `-f FIELDS` | Select fields (e.g. `1`, `1,3`, `1-3`) |\n"
                           "| `-c CHARS` | Select characters (e.g. `1-5`, `3`) |\n"
                           "| `--help` | Display this help |\n" };

    constexpr auto DirnameHelp = std::string_view { "# dirname\n"
                                                    "\n"
                                                    "Strip last component from path.\n"
                                                    "\n"
                                                    "## Usage\n"
                                                    "\n"
                                                    "`dirname PATH`\n"
                                                    "\n"
                                                    "## Options\n"
                                                    "\n"
                                                    "| Option | Description |\n"
                                                    "|--------|-------------|\n"
                                                    "| `--help` | Display this help |\n" };

    constexpr auto EchoHelp = std::string_view { "# echo\n"
                                                 "\n"
                                                 "Write arguments to standard output.\n"
                                                 "\n"
                                                 "## Usage\n"
                                                 "\n"
                                                 "`echo [OPTION]... [STRING]...`\n"
                                                 "\n"
                                                 "## Options\n"
                                                 "\n"
                                                 "| Option | Description |\n"
                                                 "|--------|-------------|\n"
                                                 "| `-n` | Do not output the trailing newline |\n"
                                                 "| `-e` | Enable interpretation of backslash escapes |\n"
                                                 "| `--help` | Display this help |\n"
                                                 "\n"
                                                 "## Escape Sequences (with `-e`)\n"
                                                 "\n"
                                                 "| Sequence | Meaning |\n"
                                                 "|----------|----------|\n"
                                                 "| `\\\\` | Backslash |\n"
                                                 "| `\\a` | Alert (bell) |\n"
                                                 "| `\\b` | Backspace |\n"
                                                 "| `\\e` | Escape character |\n"
                                                 "| `\\f` | Form feed |\n"
                                                 "| `\\n` | Newline |\n"
                                                 "| `\\r` | Carriage return |\n"
                                                 "| `\\t` | Horizontal tab |\n"
                                                 "| `\\0NNN` | Octal value NNN (1 to 3 digits) |\n"
                                                 "| `\\xHH` | Hexadecimal value HH (1 to 2 digits) |\n" };

    constexpr auto HeadHelp = std::string_view { "# head\n"
                                                 "\n"
                                                 "Output the first lines of files.\n"
                                                 "\n"
                                                 "## Usage\n"
                                                 "\n"
                                                 "`head [OPTIONS] [FILE...]`\n"
                                                 "\n"
                                                 "## Options\n"
                                                 "\n"
                                                 "| Option | Description |\n"
                                                 "|--------|-------------|\n"
                                                 "| `-n NUM` | Output the first NUM lines (default: 10) |\n"
                                                 "| `-h`, `--help` | Display this help |\n" };

    constexpr auto SortHelp = std::string_view { "# sort\n"
                                                 "\n"
                                                 "Sort lines of text.\n"
                                                 "\n"
                                                 "## Usage\n"
                                                 "\n"
                                                 "`sort [OPTIONS] [FILE...]`\n"
                                                 "\n"
                                                 "## Options\n"
                                                 "\n"
                                                 "| Option | Description |\n"
                                                 "|--------|-------------|\n"
                                                 "| `-r` | Reverse sort order |\n"
                                                 "| `-n` | Compare according to string numerical value |\n"
                                                 "| `-u` | Output only unique lines |\n"
                                                 "| `-k FIELD` | Sort by key field number |\n"
                                                 "| `--help` | Display this help |\n" };

    constexpr auto TailHelp = std::string_view { "# tail\n"
                                                 "\n"
                                                 "Output the last lines of files.\n"
                                                 "\n"
                                                 "## Usage\n"
                                                 "\n"
                                                 "`tail [OPTIONS] [FILE...]`\n"
                                                 "\n"
                                                 "## Options\n"
                                                 "\n"
                                                 "| Option | Description |\n"
                                                 "|--------|-------------|\n"
                                                 "| `-n NUM` | Output the last NUM lines (default: 10) |\n"
                                                 "| `-f` | Follow: output appended data as file grows |\n"
                                                 "| `-h`, `--help` | Display this help |\n" };

    constexpr auto TeeHelp = std::string_view { "# tee\n"
                                                "\n"
                                                "Read stdin, write to stdout and files.\n"
                                                "\n"
                                                "## Usage\n"
                                                "\n"
                                                "`tee [OPTIONS] [FILE...]`\n"
                                                "\n"
                                                "## Options\n"
                                                "\n"
                                                "| Option | Description |\n"
                                                "|--------|-------------|\n"
                                                "| `-a` | Append to files instead of overwriting |\n"
                                                "| `-h`, `--help` | Display this help |\n" };

    constexpr auto TrHelp = std::string_view { "# tr\n"
                                               "\n"
                                               "Translate or delete characters.\n"
                                               "\n"
                                               "## Usage\n"
                                               "\n"
                                               "`tr [OPTIONS] SET1 [SET2]`\n"
                                               "\n"
                                               "Reads from standard input and writes to standard output.\n"
                                               "\n"
                                               "## Options\n"
                                               "\n"
                                               "| Option | Description |\n"
                                               "|--------|-------------|\n"
                                               "| `-d` | Delete characters in SET1 |\n"
                                               "| `-s` | Squeeze repeated output characters in SET2 |\n"
                                               "| `--help` | Display this help |\n"
                                               "\n"
                                               "## Character Classes\n"
                                               "\n"
                                               "`a-z`, `A-Z`, `0-9` are expanded as character ranges.\n" };

    constexpr auto UniqHelp = std::string_view { "# uniq\n"
                                                 "\n"
                                                 "Filter adjacent duplicate lines.\n"
                                                 "\n"
                                                 "## Usage\n"
                                                 "\n"
                                                 "`uniq [OPTIONS] [FILE]`\n"
                                                 "\n"
                                                 "## Options\n"
                                                 "\n"
                                                 "| Option | Description |\n"
                                                 "|--------|-------------|\n"
                                                 "| `-c` | Prefix lines with occurrence count |\n"
                                                 "| `-d` | Only print duplicate lines |\n"
                                                 "| `-i` | Ignore case when comparing |\n"
                                                 "| `--help` | Display this help |\n" };

    constexpr auto WcHelp = std::string_view { "# wc\n"
                                               "\n"
                                               "Count lines, words, and characters.\n"
                                               "\n"
                                               "## Usage\n"
                                               "\n"
                                               "`wc [OPTIONS] [FILE...]`\n"
                                               "\n"
                                               "## Options\n"
                                               "\n"
                                               "| Option | Description |\n"
                                               "|--------|-------------|\n"
                                               "| `-l` | Print line count |\n"
                                               "| `-w` | Print word count |\n"
                                               "| `-c` | Print character count |\n"
                                               "| `--help` | Display this help |\n"
                                               "\n"
                                               "With no options, prints lines, words, and characters.\n" };

} // namespace

// ---------------------------------------------------------------------------
// echo
// ---------------------------------------------------------------------------

namespace
{
    /// Takes up to @p count digits from the front of @p text.
    /// @return Their value, and how many there were.
    [[nodiscard]] std::pair<unsigned, std::size_t> takeDigits(std::string_view& text,
                                                              std::size_t count,
                                                              int base)
    {
        auto value = 0U;
        auto const digits = text.substr(0, count);
        auto const result = std::from_chars(digits.data(), digits.data() + digits.size(), value, base);
        auto const length = static_cast<std::size_t>(result.ptr - digits.data());
        text.remove_prefix(length);
        return { value, length };
    }

    /// Replaces the escape sequences of `echo -e`. Unknown ones stay as they are.
    [[nodiscard]] std::string processEscapeSequences(std::string_view input)
    {
        static constexpr auto SimpleEscapes = std::to_array<std::pair<char, char>>({
            { '\\', '\\' },
            { 'a', '\a' },
            { 'b', '\b' },
            { 'e', '\x1B' },
            { 'f', '\f' },
            { 'n', '\n' },
            { 'r', '\r' },
            { 't', '\t' },
            { 'v', '\v' },
        });

        auto result = std::string {};
        result.reserve(input.size());
        while (!input.empty())
        {
            auto const backslash = std::min(input.find('\\'), input.size());
            result += input.substr(0, backslash);
            input.remove_prefix(backslash);
            if (input.size() < 2)
            {
                result += input;
                break;
            }

            auto const kind = input[1];
            auto const simple = std::span { SimpleEscapes };
            auto const row = std::ranges::find(simple, kind, &std::pair<char, char>::first);
            input.remove_prefix(2);
            if (row != simple.end())
                result += row->second;
            else if (kind == '0')
                result += static_cast<char>(takeDigits(input, 3, 8).first);
            else if (kind != 'x')
                (result += '\\') += kind;
            else if (auto const [value, digits] = takeDigits(input, 2, 16); digits > 0)
                result += static_cast<char>(value);
            else
                result += "\\x";
        }
        return result;
    }
} // namespace

int runEcho(Context& context, std::span<CommandWord const> arguments)
{
    if (!operandsUnlessHelp(arguments))
        return renderHelp(context, EchoHelp);

    auto suppressNewline = false;
    auto interpretEscapes = false;
    auto words = arguments.subspan(1);
    while (!words.empty())
    {
        auto const& argument = words.front();
        if (argument.isEndOfOptions())
        {
            words = words.subspan(1);
            break;
        }
        if (!isShortOptions(argument))
            break;
        // Options before an unknown one count, although the argument is text then.
        auto const options = std::string_view { argument.text }.substr(1);
        auto const known = options.substr(0, options.find_first_not_of("ne"));
        suppressNewline = suppressNewline || known.contains('n');
        interpretEscapes = interpretEscapes || known.contains('e');
        if (known.size() != options.size())
            break;
        words = words.subspan(1);
    }

    auto output = std::string {};
    for (auto const& word: words)
    {
        if (&word != &words.front())
            output += ' ';
        output += word.text;
    }
    if (interpretEscapes)
        output = processEscapeSequences(output);
    if (!suppressNewline)
        output += '\n';
    std::ignore = context.write(output);
    return 0;
}

// ---------------------------------------------------------------------------
// basename, dirname
// ---------------------------------------------------------------------------

int runBasename(Context& context, std::span<CommandWord const> arguments)
{
    auto const operands = operandsUnlessHelp(arguments);
    if (!operands)
        return renderHelp(context, BasenameHelp);
    if (operands->empty())
    {
        context.error("basename: missing operand");
        return 1;
    }

    auto name = std::filesystem::path(operands->front().text).filename().string();
    if (name.empty())
        name = "/";
    if (operands->size() >= 2)
    {
        auto const& suffix = (*operands)[1].text;
        if (name.size() > suffix.size() && name.ends_with(suffix))
            name.resize(name.size() - suffix.size());
    }
    std::ignore = writeLine(context, name);
    return 0;
}

int runDirname(Context& context, std::span<CommandWord const> arguments)
{
    auto const operands = operandsUnlessHelp(arguments);
    if (!operands)
        return renderHelp(context, DirnameHelp);
    if (operands->empty())
    {
        context.error("dirname: missing operand");
        return 1;
    }

    auto parent = core::platform::normalizePath(std::filesystem::path(operands->front().text).parent_path());
    if (parent.empty())
        parent = ".";
    std::ignore = writeLine(context, parent);
    return 0;
}

// ---------------------------------------------------------------------------
// head, tail
// ---------------------------------------------------------------------------

namespace
{
    /// What `head` and `tail` were asked to do.
    struct LineCountOptions
    {
        bool help = false;              ///< Show help.
        bool follow = false;            ///< `-f`, only for `tail`.
        std::size_t count = 10;         ///< `-n`.
        std::vector<CommandWord> files; ///< The files to read.
    };

    /// Reads the arguments of `head` and `tail`.
    /// @return The options, or nothing if there was an error, which is reported.
    [[nodiscard]] std::optional<LineCountOptions> parseLineCountOptions(
        Context& context, std::span<CommandWord const> arguments, bool acceptsFollow)
    {
        auto result = LineCountOptions {};
        auto const& command = arguments.front();
        auto rest = arguments.subspan(1);
        while (!rest.empty())
        {
            auto const& argument = takeNext(rest);
            if (argument.isEndOfOptions())
            {
                result.files.insert(result.files.end(), rest.begin(), rest.end());
                break;
            }
            if (argument.is("-h") || argument.is("--help"))
            {
                result.help = true;
                break;
            }
            if (argument.is("-n"))
            {
                if (rest.empty())
                {
                    context.error(std::format("{}: option requires an argument -- 'n'", command.text));
                    return std::nullopt;
                }
                auto const& text = takeNext(rest).text;
                auto const count = parseLineCount(text);
                if (!count)
                {
                    context.error(std::format("{}: invalid number of lines: '{}'", command.text, text));
                    return std::nullopt;
                }
                result.count = *count;
            }
            else if (acceptsFollow && argument.is("-f"))
            {
                result.follow = true;
            }
            else
            {
                result.files.push_back(argument);
            }
        }
        return result;
    }

    /// The last lines of an input.
    class LastLines
    {
      public:
        /// @param count How many to keep.
        explicit LastLines(std::size_t count) noexcept: _count { count } {}

        /// Adds a line and drops the oldest if there are too many.
        Visit operator()(std::string_view line)
        {
            _lines.emplace_back(line);
            if (_lines.size() > _count)
                _lines.pop_front();
            return Visit::Continue;
        }

        /// @return The lines.
        [[nodiscard]] std::deque<std::string> const& lines() const noexcept { return _lines; }

      private:
        std::size_t _count;
        std::deque<std::string> _lines;
    };

    /// `tail -f FILE`: outputs the last lines, then all that are added to the file.
    [[nodiscard]] int followFile(Context& context, std::string const& file, std::size_t count)
    {
        // An injected file system hands out a snapshot, which never grows.
        auto const opened = InputFile::open(context, file, ReadExtent::Growing);
        if (!opened)
        {
            context.error(std::format("tail: cannot open '{}': {}", file, opened.error()));
            return 1;
        }

        auto& reader = (*opened)->lines();
        auto last = LastLines { count };
        if (auto const visited = visitLines(reader, std::ref(last)); !visited)
            return exitCodeOf(visited.error());
        if (auto const exitCode = writeLines(context, last.lines()); exitCode != 0)
            return exitCode;

        auto const output = [&context](std::string_view line) {
            return visitAfter(writeLine(context, line));
        };
        while (context.written == platform::WriteResult::Complete)
        {
            if (auto const visited = visitLines(reader, output); !visited)
                return exitCodeOf(visited.error());
            std::this_thread::sleep_for(std::chrono::milliseconds { 100 });
        }
        return 0;
    }
} // namespace

int runHead(Context& context, std::span<CommandWord const> arguments)
{
    auto const options = parseLineCountOptions(context, arguments, false);
    if (!options)
        return 1;
    if (options->help)
        return renderHelp(context, HeadHelp);

    auto left = options->count;
    return visitLinesOfFiles(context, "head", options->files, [&](std::string_view line) {
        if (left == 0 || !writeLine(context, line))
            return Visit::Stop;
        --left;
        return left == 0 ? Visit::Stop : Visit::Continue;
    });
}

int runTail(Context& context, std::span<CommandWord const> arguments)
{
    auto const options = parseLineCountOptions(context, arguments, true);
    if (!options)
        return 1;
    if (options->help)
        return renderHelp(context, TailHelp);
    if (options->follow && !options->files.empty())
        return followFile(context, options->files.back().text, options->count);

    auto last = LastLines { options->count };
    if (auto const exitCode = visitLinesOfFiles(context, "tail", options->files, std::ref(last));
        exitCode != 0)
        return exitCode;
    if (auto const exitCode = writeLines(context, last.lines()); exitCode != 0 || !options->follow)
        return exitCode;

    // Follow the standard input: a terminal goes on after Ctrl-D.
    while (context.written == platform::WriteResult::Complete)
    {
        auto const block = context.lines().block();
        if (!block)
            return block.error() == ReadError::Stopped ? StoppedExitCode : 0;
        if (!*block || !context.write(**block))
            break;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// wc
// ---------------------------------------------------------------------------

namespace
{
    [[nodiscard]] bool isSpace(char character)
    {
        return std::isspace(static_cast<unsigned char>(character)) != 0;
    }

    [[nodiscard]] std::size_t countWords(std::string_view line)
    {
        auto count = std::size_t { 0 };
        auto afterSpace = true;
        for (auto const character: line)
        {
            auto const space = isSpace(character);
            if (afterSpace && !space)
                ++count;
            afterSpace = space;
        }
        return count;
    }
} // namespace

int runWc(Context& context, std::span<CommandWord const> arguments)
{
    auto showLines = false;
    auto showWords = false;
    auto showCharacters = false;
    auto files = std::vector<CommandWord> {};

    auto rest = arguments.subspan(1);
    while (!rest.empty())
    {
        auto const& argument = takeNext(rest);
        if (argument.isEndOfOptions())
        {
            files.insert(files.end(), rest.begin(), rest.end());
            break;
        }
        if (argument.is("--help"))
            return renderHelp(context, WcHelp);
        if (!isShortOptions(argument))
        {
            files.push_back(argument);
            continue;
        }
        for (auto const option: std::string_view { argument.text }.substr(1))
        {
            switch (option)
            {
                case 'l': showLines = true; break;
                case 'w': showWords = true; break;
                case 'c': showCharacters = true; break;
                default: context.error(std::format("wc: invalid option -- '{}'", option)); return 1;
            }
        }
    }
    if (!showLines && !showWords && !showCharacters)
        showLines = showWords = showCharacters = true;

    auto lines = std::size_t { 0 };
    auto words = std::size_t { 0 };
    auto characters = std::size_t { 0 };
    auto const exitCode = visitLinesOfFiles(context, "wc", std::move(files), [&](std::string_view line) {
        ++lines;
        words += countWords(line);
        characters += line.size() + 1; // the line break
        return Visit::Continue;
    });
    if (exitCode != 0)
        return exitCode;

    auto output = std::string {};
    for (auto const& [isShown, count]: { std::pair { showLines, lines },
                                         std::pair { showWords, words },
                                         std::pair { showCharacters, characters } })
        if (isShown)
            output += std::format("{}{}", output.empty() ? "" : " ", count);
    std::ignore = writeLine(context, output);
    return 0;
}

// ---------------------------------------------------------------------------
// sort
// ---------------------------------------------------------------------------

namespace
{
    /// @return Field number @p field of a line, counted from 1 and separated by white space; the whole line
    /// for 0
    ///         or less.
    [[nodiscard]] std::string_view fieldOf(std::string_view line, int field)
    {
        if (field <= 0)
            return line;
        auto const isNoSpace = [](char character) {
            return !isSpace(character);
        };
        auto const skip = [&line](auto const& predicate) {
            line.remove_prefix(
                static_cast<std::size_t>(std::ranges::find_if_not(line, predicate) - line.begin()));
        };
        while (field > 1 && !line.empty())
        {
            skip(isNoSpace);
            skip(isSpace);
            --field;
        }
        return line.substr(0, static_cast<std::size_t>(std::ranges::find_if(line, isSpace) - line.begin()));
    }

    /// @return The number a text starts with, or 0.
    [[nodiscard]] double leadingNumber(std::string_view text)
    {
        auto value = 0.0;
        std::from_chars(text.data(), text.data() + text.size(), value);
        return value;
    }
} // namespace

int runSort(Context& context, std::span<CommandWord const> arguments)
{
    auto reverse = false;
    auto numeric = false;
    auto unique = false;
    auto keyField = 0; // 0 = whole line
    auto files = std::vector<CommandWord> {};

    auto rest = arguments.subspan(1);
    while (!rest.empty())
    {
        auto const& argument = takeNext(rest);
        if (argument.isEndOfOptions())
        {
            files.insert(files.end(), rest.begin(), rest.end());
            break;
        }
        if (argument.is("--help"))
            return renderHelp(context, SortHelp);
        if (!isShortOptions(argument))
        {
            files.push_back(argument);
            continue;
        }
        for (auto const option: std::string_view { argument.text }.substr(1))
        {
            switch (option)
            {
                case 'r': reverse = true; break;
                case 'n': numeric = true; break;
                case 'u': unique = true; break;
                case 'k': {
                    if (rest.empty())
                    {
                        context.error("sort: option requires an argument -- 'k'");
                        return 1;
                    }
                    auto const& text = takeNext(rest).text;
                    auto const key = parseSortKey(text);
                    if (!key)
                    {
                        context.error(std::format("sort: invalid key: '{}'", text));
                        return 1;
                    }
                    keyField = *key;
                    break;
                }
                default: context.error(std::format("sort: invalid option -- '{}'", option)); return 1;
            }
            // What follows `k` in the same argument does not count.
            if (option == 'k')
                break;
        }
    }

    auto lines = std::vector<std::string> {};
    auto const exitCode =
        visitLinesOfFiles(context, "sort", std::move(files), [&lines](std::string_view line) {
            lines.emplace_back(line);
            return Visit::Continue;
        });
    if (exitCode != 0)
        return exitCode;

    auto const sortBy = [&](auto const& keyOf) {
        std::ranges::sort(lines, [&](std::string const& left, std::string const& right) {
            auto const leftKey = keyOf(left);
            auto const rightKey = keyOf(right);
            return reverse ? leftKey > rightKey : leftKey < rightKey;
        });
    };
    if (numeric)
        sortBy([keyField](std::string_view line) { return leadingNumber(fieldOf(line, keyField)); });
    else
        sortBy([keyField](std::string_view line) { return fieldOf(line, keyField); });

    if (unique)
    {
        auto const [first, last] = std::ranges::unique(lines);
        lines.erase(first, last);
    }
    return writeLines(context, lines);
}

// ---------------------------------------------------------------------------
// uniq
// ---------------------------------------------------------------------------

int runUniq(Context& context, std::span<CommandWord const> arguments)
{
    auto showCount = false;
    auto duplicatesOnly = false;
    auto ignoreCase = false;
    auto files = std::vector<CommandWord> {};

    auto rest = arguments.subspan(1);
    while (!rest.empty())
    {
        auto const& argument = takeNext(rest);
        if (argument.isEndOfOptions())
        {
            files.insert(files.end(), rest.begin(), rest.end());
            break;
        }
        if (argument.is("--help"))
            return renderHelp(context, UniqHelp);
        if (!isShortOptions(argument))
        {
            files.push_back(argument);
            continue;
        }
        for (auto const option: std::string_view { argument.text }.substr(1))
        {
            switch (option)
            {
                case 'c': showCount = true; break;
                case 'd': duplicatesOnly = true; break;
                case 'i': ignoreCase = true; break;
                default: context.error(std::format("uniq: invalid option -- '{}'", option)); return 1;
            }
        }
    }

    auto const isSame = [ignoreCase](std::string_view left, std::string_view right) {
        auto const lower = [](char character) {
            return std::tolower(static_cast<unsigned char>(character));
        };
        return ignoreCase ? std::ranges::equal(left, right, {}, lower, lower) : left == right;
    };

    auto first = std::string {}; // of the equal lines read last
    auto count = std::size_t { 0 };
    // A count is known only once the next line differs. Without one, a line is written as soon as it is clear
    // that it has to be.
    auto const wantedCount = std::size_t { duplicatesOnly ? 2U : 1U };
    auto const writeCount = [&] {
        return !showCount || count < wantedCount || context.write(std::format("{:>7} {}\n", count, first));
    };
    auto const exitCode = visitLinesOfFiles(context, "uniq", std::move(files), [&](std::string_view line) {
        if (count > 0 && isSame(first, line))
        {
            ++count;
        }
        else
        {
            if (!writeCount())
                return Visit::Stop;
            first = line;
            count = 1;
        }
        return visitAfter(showCount || count != wantedCount || writeLine(context, first));
    });
    if (exitCode != StoppedExitCode)
        std::ignore = writeCount();
    return exitCode;
}

// ---------------------------------------------------------------------------
// cut
// ---------------------------------------------------------------------------

namespace
{
    /// Fields or characters from the first to the last number, counted from 1.
    using SelectedRange = std::pair<int, int>;

    /// Reads the ranges of `cut`, such as `1`, `1,3`, `1-3` or `2-`. A text that is no number counts as 0,
    /// which selects nothing.
    [[nodiscard]] std::vector<SelectedRange> parseSelection(std::string_view text)
    {
        constexpr auto OpenEnd = 999999;
        auto const numberOr = [](std::string_view digits, int value) {
            std::from_chars(digits.data(), digits.data() + digits.size(), value);
            return value;
        };

        auto ranges = std::vector<SelectedRange> {};
        while (!text.empty())
        {
            auto const comma = std::min(text.find(','), text.size());
            auto const part = text.substr(0, comma);
            auto const dash = part.find('-');
            if (dash == std::string_view::npos)
                ranges.emplace_back(numberOr(part, 0), numberOr(part, 0));
            else
                ranges.emplace_back(numberOr(part.substr(0, dash), 1),
                                    numberOr(part.substr(dash + 1), OpenEnd));
            text.remove_prefix(std::min(comma + 1, text.size()));
        }
        return ranges;
    }

    /// Calls @p select with the index of everything selected out of @p count things.
    void forEachSelected(std::span<SelectedRange const> ranges,
                         std::size_t count,
                         std::invocable<std::size_t> auto const& select)
    {
        for (auto const& [first, last]: ranges)
        {
            auto const start = static_cast<std::size_t>(std::max(first, 1)) - 1;
            auto const end = std::min(static_cast<std::size_t>(std::max(last, 0)), count);
            for (auto const index: std::views::iota(std::min(start, end), end))
                select(index);
        }
    }

    [[nodiscard]] std::string selectFields(std::string_view line,
                                           std::span<SelectedRange const> ranges,
                                           char delimiter)
    {
        auto fields = std::vector<std::string_view> {};
        auto rest = line;
        while (true)
        {
            auto const end = rest.find(delimiter);
            fields.push_back(rest.substr(0, end));
            if (end == std::string_view::npos)
                break;
            rest.remove_prefix(end + 1);
        }

        auto output = std::string {};
        auto isFirst = true;
        forEachSelected(ranges, fields.size(), [&](std::size_t index) {
            if (!std::exchange(isFirst, false))
                output += delimiter;
            output += fields[index];
        });
        return output;
    }

    [[nodiscard]] std::string selectCharacters(std::string_view line, std::span<SelectedRange const> ranges)
    {
        auto output = std::string {};
        forEachSelected(ranges, line.size(), [&](std::size_t index) { output += line[index]; });
        return output;
    }
} // namespace

int runCut(Context& context, std::span<CommandWord const> arguments)
{
    auto delimiter = std::string_view {};
    auto fields = std::string_view {};
    auto characters = std::string_view {};
    auto files = std::vector<CommandWord> {};

    using ValueOption = std::pair<std::string_view, std::string_view*>;
    auto const valueOptionRows =
        std::to_array<ValueOption>({ { "-d", &delimiter }, { "-f", &fields }, { "-c", &characters } });
    auto const valueOptions = std::span { valueOptionRows };

    auto rest = arguments.subspan(1);
    while (!rest.empty())
    {
        auto const& argument = takeNext(rest);
        if (argument.isEndOfOptions())
        {
            files.insert(files.end(), rest.begin(), rest.end());
            break;
        }
        if (argument.is("--help"))
            return renderHelp(context, CutHelp);
        auto const option = argument.isOption()
                                ? std::ranges::find(valueOptions, argument.text, &ValueOption::first)
                                : valueOptions.end();
        if (option == valueOptions.end())
        {
            files.push_back(argument);
            continue;
        }
        if (rest.empty())
        {
            context.error(std::format("cut: option requires an argument -- '{}'",
                                      std::string_view { argument.text }.substr(1)));
            return 1;
        }
        *option->second = takeNext(rest).text;
    }

    if (fields.empty() && characters.empty())
    {
        context.error("cut: you must specify a list of bytes, characters, or fields");
        return 1;
    }

    auto const ranges = parseSelection(fields.empty() ? characters : fields);
    auto const separator = delimiter.empty() ? '\t' : delimiter.front();
    return visitLinesOfFiles(context, "cut", std::move(files), [&](std::string_view line) {
        return visitAfter(writeLine(context,
                                    fields.empty() ? selectCharacters(line, ranges)
                                                   : selectFields(line, ranges, separator)));
    });
}

// ---------------------------------------------------------------------------
// tr
// ---------------------------------------------------------------------------

namespace
{
    /// Replaces ranges such as `a-z` by all their characters.
    [[nodiscard]] std::string expandRanges(std::string_view set)
    {
        auto result = std::string {};
        while (!set.empty())
        {
            if (set.size() < 3 || set[1] != '-')
            {
                result += set.front();
                set.remove_prefix(1);
                continue;
            }
            auto const from = int { set[0] };
            auto const to = int { set[2] };
            auto const start = result.size();
            for (auto const character: std::views::iota(std::min(from, to), std::max(from, to) + 1))
                result += static_cast<char>(character);
            if (from > to)
                std::ranges::reverse(std::views::drop(result, static_cast<std::ptrdiff_t>(start)));
            set.remove_prefix(3);
        }
        return result;
    }
} // namespace

int runTr(Context& context, std::span<CommandWord const> arguments)
{
    auto deletes = false;
    auto squeezes = false;

    auto rest = arguments.subspan(1);
    while (!rest.empty())
    {
        auto const& argument = rest.front();
        if (argument.isEndOfOptions())
        {
            rest = rest.subspan(1);
            break;
        }
        if (argument.is("--help"))
            return renderHelp(context, TrHelp);
        if (!isShortOptions(argument))
            break;
        for (auto const option: std::string_view { argument.text }.substr(1))
        {
            switch (option)
            {
                case 'd': deletes = true; break;
                case 's': squeezes = true; break;
                default: context.error(std::format("tr: invalid option -- '{}'", option)); return 1;
            }
        }
        rest = rest.subspan(1);
    }

    auto const from = expandRanges(rest.empty() ? std::string_view {} : takeNext(rest).text);
    auto const to = expandRanges(rest.empty() ? std::string_view {} : takeNext(rest).text);
    if (from.empty())
    {
        context.error("tr: missing operand");
        return 1;
    }

    auto lastOutput = '\0';
    auto const translate = [&](std::string_view block) {
        auto output = std::string {};
        output.reserve(block.size());
        for (auto const character: block)
        {
            auto const position = from.find(character);
            auto const isInSet = position != std::string::npos;
            if (deletes)
            {
                if (!isInSet)
                    output += character;
                continue;
            }
            auto const mapped = isInSet && !to.empty() ? to[std::min(position, to.size() - 1)] : character;
            if (squeezes && !to.empty() && isInSet && mapped == lastOutput)
                continue;
            output += mapped;
            lastOutput = mapped;
        }
        return output;
    };

    while (true)
    {
        auto const block = context.lines().block();
        if (!block)
            return exitCodeOf(block.error());
        if (!*block || !context.write(translate(**block)))
            return 0;
    }
}

// ---------------------------------------------------------------------------
// tee
// ---------------------------------------------------------------------------

namespace
{
    /// A file that `tee` writes to.
    class CopyTarget
    {
      public:
        /// Opens a file. Only a named pipe or a device is opened by its handle, as InputFile does: the file
        /// system does not model them, and opening a pipe can take for ever.
        /// @return The file, or nothing if that failed. If it was stopped, Context::written says so.
        [[nodiscard]] static std::optional<CopyTarget> open(Context& context,
                                                            std::string const& file,
                                                            core::platform::WriteMode mode)
        {
            auto const path = core::platform::resolveDevicePath(file);
            auto const& files = context.files;
            auto const isDevice = path != std::filesystem::path(file);
            auto const isPipeOrDevice =
                !files.isRegularFile(path) && !files.isDirectory(path) && (isDevice || files.exists(path));
            if (!isPipeOrDevice)
            {
                auto stream = files.openWrite(path, mode);
                return stream ? std::optional { CopyTarget { *std::move(stream) } } : std::nullopt;
            }
            auto const start = mode == core::platform::WriteMode::Append ? O_APPEND : O_TRUNC;
            auto const handle =
                openUnlessStopped(context.processes, path, O_WRONLY | O_CREAT | start, context.stop);
            if (!handle)
                context.written = platform::WriteResult::Stopped;
            if (!handle || !*handle)
                return std::nullopt;
            return CopyTarget { std::make_unique<OpenHandle>(context.processes, **handle) };
        }

        /// Writes to the file. Errors are left out, as everywhere in `tee`.
        /// @return False if it was stopped. Context::written then says so.
        [[nodiscard]] bool write(Context& context, std::string_view text) const
        {
            if (_stream)
            {
                _stream->write(text.data(), static_cast<std::streamsize>(text.size()));
                return true;
            }
            if (platform::writeAll(_handle->get(), text, context.stop) != platform::WriteResult::Stopped)
                return true;
            context.written = platform::WriteResult::Stopped;
            return false;
        }

      private:
        /// Closes a handle in the end.
        class OpenHandle
        {
          public:
            OpenHandle(platform::ProcessManager& processes, core::platform::NativeHandle handle) noexcept:
                _processes { &processes }, _handle { handle }
            {
            }

            ~OpenHandle() { _processes->closeHandle(_handle); }

            OpenHandle(OpenHandle const&) = delete;
            OpenHandle(OpenHandle&&) = delete;
            OpenHandle& operator=(OpenHandle const&) = delete;
            OpenHandle& operator=(OpenHandle&&) = delete;

            [[nodiscard]] core::platform::NativeHandle get() const noexcept { return _handle; }

          private:
            platform::ProcessManager* _processes;
            core::platform::NativeHandle _handle;
        };

        explicit CopyTarget(std::unique_ptr<std::ostream> stream) noexcept: _stream { std::move(stream) } {}

        explicit CopyTarget(std::unique_ptr<OpenHandle> handle) noexcept: _handle { std::move(handle) } {}

        std::unique_ptr<std::ostream> _stream; ///< One of the two is null.
        std::unique_ptr<OpenHandle> _handle;
    };
} // namespace

int runTee(Context& context, std::span<CommandWord const> arguments)
{
    auto mode = core::platform::WriteMode::Truncate;
    auto files = std::vector<CommandWord> {};

    auto rest = arguments.subspan(1);
    while (!rest.empty())
    {
        auto const& argument = takeNext(rest);
        if (argument.isEndOfOptions())
        {
            files.insert(files.end(), rest.begin(), rest.end());
            break;
        }
        if (argument.is("-h") || argument.is("--help"))
            return renderHelp(context, TeeHelp);
        if (argument.is("-a") || argument.is("--append"))
        {
            mode = core::platform::WriteMode::Append;
        }
        else if (argument.isOption())
        {
            context.error(unknownWordMessage("tee", argument.text));
            return 1;
        }
        else
        {
            files.push_back(argument);
        }
    }

    auto targets = std::vector<CopyTarget> {};
    for (auto const& word: files)
    {
        auto const& file = word.text;
        auto target = CopyTarget::open(context, file, mode);
        if (!target)
        {
            auto const isStopped = context.written == platform::WriteResult::Stopped;
            context.error(std::format("tee: {}: {}", file, isStopped ? "interrupted" : "Permission denied"));
            return 1; // runCommand() makes 130 of it if it was stopped.
        }
        targets.push_back(*std::move(target));
    }

    while (true)
    {
        auto const block = context.lines().block();
        if (!block)
            return exitCodeOf(block.error());
        if (!*block)
            return 0;
        for (auto const& target: targets)
            if (!target.write(context, **block))
                return 0;
        if (!context.write(**block))
            return 0;
    }
}

} // namespace endo::commands
