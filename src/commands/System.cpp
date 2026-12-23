// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>
#include <core/platform/PathUtils.hpp>
#include <core/platform/Types.hpp>
#include <core/tui/ClipboardProtocol.hpp>
#include <core/tui/ClipboardWriter.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <exception>
#include <format>
#include <optional>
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
#include <commands/Table.hpp>

namespace endo::commands
{

namespace
{
    constexpr auto CalHelp =
        std::string_view { "# cal\n"
                           "\n"
                           "Display a colorful calendar for a month or year.\n"
                           "\n"
                           "## Usage\n"
                           "\n"
                           "`cal [OPTIONS] [[MONTH] YEAR]`\n"
                           "\n"
                           "With no arguments, shows the current month. Pass `MONTH YEAR` for a\n"
                           "specific month (MONTH is 1-12) or just `YEAR` for the whole year.\n"
                           "\n"
                           "## Options\n"
                           "\n"
                           "| Option | Description |\n"
                           "|--------|-------------|\n"
                           "| `-3`, `--three` | Show previous, current, and next month side-by-side |\n"
                           "| `-y`, `--year` | Show the entire year |\n"
                           "| `-m`, `--monday` | Start the week on Monday (ISO 8601, default) |\n"
                           "| `-s`, `--sunday` | Start the week on Sunday |\n"
                           "| `-n`, `--no-color` | Disable colorized output even on a terminal |\n"
                           "| `-h`, `--help` | Display this help |\n"
                           "\n"
                           "## Colors\n"
                           "\n"
                           "Today's date is highlighted; weekend columns are tinted. Color output\n"
                           "is suppressed automatically when stdout is not a terminal or when the\n"
                           "`NO_COLOR` environment variable is set.\n" };

    constexpr auto DateHelp =
        std::string_view { "# date\n"
                           "\n"
                           "Print or format the current date and time.\n"
                           "\n"
                           "## Usage\n"
                           "\n"
                           "`date [OPTIONS]`\n"
                           "\n"
                           "## Options\n"
                           "\n"
                           "| Option | Description |\n"
                           "|--------|-------------|\n"
                           "| `-u`, `--utc` | Use UTC instead of local time |\n"
                           "| `--epoch` | Print seconds since Unix epoch |\n"
                           "| `--iso` | Print in ISO 8601 format |\n"
                           "| `-f`, `--format FMT` | Use custom format (strftime) |\n"
                           "| `-d`, `--date STRING` | Display given date instead of now |\n"
                           "| `-h`, `--help` | Display this help |\n"
                           "\n"
                           "## Format Specifiers\n"
                           "\n"
                           "| Specifier | Description |\n"
                           "|-----------|-------------|\n"
                           "| `%Y` | Year (4 digits) |\n"
                           "| `%m` | Month (01-12) |\n"
                           "| `%d` | Day of month (01-31) |\n"
                           "| `%H` | Hour (00-23) |\n"
                           "| `%M` | Minute (00-59) |\n"
                           "| `%S` | Second (00-59) |\n"
                           "| `%A` | Full weekday name |\n"
                           "| `%B` | Full month name |\n"
                           "| `%Z` | Timezone abbreviation |\n" };

    constexpr auto HostnameHelp = std::string_view { "# hostname\n"
                                                     "\n"
                                                     "Print the system hostname.\n"
                                                     "\n"
                                                     "## Usage\n"
                                                     "\n"
                                                     "`hostname`\n"
                                                     "\n"
                                                     "## Options\n"
                                                     "\n"
                                                     "| Option | Description |\n"
                                                     "|--------|-------------|\n"
                                                     "| `-h`, `--help` | Display this help |\n" };

    constexpr auto NprocHelp = std::string_view { "# nproc\n"
                                                  "\n"
                                                  "Print the number of available processing units.\n"
                                                  "\n"
                                                  "## Usage\n"
                                                  "\n"
                                                  "`nproc [OPTIONS]`\n"
                                                  "\n"
                                                  "## Options\n"
                                                  "\n"
                                                  "| Option | Description |\n"
                                                  "|--------|-------------|\n"
                                                  "| `--all` | Print the number of installed processors |\n"
                                                  "| `--ignore=N` | Exclude N processing units |\n"
                                                  "| `-h`, `--help` | Display this help |\n" };

