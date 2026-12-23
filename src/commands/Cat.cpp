// SPDX-License-Identifier: Apache-2.0
#include <core/platform/PathUtils.hpp>
#include <core/platform/PlatformError.hpp>
#include <core/platform/Types.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>
#include <core/tui/ImageLoader.hpp>
#include <core/tui/Sixel.hpp>
#include <core/tui/Theme.hpp>

#include <algorithm>
#include <array>
#include <concepts>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <fcntl.h>

#include <commands/CatRenderMode.hpp>
#include <commands/Commands.hpp>
#include <commands/InlineArgParser.hpp>
#include <commands/Rendering.hpp>

namespace endo::commands
{

namespace
{
    constexpr auto CatHelp =
        std::string_view { "# cat\n"
                           "\n"
                           "Concatenate FILE(s) to standard output.\n"
                           "\n"
                           "## Usage\n"
                           "\n"
                           "`cat [OPTION]... [FILE]...`\n"
                           "\n"
                           "With no FILE, or when FILE is `-`, read standard input.\n"
                           "\n"
                           "## Options\n"
                           "\n"
                           "| Option | Description |\n"
                           "|--------|-------------|\n"
                           "| `-n`, `--number` | Number all output lines |\n"
                           "| `-b`, `--number-nonblank` | Number non-blank output lines (overrides `-n`) |\n"
                           "| `-s`, `--squeeze-blank` | Suppress repeated empty output lines |\n"
                           "| `-E`, `--show-ends` | Display `$` at end of each line |\n"
                           "| `-T`, `--show-tabs` | Display TAB characters as `^I` |\n"
                           "| `-A`, `--show-all` | Equivalent to `-ET` |\n"
                           "| `-r`, `--range START..END` | Show only lines in the given range |\n"
                           "| `-c`, `--columns N` | Target image width in terminal columns |\n"
                           "| `-R`, `--rows N` | Target image height in terminal rows |\n"
                           "| `--indent N` | Left margin for rendered markdown, in columns (default 1) |\n"
                           "| `--raw` | Disable all rendering (markdown, images, highlighting) |\n"
                           "| `-h`, `--help` | Display this help |\n"
                           "\n"
                           "## Rendering\n"
                           "\n"
                           "On a terminal, markdown files render as formatted documents: tables get\n"
                           "borders, links become clickable (OSC 8), titles use double-width and\n"
                           "double-height characters, and local images embed as Sixel graphics when the\n"
                           "terminal supports them.\n"
                           "\n"
                           "Rendering is suppressed when the output is redirected or piped, when `--raw`\n"
                           "is given, or when a line-processing flag such as `-n` asks for the source\n"
                           "text. Set `ENDO_SIXEL=0` to disable inline images while keeping the rest.\n" };

    // -----------------------------------------------------------------------
    // Options
    // -----------------------------------------------------------------------

    /// The lines `--range` selects, counted from 1.
    struct LineRange
    {
        std::optional<int> first; ///< Nothing: from the start.
        std::optional<int> last;  ///< Nothing: to the end.
    };

    /// What `cat` was asked to do.
    struct CatOptions
    {
        bool help = false;                  ///< Show help.
        bool numberLines = false;           ///< Number all lines.
        bool numberNonBlank = false;        ///< Number only lines that are not blank.
        bool squeezeBlank = false;          ///< Output only one of several blank lines.
        bool showEnds = false;              ///< Put a `$` at the end of each line.
        bool showTabs = false;              ///< Show tabs as `^I`.
        bool raw = false;                   ///< Render nothing.
        std::optional<LineRange> range;     ///< Only these lines.
        std::optional<int> columns;         ///< Width of pictures.
        std::optional<int> rows;            ///< Height of pictures.
        int indent = DefaultMarkdownIndent; ///< Left margin of markdown.
        std::vector<std::string> files;     ///< The files to output.

        /// @return Whether an option asks for a view of the text that needs its lines.
        [[nodiscard]] bool needsLines() const noexcept
        {
            return numberLines || numberNonBlank || squeezeBlank || showEnds || showTabs || range.has_value();
        }
    };

    /// An option without a value.
    struct SwitchRow
    {
        char shortName = '\0';                ///< `\0` if there is none.
        std::string_view longName;            ///< With both dashes.
        void (*apply)(CatOptions&) = nullptr; ///< Sets it.
    };

