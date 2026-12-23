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
#include <istream>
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

#include <commands/Commands.hpp>
#include <commands/InlineArgParser.hpp>
#include <commands/Rendering.hpp>

namespace endo::commands
{

namespace
{
    // -----------------------------------------------------------------------
    // Arguments
    // -----------------------------------------------------------------------

    /// Takes the first of the @p rest of the arguments, which must not be empty.
    [[nodiscard]] std::string_view takeNext(std::span<std::string const>& rest)
    {
        auto const next = std::string_view { rest.front() };
        rest = rest.subspan(1);
        return next;
    }

    /// Whether @p argument is made of short options, such as `-rn`.
    [[nodiscard]] bool isShortOptions(std::string_view argument)
    {
        return argument.starts_with('-') && argument.size() > 1 && argument[1] != '-';
    }

    /// The arguments of a command that knows no option but `-h` and `--help`.
    /// @return Its operands, or nothing if help is wanted.
    [[nodiscard]] std::optional<std::vector<std::string>> operandsUnlessHelp(
        std::span<std::string const> arguments)
    {
        auto operands = std::vector<std::string> {};
        auto rest = arguments.subspan(1);
        while (!rest.empty())
        {
            auto const argument = takeNext(rest);
            if (argument == "--")
            {
                operands.insert(operands.end(), rest.begin(), rest.end());
                break;
            }
            if (argument == "--help" || argument == "-h")
                return std::nullopt;
            operands.emplace_back(argument);
        }
        return operands;
    }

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
    /// standard input, and so is no file at all. If any file cannot be opened, nothing is read.
    /// @param command The name of the command, for messages.
    /// @return The exit code: 0 at the end or once @p visit wants no more.
    [[nodiscard]] int visitLinesOfFiles(Context& context,
                                        std::string_view command,
                                        std::vector<std::string> files,
                                        std::invocable<std::string_view> auto const& visit)
    {
        if (files.empty())
            files.emplace_back("-");

        // Open all once, to know about errors before there is any output. Regular files are closed again,
        // since so many may be named that they cannot all be open. Others, such as pipes, can be opened only
        // once.
        auto streams = std::vector<std::unique_ptr<std::istream>>(files.size());
        auto allOpened = true;
        for (auto&& [file, stream]: std::views::zip(files, streams))
        {
            if (file == "-")
                continue;
            auto const path = core::platform::resolveDevicePath(file);
            auto opened = context.files.openRead(path);
            if (!opened)
            {
                context.error(std::format("{}: {}: {}", command, file, opened.error()));
                allOpened = false;
            }
            else if (!context.files.isRegularFile(path))
            {
                stream = std::move(*opened);
            }
        }
        if (!allOpened)
            return 1;

        for (auto&& [file, stream]: std::views::zip(files, streams))
        {
            auto fileReader = std::optional<LineReader> {};
            if (file != "-")
            {
                if (!stream)
                {
                    auto opened = context.files.openRead(core::platform::resolveDevicePath(file));
                    if (!opened)
                    {
                        context.error(std::format("{}: {}: {}", command, file, opened.error()));
                        return 1;
                    }
                    stream = std::move(*opened);
                }
                fileReader.emplace(*stream, context.stop);
            }
            auto const visited = visitLines(fileReader ? *fileReader : context.lines(), visit);
            if (!visited)
                return exitCodeOf(visited.error());
            if (*visited == Visit::Stop)
                return 0;
            stream.reset();
        }
        return 0;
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

int runEcho(Context& context, std::span<std::string const> arguments)
{
    if (!operandsUnlessHelp(arguments))
        return renderHelp(context, EchoHelp);

    auto suppressNewline = false;
    auto interpretEscapes = false;
    auto words = arguments.subspan(1);
    while (!words.empty())
    {
        auto const argument = std::string_view { words.front() };
        if (argument == "--")
        {
            words = words.subspan(1);
            break;
        }
        if (!isShortOptions(argument))
            break;
        // Options before an unknown one count, although the argument is text then.
        auto const options = argument.substr(1);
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
        output += word;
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

int runBasename(Context& context, std::span<std::string const> arguments)
{
    auto const operands = operandsUnlessHelp(arguments);
    if (!operands)
        return renderHelp(context, BasenameHelp);
    if (operands->empty())
    {
        context.error("basename: missing operand");
        return 1;
    }

    auto name = std::filesystem::path(operands->front()).filename().string();
    if (name.empty())
        name = "/";
    if (operands->size() >= 2)
    {
        auto const& suffix = (*operands)[1];
        if (name.size() > suffix.size() && name.ends_with(suffix))
            name.resize(name.size() - suffix.size());
    }
    std::ignore = writeLine(context, name);
    return 0;
}

int runDirname(Context& context, std::span<std::string const> arguments)
{
    auto const operands = operandsUnlessHelp(arguments);
    if (!operands)
        return renderHelp(context, DirnameHelp);
    if (operands->empty())
    {
        context.error("dirname: missing operand");
        return 1;
    }

    auto parent = core::platform::normalizePath(std::filesystem::path(operands->front()).parent_path());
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
        std::size_t count = 10;         ///< `-n`. A negative number means all lines.
        std::vector<std::string> files; ///< The files to read.
    };

    /// Reads the arguments of `head` and `tail`.
    /// @return The options, or nothing if there was an error, which is reported.
    [[nodiscard]] std::optional<LineCountOptions> parseLineCountOptions(
        Context& context, std::span<std::string const> arguments, bool acceptsFollow)
    {
        auto result = LineCountOptions {};
        auto const& command = arguments.front();
        auto rest = arguments.subspan(1);
        while (!rest.empty())
        {
            auto const argument = takeNext(rest);
            if (argument == "--")
            {
                result.files.insert(result.files.end(), rest.begin(), rest.end());
                break;
            }
            if (argument == "-h" || argument == "--help")
            {
                result.help = true;
                break;
            }
            if (argument == "-n")
            {
                if (rest.empty())
                {
                    context.error(std::format("{}: option requires an argument -- 'n'", command));
                    return std::nullopt;
                }
                auto const text = takeNext(rest);
                auto const count = parseNumber(text);
                if (!count)
                {
                    context.error(std::format("{}: invalid number of lines: '{}'", command, text));
                    return std::nullopt;
                }
                result.count = static_cast<std::size_t>(*count);
            }
            else if (acceptsFollow && argument == "-f")
            {
                result.follow = true;
            }
            else
            {
                result.files.emplace_back(argument);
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
    [[nodiscard]] int followFile(Context& context, std::string_view file, std::size_t count)
    {
        // An injected file system hands out a snapshot, which never grows.
        auto const stream = context.files.openRead(core::platform::resolveDevicePath(file));
        if (!stream)
        {
            context.error(std::format("tail: cannot open '{}': {}", file, stream.error()));
            return 1;
        }

        auto reader = LineReader { **stream, context.stop };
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

int runHead(Context& context, std::span<std::string const> arguments)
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

int runTail(Context& context, std::span<std::string const> arguments)
{
    auto const options = parseLineCountOptions(context, arguments, true);
    if (!options)
        return 1;
    if (options->help)
        return renderHelp(context, TailHelp);
    if (options->follow && !options->files.empty())
        return followFile(context, options->files.back(), options->count);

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

int runWc(Context& context, std::span<std::string const> arguments)
{
    auto showLines = false;
    auto showWords = false;
    auto showCharacters = false;
    auto files = std::vector<std::string> {};

    auto rest = arguments.subspan(1);
    while (!rest.empty())
    {
        auto const argument = takeNext(rest);
        if (argument == "--")
        {
            files.insert(files.end(), rest.begin(), rest.end());
            break;
        }
        if (argument == "--help")
            return renderHelp(context, WcHelp);
        if (!isShortOptions(argument))
        {
            files.emplace_back(argument);
            continue;
        }
        for (auto const option: argument.substr(1))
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

int runSort(Context& context, std::span<std::string const> arguments)
{
    auto reverse = false;
    auto numeric = false;
    auto unique = false;
    auto keyField = 0; // 0 = whole line
    auto files = std::vector<std::string> {};

    auto rest = arguments.subspan(1);
    while (!rest.empty())
    {
        auto const argument = takeNext(rest);
        if (argument == "--")
        {
            files.insert(files.end(), rest.begin(), rest.end());
            break;
        }
        if (argument == "--help")
            return renderHelp(context, SortHelp);
        if (!isShortOptions(argument))
        {
            files.emplace_back(argument);
            continue;
        }
        for (auto const option: argument.substr(1))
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
                    auto const text = takeNext(rest);
                    if (std::from_chars(text.data(), text.data() + text.size(), keyField).ec != std::errc {})
                    {
                        context.error(std::format("sort: invalid key: '{}'", text));
                        return 1;
                    }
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

int runUniq(Context& context, std::span<std::string const> arguments)
{
    auto showCount = false;
    auto duplicatesOnly = false;
    auto ignoreCase = false;
    auto files = std::vector<std::string> {};

    auto rest = arguments.subspan(1);
    while (!rest.empty())
    {
        auto const argument = takeNext(rest);
        if (argument == "--")
        {
            files.insert(files.end(), rest.begin(), rest.end());
            break;
        }
        if (argument == "--help")
            return renderHelp(context, UniqHelp);
        if (!isShortOptions(argument))
        {
            files.emplace_back(argument);
            continue;
        }
        for (auto const option: argument.substr(1))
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
    if (exitCode == 0)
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

int runCut(Context& context, std::span<std::string const> arguments)
{
    auto delimiter = std::string_view {};
    auto fields = std::string_view {};
    auto characters = std::string_view {};
    auto files = std::vector<std::string> {};

    using ValueOption = std::pair<std::string_view, std::string_view*>;
    auto const valueOptionRows =
        std::to_array<ValueOption>({ { "-d", &delimiter }, { "-f", &fields }, { "-c", &characters } });
    auto const valueOptions = std::span { valueOptionRows };

    auto rest = arguments.subspan(1);
    while (!rest.empty())
    {
        auto const argument = takeNext(rest);
        if (argument == "--")
        {
            files.insert(files.end(), rest.begin(), rest.end());
            break;
        }
        if (argument == "--help")
            return renderHelp(context, CutHelp);
        auto const option = std::ranges::find(valueOptions, argument, &ValueOption::first);
        if (option == valueOptions.end())
        {
            files.emplace_back(argument);
            continue;
        }
        if (rest.empty())
        {
            context.error(std::format("cut: option requires an argument -- '{}'", argument.substr(1)));
            return 1;
        }
        *option->second = takeNext(rest);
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

int runTr(Context& context, std::span<std::string const> arguments)
{
    auto deletes = false;
    auto squeezes = false;

    auto rest = arguments.subspan(1);
    while (!rest.empty())
    {
        auto const argument = std::string_view { rest.front() };
        if (argument == "--")
        {
            rest = rest.subspan(1);
            break;
        }
        if (argument == "--help")
            return renderHelp(context, TrHelp);
        if (!isShortOptions(argument))
            break;
        for (auto const option: argument.substr(1))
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

    auto const from = expandRanges(rest.empty() ? std::string_view {} : takeNext(rest));
    auto const to = expandRanges(rest.empty() ? std::string_view {} : takeNext(rest));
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

int runTee(Context& context, std::span<std::string const> arguments)
{
    auto mode = core::platform::WriteMode::Truncate;
    auto files = std::vector<std::string> {};

    auto rest = arguments.subspan(1);
    while (!rest.empty())
    {
        auto const argument = takeNext(rest);
        if (argument == "--")
        {
            files.insert(files.end(), rest.begin(), rest.end());
            break;
        }
        if (argument == "-h" || argument == "--help")
            return renderHelp(context, TeeHelp);
        if (argument == "-a" || argument == "--append")
            mode = core::platform::WriteMode::Append;
        else
            files.emplace_back(argument);
    }

    auto streams = std::vector<std::unique_ptr<std::ostream>> {};
    for (auto const& file: files)
    {
        auto stream = context.files.openWrite(core::platform::resolveDevicePath(file), mode);
        if (!stream)
        {
            context.error(std::format("tee: {}: Permission denied", file));
            return 1;
        }
        streams.push_back(std::move(*stream));
    }

    while (true)
    {
        auto const block = context.lines().block();
        if (!block)
            return exitCodeOf(block.error());
        if (!*block)
            return 0;
        for (auto const& stream: streams)
            stream->write((*block)->data(), static_cast<std::streamsize>((*block)->size()));
        if (!context.write(**block))
            return 0;
    }
}

} // namespace endo::commands