    constexpr auto PwdHelp = std::string_view { "# pwd\n"
                                                "\n"
                                                "Print the current working directory.\n"
                                                "\n"
                                                "## Usage\n"
                                                "\n"
                                                "`pwd`\n"
                                                "\n"
                                                "## Options\n"
                                                "\n"
                                                "| Option | Description |\n"
                                                "|--------|-------------|\n"
                                                "| `-h`, `--help` | Display this help |\n" };

    constexpr auto SleepHelp = std::string_view { "# sleep\n"
                                                  "\n"
                                                  "Pause for NUMBER seconds.\n"
                                                  "\n"
                                                  "## Usage\n"
                                                  "\n"
                                                  "`sleep NUMBER[SUFFIX]...`\n"
                                                  "\n"
                                                  "## Suffixes\n"
                                                  "\n"
                                                  "| Suffix | Meaning |\n"
                                                  "|--------|----------|\n"
                                                  "| `s` | Seconds (default) |\n"
                                                  "| `m` | Minutes |\n"
                                                  "| `h` | Hours |\n"
                                                  "| `d` | Days |\n"
                                                  "\n"
                                                  "Multiple arguments are summed together.\n"
                                                  "NUMBER may be an integer or floating-point number.\n" };

    constexpr auto UnameHelp = std::string_view { "# uname\n"
                                                  "\n"
                                                  "Print system information.\n"
                                                  "\n"
                                                  "## Usage\n"
                                                  "\n"
                                                  "`uname [OPTIONS]`\n"
                                                  "\n"
                                                  "## Options\n"
                                                  "\n"
                                                  "| Option | Description |\n"
                                                  "|--------|-------------|\n"
                                                  "| `-s` | Print kernel name |\n"
                                                  "| `-n` | Print network node hostname |\n"
                                                  "| `-r` | Print kernel release |\n"
                                                  "| `-m` | Print machine hardware name |\n"
                                                  "| `-a` | Print all information |\n"
                                                  "| `--help` | Display this help |\n" };

    constexpr auto WhoamiHelp = std::string_view { "# whoami\n"
                                                   "\n"
                                                   "Print the current username.\n"
                                                   "\n"
                                                   "## Usage\n"
                                                   "\n"
                                                   "`whoami`\n"
                                                   "\n"
                                                   "## Options\n"
                                                   "\n"
                                                   "| Option | Description |\n"
                                                   "|--------|-------------|\n"
                                                   "| `-h`, `--help` | Display this help |\n" };

    /// Writes one line.
    /// @return The exit code, always 0.
    [[nodiscard]] int writeLine(Context& context, std::string_view line)
    {
        std::ignore = context.write(std::format("{}\n", line));
        return 0;
    }