    constexpr auto Switches = std::to_array<SwitchRow>({
        { .shortName = 'n', .longName = "--number", .apply = [](CatOptions& o) { o.numberLines = true; } },
        { .shortName = 'b',
          .longName = "--number-nonblank",
          .apply = [](CatOptions& o) { o.numberNonBlank = true; } },
        { .shortName = 's',
          .longName = "--squeeze-blank",
          .apply = [](CatOptions& o) { o.squeezeBlank = true; } },
        { .shortName = 'E', .longName = "--show-ends", .apply = [](CatOptions& o) { o.showEnds = true; } },
        { .shortName = 'T', .longName = "--show-tabs", .apply = [](CatOptions& o) { o.showTabs = true; } },
        { .shortName = 'A',
          .longName = "--show-all",
          .apply = [](CatOptions& o) { o.showEnds = o.showTabs = true; } },
        { .shortName = 'h', .longName = "--help", .apply = [](CatOptions& o) { o.help = true; } },
        { .shortName = '\0', .longName = "--raw", .apply = [](CatOptions& o) { o.raw = true; } },
    });

    /// What setting an option ends with: what is wrong with the value, if anything.
    using ValueResult = std::expected<void, std::string>;

    /// Reads a number of at least @p minimum.
    [[nodiscard]] std::expected<int, std::string> parseNumberFrom(int minimum, std::string_view text)
    {
        auto const number = parseNumber(text);
        if (!number || *number < minimum)
            return std::unexpected(std::format("invalid value '{}'", text));
        return *number;
    }

    /// Reads one side of a range, which may be missing.
    /// @param name Which side, for messages.
    [[nodiscard]] std::expected<std::optional<int>, std::string> parseRangeSide(std::string_view text,
                                                                                std::string_view name)
    {
        if (text.empty())
            return std::nullopt;
        auto const number = parseNumber(text);
        if (!number)
            return std::unexpected(std::format("invalid {} value '{}'", name, text));
        if (*number < 1)
            return std::unexpected(std::format("{} value must be >= 1", name));
        return number;
    }

    /// Reads `START..END`, `START..` or `..END`.
    [[nodiscard]] std::expected<LineRange, std::string> parseRange(std::string_view text)
    {
        auto const dots = text.find("..");
        if (dots == std::string_view::npos)
            return std::unexpected("invalid range format, expected START..END");
        auto const first = text.substr(0, dots);
        auto const last = text.substr(dots + 2);
        if (first.empty() && last.empty())
            return std::unexpected("empty range, expected at least START or END");

        return parseRangeSide(first, "start").and_then([last](std::optional<int> start) {
            return parseRangeSide(last, "end")
                .and_then([start](std::optional<int> end) -> std::expected<LineRange, std::string> {
                    if (start && end && *start > *end)
                        return std::unexpected(std::format("start ({}) must be <= end ({})", *start, *end));
                    return LineRange { .first = start, .last = end };
                });
        });
    }

    /// An option with a value.
    struct ValueRow
    {
        char shortName = '\0';                                               ///< `\0` if there is none.
        std::string_view longName;                                           ///< With both dashes.
        ValueResult (*apply)(CatOptions&, std::string_view value) = nullptr; ///< Reads the value and sets it.
    };

    constexpr auto ValueOptions = std::to_array<ValueRow>({
        { .shortName = 'c',
          .longName = "--columns",
          .apply = [](CatOptions& o, std::string_view value) -> ValueResult {
              return parseNumberFrom(1, value).transform([&o](int number) { o.columns = number; });
          } },
        { .shortName = 'R',
          .longName = "--rows",
          .apply = [](CatOptions& o, std::string_view value) -> ValueResult {
              return parseNumberFrom(1, value).transform([&o](int number) { o.rows = number; });
          } },
        { .shortName = '\0',
          .longName = "--indent",
          .apply = [](CatOptions& o, std::string_view value) -> ValueResult {
              return parseNumberFrom(0, value).transform([&o](int number) { o.indent = number; });
          } },
        { .shortName = 'r',
          .longName = "--range",
          .apply = [](CatOptions& o, std::string_view value) -> ValueResult {
              return parseRange(value).transform([&o](LineRange range) { o.range = range; });
          } },
    });

    /// Whether @p argument was an option.
    enum class Recognized : std::uint8_t
    {
        No,
        Yes,
    };

    /// Reads the arguments of `cat`. All errors are texts for the user without `cat: ` in front.
    class CatArguments
    {
      public:
        /// @param arguments The arguments after the command's name.
        explicit CatArguments(std::span<std::string const> arguments) noexcept: _rest { arguments } {}