    /// Reports an error.
    /// @return The exit code, always 1.
    [[nodiscard]] int fail(Context& context, std::string_view message)
    {
        context.error(message);
        return 1;
    }
} // namespace

// ---------------------------------------------------------------------------
// whoami, hostname, pwd, nproc, uname
// ---------------------------------------------------------------------------

int runWhoami(Context& context, std::span<std::string const> arguments)
{
    if (!operandsUnlessHelp(arguments))
        return renderHelp(context, WhoamiHelp);
    auto const name = context.system.userName();
    return name ? writeLine(context, *name) : fail(context, "whoami: cannot determine username");
}

int runHostname(Context& context, std::span<std::string const> arguments)
{
    if (!operandsUnlessHelp(arguments))
        return renderHelp(context, HostnameHelp);
    auto const name = context.system.hostName();
    return name ? writeLine(context, *name) : fail(context, "hostname: cannot determine hostname");
}

int runPwd(Context& context, std::span<std::string const> arguments)
{
    if (!operandsUnlessHelp(arguments))
        return renderHelp(context, PwdHelp);
    return writeLine(context, core::platform::normalizePath(context.workingDirectory.currentDirectory()));
}

int runNproc(Context& context, std::span<std::string const> arguments)
{
    constexpr auto IgnoreOption = std::string_view { "--ignore=" };

    auto ignored = 0U;
    for (auto const& argument: arguments.subspan(1))
    {
        if (argument == "-h" || argument == "--help")
            return renderHelp(context, NprocHelp);
        if (argument == "--all")
            continue;
        if (!argument.starts_with(IgnoreOption))
            return fail(context, std::format("nproc: unrecognized option: '{}'", argument));
        auto const number = std::string_view { argument }.substr(IgnoreOption.size());
        if (std::from_chars(number.data(), number.data() + number.size(), ignored).ec != std::errc {})
            return fail(context, std::format("nproc: invalid number: '{}'", number));
    }
    auto const count = context.system.processorCount();
    return writeLine(context, std::to_string(count > ignored ? count - ignored : 1));
}

int runUname(Context& context, std::span<std::string const> arguments)
{
    /// A part of the output, in the order in which they appear.
    struct Part
    {
        char option = '\0';
        std::string platform::SystemNames::* text = nullptr;
    };

    static constexpr auto Parts = std::to_array<Part>({
        { .option = 's', .text = &platform::SystemNames::system },
        { .option = 'n', .text = &platform::SystemNames::node },
        { .option = 'r', .text = &platform::SystemNames::release },
        { .option = 'm', .text = &platform::SystemNames::machine },
    });

    auto wanted = std::string {};
    for (auto const& argument: arguments.subspan(1))
    {
        if (argument == "--help")
            return renderHelp(context, UnameHelp);
        if (!isShortOptions(argument))
            return fail(context, std::format("uname: extra operand '{}'", argument));
        for (auto const option: std::string_view { argument }.substr(1))
        {
            if (option != 'a' && !std::ranges::contains(std::span { Parts }, option, &Part::option))
                return fail(context, std::format("uname: invalid option -- '{}'", option));
            wanted += option;
        }
    }
    if (wanted.empty())
        wanted = "s";

    auto const names = context.system.names();
    if (!names)
        return fail(context, "uname: cannot get system information");
    auto output = std::string {};
    for (auto const& [option, text]: Parts)
    {
        if (!wanted.contains('a') && !wanted.contains(option))
            continue;
        if (!output.empty())
            output += ' ';
        output += (*names).*text;
    }
    return writeLine(context, output);
}

// ---------------------------------------------------------------------------
// sleep
// ---------------------------------------------------------------------------

namespace
{
    /// Reads a number of seconds, minutes, hours or days such as `1.5m`.
    /// @return The seconds, or nothing if it is no such number.
    [[nodiscard]] std::optional<double> parseSeconds(std::string const& text)
    {
        struct Unit
        {
            std::string_view letters;
            double seconds = 0;
        };

        static constexpr auto Units = std::to_array<Unit>({
            { .letters = "sS", .seconds = 1 },
            { .letters = "mM", .seconds = 60 },
            { .letters = "hH", .seconds = 3600 },
            { .letters = "dD", .seconds = 86400 },
        });

        auto const units = std::span { Units };
        auto const unit = std::ranges::find_if(
            units, [&text](Unit const& each) { return each.letters.contains(text.back()); });
        auto const number = unit == units.end() ? text : text.substr(0, text.size() - 1);
        try
        {
            auto length = std::size_t { 0 };
            auto const value = std::stod(number, &length);
            if (length != number.size() || value < 0)
                return std::nullopt;
            return unit == units.end() ? value : value * unit->seconds;
        }
        catch (std::exception const&)
        {
            return std::nullopt;
        }
    }
} // namespace

int runSleep(Context& context, std::span<std::string const> arguments)
{
    using Clock = std::chrono::steady_clock;

    auto const operands = operandsUnlessHelp(arguments);
    if (!operands)
        return renderHelp(context, SleepHelp);
    if (operands->empty())
        return fail(context, "sleep: missing operand");

    auto total = std::chrono::duration<double> { 0 };
    for (auto const& operand: *operands)
    {
        if (operand.empty())
            continue;
        auto const seconds = parseSeconds(operand);
        if (!seconds)
            return fail(context, std::format("sleep: invalid time interval '{}'", operand));
        total += std::chrono::duration<double> { *seconds };
    }

    constexpr auto StopInterval = std::chrono::duration<double> { 0.1 };
    auto const deadline = Clock::now() + total;
    for (auto left = total; left.count() > 0; left = deadline - Clock::now())
    {
        if (context.stop())
            return StoppedExitCode;
        std::this_thread::sleep_for(std::min(left, StopInterval));
    }
    return 0;
}

// ---------------------------------------------------------------------------
// date
// ---------------------------------------------------------------------------

namespace
{
    /// Writes a time with the conversions of strftime().
    [[nodiscard]] std::string formatTime(std::tm const& time, std::string const& format)
    {
        auto buffer = std::array<char, 256> {};
        auto const length = std::strftime(buffer.data(), buffer.size(), format.c_str(), &time);
        return { buffer.data(), length };
    }
} // namespace

int runDate(Context& context, std::span<std::string const> arguments)
{
    auto isUtc = false;
    auto isEpoch = false;
    auto isIso = false;
    auto format = std::string {};
    auto date = std::string {};

    auto rest = arguments.subspan(1);
    while (!rest.empty())
    {
        auto const argument = takeNext(rest);
        if (argument == "-h" || argument == "--help")
            return renderHelp(context, DateHelp);
        if (argument == "-u" || argument == "--utc")
        {
            isUtc = true;
        }
        else if (argument == "--epoch")
        {
            isEpoch = true;
        }
        else if (argument == "--iso")
        {
            isIso = true;
        }
        else if (argument.starts_with('+'))
        {
            format = argument.substr(1);
        }
        else if (argument == "-f" || argument == "--format")
        {
            if (rest.empty())
                return fail(context, "date: --format requires an argument");
            format = takeNext(rest);
        }
        else if (argument == "-d" || argument == "--date")
        {
            if (rest.empty())
                return fail(context, "date: --date requires an argument");
            date = takeNext(rest);
        }
        else
        {
            return fail(context, std::format("date: unrecognized option '{}'", argument));
        }
    }

    auto time = std::chrono::system_clock::to_time_t(context.system.now());
    if (!date.empty())
    {
        if (!date.starts_with('@'))
            return fail(context, std::format("date: unsupported date string '{}' (use @EPOCH)", date));
        auto seconds = 0LL;
        auto const* const end = date.data() + date.size();
        auto const [stoppedAt, error] = std::from_chars(date.data() + 1, end, seconds);
        if (error != std::errc {} || stoppedAt != end)
            return fail(context, std::format("date: invalid date '{}'", date));
        time = static_cast<std::time_t>(seconds);
        // A given date is always shown in the format, whatever other options ask for.
        isEpoch = false;
        isIso = false;
    }

    if (isEpoch)
        return writeLine(context, std::to_string(time));
    if (isIso)
        format = "%Y-%m-%dT%H:%M:%S%z";
    else if (format.empty())
        format = "%a %b %e %H:%M:%S %Z %Y";
    return writeLine(
        context, formatTime(isUtc ? context.system.utcTime(time) : context.system.localTime(time), format));
}

// ---------------------------------------------------------------------------
// cal
// ---------------------------------------------------------------------------

namespace
{

    /// SGR strings used to style the calendar. Kept as a data table so the render
    /// loop is free of hardcoded escape sequences.
    struct CalSgr
    {
        std::string_view reset;
        std::string_view title;      ///< Month + year header
        std::string_view weekdayRow; ///< Header row of weekday abbreviations
        std::string_view weekend;    ///< Foreground color for Sat/Sun cells
        std::string_view today;      ///< Highlight for the current day
    };

    constexpr CalSgr CalStyled = {
        .reset = "\x1b[0m",
        .title = "\x1b[1;38;5;220m", // bold gold
        .weekdayRow = "\x1b[1;2m",
        .weekend = "\x1b[38;5;39m",    // cyan
        .today = "\x1b[1;7;38;5;226m", // bold + reverse + yellow
    };

    constexpr CalSgr CalPlain = {
        .reset = "",
        .title = "",
        .weekdayRow = "",
        .weekend = "",
        .today = "",
    };

    /// English fallback month names. `std::chrono::format` is locale-aware, but
    /// for wide portability we build the header from a static table.
    constexpr std::array<std::string_view, 12> CalMonthNames = {
        "January", "February", "March",     "April",   "May",      "June",
        "July",    "August",   "September", "October", "November", "December",
    };

    /// Short weekday labels starting with Monday (index 0). Locale-independent.
    constexpr std::array<std::string_view, 7> CalWeekdayShort = {
        "Mo", "Tu", "We", "Th", "Fr", "Sa", "Su",
    };