        /// @return The options, or what is wrong with them.
        [[nodiscard]] std::expected<CatOptions, std::string> parse()
        {
            while (!_rest.empty())
            {
                auto const& argument = _rest.front();
                _rest = _rest.subspan(1);
                if (argument == "--")
                {
                    _options.files.insert(_options.files.end(), _rest.begin(), _rest.end());
                    break;
                }
                auto const recognized = argument.starts_with("--")
                                            ? parseLong(argument)
                                            : parseShort(std::string_view { argument });
                if (!recognized)
                    return std::unexpected(recognized.error());
                if (*recognized == Recognized::No)
                    _options.files.push_back(argument);
            }
            // -b overrides -n
            if (_options.numberNonBlank)
                _options.numberLines = false;
            return std::move(_options);
        }

      private:
        [[nodiscard]] std::expected<Recognized, std::string> parseLong(std::string_view argument)
        {
            auto const switches = std::span { Switches };
            if (auto const row = std::ranges::find(switches, argument, &SwitchRow::longName);
                row != switches.end())
            {
                row->apply(_options);
                return Recognized::Yes;
            }

            auto const equals = std::min(argument.find('='), argument.size());
            auto const name = argument.substr(0, equals);
            auto const values = std::span { ValueOptions };
            auto const row = std::ranges::find(values, name, &ValueRow::longName);
            if (row == values.end())
                return Recognized::No;
            if (equals < argument.size())
                return apply(*row, name, argument.substr(equals + 1));
            return applyNext(*row, name);
        }

        [[nodiscard]] std::expected<Recognized, std::string> parseShort(std::string_view argument)
        {
            if (!argument.starts_with('-') || argument.size() < 2)
                return Recognized::No;
            auto const switches = std::span { Switches };
            auto const values = std::span { ValueOptions };
            auto letters = argument.substr(1);
            while (!letters.empty())
            {
                auto const letter = letters.front();
                letters.remove_prefix(1);
                if (auto const row = std::ranges::find(switches, letter, &SwitchRow::shortName);
                    row != switches.end())
                {
                    row->apply(_options);
                    continue;
                }
                auto const row = std::ranges::find(values, letter, &ValueRow::shortName);
                // Options before an unknown one count, although the argument is a file then.
                if (row == values.end())
                    return Recognized::No;
                auto const name = std::string { '-', letter };
                if (!letters.empty())
                    return std::unexpected(
                        std::format("{} must be last in combined flags (takes an argument)", name));
                return applyNext(*row, name);
            }
            return Recognized::Yes;
        }

        /// Sets an option to the next argument.
        [[nodiscard]] std::expected<Recognized, std::string> applyNext(ValueRow const& row,
                                                                       std::string_view name)
        {
            if (_rest.empty())
                return std::unexpected(std::format("{} requires a value", name));
            auto const& value = _rest.front();
            _rest = _rest.subspan(1);
            return apply(row, name, value);
        }

        [[nodiscard]] std::expected<Recognized, std::string> apply(ValueRow const& row,
                                                                   std::string_view name,
                                                                   std::string_view value)
        {
            return row.apply(_options, value)
                .transform([] { return Recognized::Yes; })
                .transform_error(
                    [name](std::string const& error) { return std::format("{}: {}", name, error); });
        }

        std::span<std::string const> _rest;
        CatOptions _options;
    };

    // -----------------------------------------------------------------------
    // Output
    // -----------------------------------------------------------------------

    /// Replaces all tabs by `^I`.
    [[nodiscard]] std::string withVisibleTabs(std::string_view text)
    {
        auto result = std::string {};
        for (auto const character: text)
        {
            if (character == '\t')
                result += "^I";
            else
                result += character;
        }
        return result;
    }

    /// Outputs lines the way the options want them. Line numbers go on from file to file.
    class LinePrinter
    {
      public:
        LinePrinter(Context& context, CatOptions const& options) noexcept:
            _context { &context }, _options { &options }
        {
        }