    /// @brief Returns the zero-based column index (0..6) for a given weekday when
    /// the week starts with @p firstDay.
    constexpr size_t weekdayColumn(std::chrono::weekday wd, std::chrono::weekday firstDay) noexcept
    {
        // std::chrono::weekday::c_encoding(): 0 = Sunday, 1 = Monday, ..., 6 = Saturday.
        auto const day = static_cast<int>(wd.c_encoding());
        auto const first = static_cast<int>(firstDay.c_encoding());
        return static_cast<size_t>((day - first + 7) % 7);
    }

    /// @brief Number of days in a calendar month.
    constexpr unsigned daysInMonth(std::chrono::year_month const& ym) noexcept
    {
        auto const last =
            std::chrono::year_month_day_last { ym.year(), std::chrono::month_day_last { ym.month() } };
        return last.day().operator unsigned int();
    }

    struct CalStyle
    {
        bool useColor = true;
        bool startMonday = true;
    };

    constexpr size_t CalBlockWidth = 20; ///< 7 columns * 2 chars + 6 gutters = 20.

    /// Centers @p text within @p width, padding with spaces.
    std::string centerText(std::string_view text, size_t width)
    {
        if (text.size() >= width)
            return std::string(text);
        auto const pad = width - text.size();
        auto const left = pad / 2;
        auto const right = pad - left;
        return std::string(left, ' ') + std::string(text) + std::string(right, ' ');
    }