        /// Outputs all lines of a file, or those in the range.
        /// @param reader The file.
        /// @param language What to highlight it as.
        /// @return The exit code. It is 0 as well if nobody reads the output any more.
        [[nodiscard]] int print(LineReader& reader, core::tui::LanguageId language)
        {
            auto highlighting = core::tui::HighlightState::Normal;
            auto number = 0; // within the file
            while (true)
            {
                auto const line = reader.line();
                if (!line)
                    return exitCodeOf(line.error());
                if (!*line)
                    return 0;

                ++number;
                auto const [text, end] = **line;
                auto const isBlank = text.empty();
                if (end == LineEnd::LineBreak)
                {
                    auto const wasBlank = std::exchange(_lastWasBlank, isBlank);
                    if (_options->squeezeBlank && isBlank && wasBlank)
                        continue;
                }
                if (auto const& range = _options->range)
                {
                    if (range->last && number > *range->last)
                        return 0;
                    if (range->first && number < *range->first)
                        continue;
                }

                auto shown = std::string {};
                if (language != core::tui::LanguageId::None && !isBlank)
                {
                    auto const [highlights, next] =
                        _context->highlighters.highlightLine(text, language, highlighting);
                    highlighting = next;
                    shown =
                        core::tui::renderHighlightedLineToString(text, highlights, core::tui::currentTheme());
                }
                else
                {
                    shown = text;
                }
                if (_options->showTabs)
                    shown = withVisibleTabs(shown);
                if (_options->numberLines || (_options->numberNonBlank && !isBlank))
                    shown.insert(0, std::format("{:>6}\t", _options->range ? number : _nextNumber++));
                if (end == LineEnd::LineBreak)
                    shown += _options->showEnds ? "$\n" : "\n";
                if (!_context->write(shown))
                    return 0;
            }
        }

      private:
        Context* _context;
        CatOptions const* _options;
        int _nextNumber = 1;
        bool _lastWasBlank = false;
    };

    /// Outputs a file as it is.
    /// @return The exit code. It is 0 as well if nobody reads the output any more.
    [[nodiscard]] int copyAll(Context& context, LineReader& reader)
    {
        while (true)
        {
            auto const block = reader.block();
            if (!block)
                return exitCodeOf(block.error());
            if (!*block || !context.write(**block))
                return 0;
        }
    }

    /// Outputs a picture as Sixel graphics.
    /// @param path The file, which is a picture.
    /// @return What went wrong, if anything.
    [[nodiscard]] std::expected<void, std::string> showPicture(Context& context,
                                                               CatOptions const& options,
                                                               std::filesystem::path const& path)
    {
        // Through the injected file system: loadImage() would read the host's disk. And with openRead()
        // rather than readFile(), so that errors read as they do for a text file.
        auto const stream = context.files.openRead(path);
        if (!stream)
            return std::unexpected(stream.error());
        auto buffer = std::ostringstream {};
        buffer << (*stream)->rdbuf();
        auto const bytes = std::move(buffer).str();
        auto picture = core::tui::loadImageFromMemory(
            std::span { reinterpret_cast<std::uint8_t const*>(bytes.data()), bytes.size() });
        if (!picture)
            return std::unexpected(picture.error());

        // Sizes of a terminal that does not tell its own.
        constexpr auto FallbackColumns = 80;
        constexpr auto FallbackRows = 25;
        constexpr auto FallbackCellWidth = 8;
        constexpr auto FallbackCellHeight = 16;

        auto const& terminal = context.terminal;
        auto const columns = terminal.columns > 0 ? terminal.columns : FallbackColumns;
        auto const rows = terminal.rows > 0 ? terminal.rows : FallbackRows;
        auto const cellWidth =
            terminal.widthInPixels > 0 ? terminal.widthInPixels / columns : FallbackCellWidth;
        auto const cellHeight =
            terminal.heightInPixels > 0 ? terminal.heightInPixels / rows : FallbackCellHeight;

        // 0 follows from the other side.
        auto width = options.columns.value_or(0) * cellWidth;
        auto const height = options.rows.value_or(0) * cellHeight;
        if (!options.columns && !options.rows && picture->width > columns * cellWidth)
            width = columns * cellWidth;
        if ((width > 0 || height > 0) && (width != picture->width || height != picture->height))
        {
            auto resized = core::tui::resizeImage(*picture, width, height);
            if (!resized)
                return std::unexpected(resized.error());
            picture = std::move(resized);
        }

        auto const sixel = core::tui::encodeSixel(core::tui::ImageData { .pixels = picture->pixels,
                                                                         .width = picture->width,
                                                                         .height = picture->height },
                                                  256);
        if (!sixel)
            return std::unexpected(std::format("sixel encode failed: {}", sixel.error()));
        std::ignore = context.write(std::format("\033P0;1q{}\033\\\n", *sixel));
        return {};
    }