    /// Renders one month as a list of 8 equally-wide lines (title, weekday row,
    /// and up to 6 week rows). Later callers compose these blocks horizontally.
    std::vector<std::string> renderCalMonthBlock(std::chrono::year_month ym,
                                                 std::chrono::year_month_day today,
                                                 CalStyle const& style)
    {
        auto const& sgr = style.useColor ? CalStyled : CalPlain;
        auto const firstDay = style.startMonday ? std::chrono::Monday : std::chrono::Sunday;

        std::vector<std::string> lines;
        lines.reserve(8);

        // Title: "April 2026"
        auto const monthIdx = static_cast<unsigned>(ym.month()) - 1u;
        auto const titleText = std::format("{} {}", CalMonthNames.at(monthIdx), static_cast<int>(ym.year()));
        lines.push_back(std::format("{}{}{}", sgr.title, centerText(titleText, CalBlockWidth), sgr.reset));

        // Weekday header row (e.g., "Mo Tu We Th Fr Sa Su").
        std::string header;
        header.reserve(CalBlockWidth + 16);
        header += sgr.weekdayRow;
        for (auto const col: std::views::iota(0uz, 7uz))
        {
            if (col > 0)
                header += ' ';
            auto const wd = firstDay + std::chrono::days { static_cast<int>(col) };
            auto const labelIdx = (static_cast<int>(wd.c_encoding()) + 6) % 7; // Mon=0..Sun=6
            auto const isWeekend = wd == std::chrono::Saturday || wd == std::chrono::Sunday;
            if (isWeekend && style.useColor)
            {
                header += sgr.reset;
                header += sgr.weekend;
                header += CalWeekdayShort.at(static_cast<size_t>(labelIdx));
                header += sgr.reset;
                header += sgr.weekdayRow;
            }
            else
            {
                header += CalWeekdayShort.at(static_cast<size_t>(labelIdx));
            }
        }
        header += sgr.reset;
        lines.push_back(std::move(header));

        // Compute the starting column of day-1 and fill six week rows.
        auto const first = std::chrono::year_month_day { ym.year(), ym.month(), std::chrono::day { 1 } };
        auto const firstWd = std::chrono::weekday { std::chrono::sys_days { first } };
        auto const startCol = weekdayColumn(firstWd, firstDay);
        auto const totalDays = daysInMonth(ym);

        // Each empty cell contributes exactly 2 chars and each separator contributes
        // 1 char, so an all-empty row already has the correct calBlockWidth width.
        unsigned dayNum = 1;
        for (auto const week: std::views::iota(0, 6))
        {
            std::string row;
            row.reserve(CalBlockWidth + 64);
            for (auto const col: std::views::iota(0uz, 7uz))
            {
                if (col > 0)
                    row += ' ';
                auto const cellIndex = static_cast<size_t>(week * 7) + col;
                if (cellIndex < startCol || dayNum > totalDays)
                {
                    row += "  ";
                    continue;
                }

                auto const wd = firstDay + std::chrono::days { static_cast<int>(col) };
                auto const isWeekend = wd == std::chrono::Saturday || wd == std::chrono::Sunday;
                auto const cellDate =
                    std::chrono::year_month_day { ym.year(), ym.month(), std::chrono::day { dayNum } };
                auto const isToday = cellDate == today;

                auto const cell = std::format("{:2}", dayNum);
                if (style.useColor && isToday)
                {
                    row += sgr.today;
                    row += cell;
                    row += sgr.reset;
                }
                else if (style.useColor && isWeekend)
                {
                    row += sgr.weekend;
                    row += cell;
                    row += sgr.reset;
                }
                else
                {
                    row += cell;
                }

                ++dayNum;
            }
            lines.push_back(std::move(row));
            if (dayNum > totalDays)
                break;
        }
        // Ensure we always have 8 lines so horizontal composition aligns cleanly.
        while (lines.size() < 8)
            lines.emplace_back(CalBlockWidth, ' ');
        return lines;
    }