    /// Opens a file and hands it to @p show.
    /// @param file The file as the user named it.
    /// @param path The file to open.
    /// @param show Gets the reader and returns an exit code.
    /// @return What @p show returned, or why the file cannot be read.
    [[nodiscard]] std::expected<int, std::string> withFile(Context& context,
                                                           std::string const& file,
                                                           std::filesystem::path const& path,
                                                           std::invocable<LineReader&> auto const& show)
    {
        // A directory has to be rejected before the open, not after: opening one
        // succeeds on some platforms and then reads as nothing at all.
        if (context.files.isDirectory(path))
            return std::unexpected("Is a directory");

        if (context.files.isRegularFile(path))
        {
            auto const stream = context.files.openRead(path);
            if (!stream)
                return std::unexpected(stream.error());
            auto reader = LineReader { **stream, context.stop };
            return show(reader);
        }

        // A path that resolveDevicePath() rewrote is a device by construction ("/dev/null" becomes "NUL" on
        // Windows), which the file system abstraction does not model and cannot be asked about. Any other
        // path must not be opened if the file system does not have it: that would read the host's disk
        // instead.
        if (path == std::filesystem::path(file) && !context.files.exists(path))
            return std::unexpected("No such file or directory");

        // A FIFO, a character device or a process substitution (`cat <(...)`) is not always ready. Only a
        // handle can be waited for in a way that Ctrl-C interrupts.
        auto const handle = context.processes.openFile(path, O_RDONLY);
        if (!handle)
            return std::unexpected(std::string { toString(handle.error()) });
        auto reader = LineReader { *handle, context.stop };
        auto const exitCode = show(reader);
        context.processes.closeHandle(*handle);
        return exitCode;
    }
} // namespace

int runCat(Context& context, std::span<std::string const> arguments)
{
    auto parsed = CatArguments { arguments.subspan(1) }.parse();
    if (!parsed)
    {
        context.error(std::format("cat: {}", parsed.error()));
        return 1;
    }
    auto& options = *parsed;
    if (options.help)
        return renderHelp(context, CatHelp);
    if (options.files.empty())
        options.files.emplace_back("-");

    auto const outputIsTerminal = core::platform::isTerminal(context.output);
    auto printer = LinePrinter { context, options };
    auto const copy = [&](LineReader& reader) {
        return options.needsLines() ? printer.print(reader, core::tui::LanguageId::None)
                                    : copyAll(context, reader);
    };

    auto allShown = true;
    auto const fail = [&](std::string_view file, std::string_view reason) {
        context.error(std::format("cat: {}: {}", file, reason));
        allShown = false;
    };

    for (auto const& file: options.files)
    {
        if (context.written != platform::WriteResult::Complete)
            break;
        if (file == "-")
        {
            if (auto const exitCode = copy(context.lines()); exitCode != 0)
                return exitCode;
            continue;
        }

        auto const language = context.highlighters.detectFromPath(file);
        auto const mode = chooseCatRenderMode(
            { .rawMode = options.raw,
              .outputIsTty = outputIsTerminal,
              .hasProcessingFlags = options.needsLines(),
              .isImageExt = core::tui::isImageExtension(std::filesystem::path(file).extension().string()),
              .forceImage = options.columns.has_value() || options.rows.has_value(),
              .language = language });

        // Resolved once, and everything below asks about the same path: on Windows "/dev/null" resolves to
        // "NUL", and the spelling of the user would describe a path that was never opened.
        auto const path = core::platform::resolveDevicePath(file);

        if (mode == CatRenderMode::SixelImage)
        {
            if (auto const shown = showPicture(context, options, path); !shown)
                fail(file, shown.error());
            continue;
        }

        // Shows a text on a terminal. That takes all of it: a binary file must not show at all.
        auto const render = [&](LineReader& reader) {
            auto const text = reader.all();
            if (!text)
                return exitCodeOf(text.error());
            if (text->contains('\0'))
            {
                fail(file, "binary file (use --raw to force output)");
                return 0;
            }
            if (mode == CatRenderMode::Markdown)
            {
                renderDocument(context, *text, std::filesystem::path(file).parent_path(), options.indent);
                return 0;
            }
            auto stream = std::istringstream { *text };
            auto lines = LineReader { stream, context.stop };
            return printer.print(lines, language);
        };

        auto const exitCode = withFile(context, file, path, [&](LineReader& reader) {
            return outputIsTerminal && !options.raw ? render(reader) : copy(reader);
        });
        if (!exitCode)
            fail(file, exitCode.error());
        else if (*exitCode != 0)
            return *exitCode;
    }
    return allShown ? 0 : 1;
}

} // namespace endo::commands