    /// Joins a row of month blocks side-by-side with a two-space gutter.
    std::string joinCalBlocksHorizontally(std::span<std::vector<std::string> const> blocks)
    {
        if (blocks.empty())
            return {};
        constexpr std::string_view Gutter = "  ";
        std::string out;
        size_t const rows = blocks.front().size();
        for (auto const row: std::views::iota(0uz, rows))
        {
            for (auto const bi: std::views::iota(0uz, blocks.size()))
            {
                if (bi > 0)
                    out += Gutter;
                out += blocks[bi].at(row);
            }
            out += '\n';
        }
        return out;
    }
} // namespace

int runCal(Context& context, std::span<std::string const> arguments)
{
    auto threeMonths = false;
    auto wholeYear = false;
    auto startMonday = true;
    auto noColor = false;
    auto operands = std::vector<std::string> {};
    for (auto const& argument: arguments.subspan(1))
    {
        if (argument == "-h" || argument == "--help")
            return renderHelp(context, CalHelp);
        if (argument == "-3" || argument == "--three")
            threeMonths = true;
        else if (argument == "-y" || argument == "--year")
            wholeYear = true;
        else if (argument == "-m" || argument == "--monday")
            startMonday = true;
        else if (argument == "-s" || argument == "--sunday")
            startMonday = false;
        else if (argument == "-n" || argument == "--no-color")
            noColor = true;
        else if (argument.starts_with('-') && argument != "-")
            return fail(context, std::format("cal: unrecognized option '{}'", argument));
        else
            operands.push_back(argument);
    }
    if (operands.size() > 2)
        return fail(context, "cal: too many arguments");

    auto const now = context.system.localTime(std::chrono::system_clock::to_time_t(context.system.now()));
    auto const today = std::chrono::year_month_day {
        std::chrono::year { now.tm_year + 1900 },
        std::chrono::month { static_cast<unsigned>(now.tm_mon + 1) },
        std::chrono::day { static_cast<unsigned>(now.tm_mday) },
    };

    // A month and a year, or only a year, which is shown as a whole then.
    auto year = today.year();
    auto month = today.month();
    if (operands.size() == 2)
    {
        auto const number = parseNumber(operands.front());
        if (!number || *number < 1 || *number > 12)
            return fail(context, std::format("cal: invalid month '{}' (expected 1-12)", operands.front()));
        month = std::chrono::month { static_cast<unsigned>(*number) };
    }
    if (!operands.empty())
    {
        auto const number = parseNumber(operands.back());
        if (!number || *number < 1 || *number > 9999)
            return fail(context, std::format("cal: invalid year '{}'", operands.back()));
        year = std::chrono::year { *number };
        wholeYear = wholeYear || operands.size() == 1;
    }

    auto const useColor = !noColor && core::platform::isTerminal(context.output)
                          && context.environment.get("NO_COLOR").value_or("").empty();
    auto const style = CalStyle { .useColor = useColor, .startMonday = startMonday };

    // Writes months side by side.
    auto const renderRow = [&](std::chrono::year_month first, int count) {
        auto blocks = std::vector<std::vector<std::string>> {};
        for (auto const offset: std::views::iota(0, count))
            blocks.push_back(renderCalMonthBlock(first + std::chrono::months { offset }, today, style));
        return joinCalBlocksHorizontally(blocks);
    };

    auto output = std::string {};
    if (wholeYear)
    {
        auto const& sgr = useColor ? CalStyled : CalPlain;
        output += std::format(
            "{}{:^{}}{}\n\n", sgr.title, static_cast<int>(year), (CalBlockWidth * 3) + 4, sgr.reset);
        for (auto const quarter: std::views::iota(0U, 4U))
            output += renderRow(year / std::chrono::month { (quarter * 3) + 1 }, 3) + "\n";
    }
    else if (threeMonths)
    {
        output = renderRow((year / month) - std::chrono::months { 1 }, 3);
    }
    else
    {
        output = renderRow(year / month, 1);
    }
    std::ignore = context.write(output);
    return 0;
}

// ---------------------------------------------------------------------------
// clip
// ---------------------------------------------------------------------------

namespace
{
    /// The most `clip` reads from standard input: the least an OSC 5522 terminal must accept.
    constexpr auto MaxClipboardPayload = std::size_t { 64 } * 1024 * 1024;
} // namespace

int runClip(Context& context, std::span<std::string const> arguments)
{
    auto const& description = *findCommand(arguments.front());
    auto const parsed = parseInlineArgs(arguments, description.options);
    if (parsed.helpRequested)
        return renderHelp(context, generateInlineHelp(description));

    auto const failWith = [&context](core::tui::ClipboardWriteError error) {
        return fail(context, std::format("clip: {}", core::tui::describe(error)));
    };

    // Arguments are text, joined like echo's but without its newline; without any, the input is
    // copied byte for byte.
    auto payload = std::string {};
    if (!parsed.positionalArgs.empty())
    {
        payload = core::joinHumanReadable(parsed.positionalArgs, " ");
    }
    else
    {
        auto input = context.lines().all(MaxClipboardPayload);
        if (!input)
            return exitCodeOf(input.error());
        if (input->size() > MaxClipboardPayload)
            return failWith(core::tui::ClipboardWriteError::TooLarge);
        payload = std::move(*input);
    }

    auto const copied = context.clipboard.write(payload,
                                                parsed.getFlagValue("-t").value_or("text/plain"),
                                                parsed.hasFlag("-p") ? core::tui::ClipboardTarget::Primary
                                                                     : core::tui::ClipboardTarget::Clipboard);
    return copied ? 0 : failWith(copied.error());
}

} // namespace endo::commands
