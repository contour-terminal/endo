// SPDX-License-Identifier: Apache-2.0
#include "CheckCommand.hpp"
#include <shell/output/FileTypeStyle.hpp>

#include <core/tui/Theme.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <ostream>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include <frontend/Diagnostic.hpp>
#include <frontend/check/Checker.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/NotChecked.hpp>
#include <frontend/check/NotLowered.hpp>
#include <nlohmann/json.hpp>
#include <typedtree/Text.hpp>
#include <typedtree/Tree.hpp>

namespace endo::check
{

using core::platform::FileSystem;
using frontend::CheckResult;
using frontend::Diagnostic;
using frontend::NotChecked;
using frontend::Severity;
using frontend::SourceRange;

namespace
{
    /// The exit status for wrong usage and for files that cannot be read.
    constexpr auto ExitUsage = 2;

    // {{{ Arguments

    /// What the command prints.
    enum class Output : uint8_t
    {
        Summary, ///< Errors and a summary.
        Json,    ///< One JSON object.
        Tree,    ///< The typed tree of one file.
    };

    /// Whether the user asks for the help instead.
    enum class Help : uint8_t
    {
        No,
        Yes,
    };

    /// The arguments.
    struct CheckOptions
    {
        std::vector<std::filesystem::path> paths;       ///< The files and folders.
        std::vector<std::filesystem::path> modulePaths; ///< The folders of `--module-path`.
        std::set<Output> outputs;                       ///< What was asked for, instead of the summary.
        Help help {};                                   ///< Whether the help was asked for.

        /// @return What to print.
        [[nodiscard]] Output output() const { return outputs.empty() ? Output::Summary : *outputs.begin(); }
    };

    /// An option of the command.
    struct OptionDef
    {
        std::string_view name;      ///< Its name.
        std::string_view shortName; ///< Another name; empty if it has none.
        std::string_view value;     ///< What its value is called in the help; empty if it takes none.
        std::string_view help;      ///< What it does.
        void (*apply)(CheckOptions& options, std::string_view value); ///< Notes that it was given.
    };

    constexpr auto OptionDefs = std::to_array<OptionDef>({
        { .name = "--module-path",
          .shortName = {},
          .value = "DIR",
          .help = "Look for modules in DIR too; can be given several times",
          .apply = [](CheckOptions& options,
                      std::string_view value) { options.modulePaths.emplace_back(value); } },
        { .name = "--json",
          .shortName = {},
          .value = {},
          .help = "Print one JSON object with all results instead of text",
          .apply = [](CheckOptions& options, std::string_view) { options.outputs.insert(Output::Json); } },
        { .name = "--tree",
          .shortName = {},
          .value = {},
          .help = "Print the typed tree of the file, of which there must be exactly one",
          .apply = [](CheckOptions& options, std::string_view) { options.outputs.insert(Output::Tree); } },
        { .name = "--help",
          .shortName = "-h",
          .value = {},
          .help = "Show this help message",
          .apply = [](CheckOptions& options, std::string_view) { options.help = Help::Yes; } },
    });

    /// @param args The arguments behind `endo check`.
    /// @return What they ask for, or what is wrong with one of them.
    [[nodiscard]] std::expected<CheckOptions, std::string> parseOptions(std::span<char const* const> args)
    {
        auto options = CheckOptions {};
        auto const defs = std::span { OptionDefs };
        while (!args.empty())
        {
            auto const argument = std::string_view { args.front() };
            args = args.subspan(1);
            if (!argument.starts_with('-'))
            {
                options.paths.emplace_back(argument);
                continue;
            }

            auto const equals = argument.find('=');
            auto const name = argument.substr(0, equals);
            auto const hasValue = equals != std::string_view::npos;
            auto const def = std::ranges::find_if(
                defs, [&](OptionDef const& each) { return each.name == name || each.shortName == name; });
            if (name.empty() || def == defs.end() || (hasValue && def->value.empty()))
                return std::unexpected(std::format("unknown option '{}'", argument));

            auto value = hasValue ? argument.substr(equals + 1) : std::string_view {};
            if (!def->value.empty() && !hasValue && !args.empty())
            {
                value = args.front();
                args = args.subspan(1);
            }
            if (!def->value.empty() && value.empty())
                return std::unexpected(std::format("'{}' needs a value", def->name));
            def->apply(options, value);
        }
        return options;
    }

    /// @return The options, or what is wrong with them together.
    [[nodiscard]] std::expected<CheckOptions, std::string> validateOptions(CheckOptions options,
                                                                           FileSystem const& fs)
    {
        if (options.help == Help::Yes)
            return options;
        if (options.outputs.size() > 1)
            return std::unexpected("'--json' and '--tree' exclude each other");
        if (options.paths.empty())
            return std::unexpected("no file or folder is given");
        if (options.output() == Output::Tree
            && (options.paths.size() != 1 || fs.isDirectory(options.paths.front())))
            return std::unexpected("'--tree' needs exactly one file");
        return options;
    }

    /// @return The text for `--help`.
    [[nodiscard]] std::string helpText()
    {
        auto text = std::string {
            "Usage: endo check [OPTIONS] FILE...\n"
            "\n"
            "Checks programs in the strict language without running them.\n"
            "FILE can be a folder: then every .endo file in it and below is checked, except in hidden\n"
            "folders and in those named build or node_modules.\n"
            "\n"
            "Options:\n"
        };
        for (auto const& def: OptionDefs)
        {
            auto const names = std::format("{}{}{}{}{}",
                                           def.shortName,
                                           def.shortName.empty() ? "" : ", ",
                                           def.name,
                                           def.value.empty() ? "" : "=",
                                           def.value);
            text += std::format("  {:<18} {}\n", names, def.help);
        }
        text += "\n"
                "Modules are looked for next to the file that imports them, then in the folders of\n"
                "--module-path, then in ~/.config/endo/modules.\n"
                "\n"
                "Exit status: 0 without errors, 1 with errors, 2 for wrong usage or an unreadable file.\n";
        return text;
    }

    // }}}
    // {{{ Files

    /// A file that was asked for.
    struct InputFile
    {
        std::filesystem::path path; ///< Its path as the user gave it, or below the folder that was given.
        std::string source;         ///< Its text.
    };

    /// Folders with files that other programs made. Hidden folders are left out too.
    constexpr auto SkippedFolders = std::to_array<std::string_view>({ "build", "node_modules" });

    /// @return Whether a folder that was found is searched.
    [[nodiscard]] bool isSearched(std::filesystem::path const& folder)
    {
        auto const name = frontend::pathForMessage(folder.filename());
        return !name.starts_with('.') && !std::ranges::contains(SkippedFolders, name);
    }

    /// @return An error about a whole file or folder.
    [[nodiscard]] Diagnostic failure(std::string message, std::filesystem::path const& path)
    {
        return { .severity = Severity::Error,
                 .message = std::move(message),
                 .file = frontend::pathForMessage(path),
                 .range = {},
                 .hint = {} };
    }

    /// Searches a folder. Links to folders are not followed.
    /// @return The files with Endo source in it and below, in order, or why there are none.
    [[nodiscard]] std::expected<std::vector<std::filesystem::path>, Diagnostic> filesBelow(
        FileSystem const& fs, std::filesystem::path const& root)
    {
        auto files = std::vector<std::filesystem::path> {};
        auto folders = std::vector { root };
        while (!folders.empty())
        {
            auto const folder = std::move(folders.back());
            folders.pop_back();
            auto const entries = fs.listDirectory(folder);
            if (!entries)
                return std::unexpected(failure("cannot read this folder", folder));
            for (auto const& entry: *entries)
            {
                auto path = folder / entry.path.filename();
                if (fs.isDirectory(path))
                {
                    if (!entry.isSymlink && isSearched(path))
                        folders.push_back(std::move(path));
                }
                else if (path.extension() == frontend::EndoExtension && fs.isRegularFile(path))
                {
                    files.push_back(std::move(path));
                }
            }
        }
        if (files.empty())
            return std::unexpected(failure("there is no .endo file in this folder", root));
        std::ranges::sort(files);
        return files;
    }

    /// Reads the files.
    /// @param paths The files and folders that were asked for.
    /// @return The files, or an error for each path that is of no use.
    [[nodiscard]] std::expected<std::vector<InputFile>, std::vector<Diagnostic>> readFiles(
        FileSystem const& fs, std::span<std::filesystem::path const> paths)
    {
        auto inputs = std::vector<InputFile> {};
        auto failures = std::vector<Diagnostic> {};
        for (auto const& path: paths)
        {
            auto files = fs.isDirectory(path) ? filesBelow(fs, path) : std::vector { path };
            if (!files)
            {
                failures.push_back(std::move(files.error()));
                continue;
            }
            for (auto& file: *files)
            {
                auto source = fs.readFile(file);
                if (source)
                    inputs.push_back({ .path = std::move(file), .source = std::move(*source) });
                else
                    failures.push_back(failure("cannot read this file", file));
            }
        }
        if (!failures.empty())
            return std::unexpected(std::move(failures));
        return inputs;
    }

    // }}}
    // {{{ Results

    /// Why a file was checked.
    enum class Origin : uint8_t
    {
        Asked,    ///< The user asked for it.
        Imported, ///< Only since another file imports it.
    };

    /// All that came out for one file, over all programs that it belongs to.
    struct Report
    {
        Origin origin {}; ///< Why it was checked.
        /// The result. Its name is the one that the user gave, and its errors are those of all programs.
        CheckResult result;

        /// @return How many diagnostics have the severity.
        [[nodiscard]] std::size_t count(Severity severity) const
        {
            return static_cast<std::size_t>(
                std::ranges::count(result.diagnostics, severity, &Diagnostic::severity));
        }

        /// @return The places that need a proof; none if the file has no tree.
        [[nodiscard]] std::span<typedtree::Mark const> duties() const
        {
            return result.tree ? result.tree->marks() : std::span<typedtree::Mark const> {};
        }
    };

    /// @return Whether the entry is about something that has no typed tree yet, so that it cannot run.
    [[nodiscard]] bool isNotSupported(NotChecked const& entry)
    {
        return entry.what.starts_with(frontend::NotLoweredPrefix);
    }

    /// Adds a further result for the same file.
    /// @param report The report on the file so far.
    /// @param result The result. What was reported before is not added again: it is the same if the place is,
    ///               since names of types in a message differ between programs.
    void addTo(Report& report, CheckResult result)
    {
        auto known = std::set<std::pair<Severity, SourceRange>> {};
        for (auto const& diagnostic: report.result.diagnostics)
            known.emplace(diagnostic.severity, diagnostic.range);

        auto isNews = false;
        for (auto& diagnostic: result.diagnostics)
        {
            // A note belongs to what stands in front of it.
            if (diagnostic.severity != Severity::Note)
                isNews = !known.contains({ diagnostic.severity, diagnostic.range });
            if (isNews)
                report.result.diagnostics.push_back(std::move(diagnostic));
        }
    }

    /// Orders diagnostics by their places. The checker reports them step by step: names before types.
    void sortByPlace(std::vector<Diagnostic>& diagnostics)
    {
        auto placed = std::vector<std::pair<SourceRange, Diagnostic>> {};
        for (auto& diagnostic: diagnostics)
        {
            // A note stays behind what it belongs to.
            auto const isNote = diagnostic.severity == Severity::Note && !placed.empty();
            auto const place = isNote ? placed.back().first : diagnostic.range;
            placed.emplace_back(place, std::move(diagnostic));
        }
        std::ranges::stable_sort(placed, {}, &std::pair<SourceRange, Diagnostic>::first);
        diagnostics.clear();
        for (auto& [_, diagnostic]: placed)
            diagnostics.push_back(std::move(diagnostic));
    }

    /// Checks the files and the modules that they need.
    /// @return A report on each file that was asked for, in their order, followed by those on other modules.
    [[nodiscard]] std::vector<Report> checkFiles(frontend::ModuleSource& modules,
                                                 std::vector<InputFile> inputs)
    {
        // A module has its canonical path as name. The user can have asked for it too, by another path.
        auto const keyOf = [&](InputFile const& input) {
            return frontend::pathForMessage(modules.canonical(input.path));
        };
        auto givenNames = std::map<std::string, std::string> {};
        for (auto const& input: inputs)
            givenNames.try_emplace(keyOf(input), frontend::pathForMessage(input.path));

        auto checker = frontend::Checker { frontend::builtInLibrary().catalogue, modules };
        auto asked = std::vector<Report> {};
        auto imported = std::vector<Report> {};
        auto places = std::map<std::string, std::size_t> {}; // in the one or the other
        auto pending = std::map<std::string, std::vector<CheckResult>> {};
        for (auto& input: inputs)
        {
            auto const inputKey = keyOf(input);
            for (auto& result: checker.check(std::move(input.source), input.path))
            {
                auto const isInput = result.module.empty();
                auto const key = isInput ? inputKey : result.file;
                auto const given = givenNames.find(key);
                auto const origin = given != givenNames.end() ? Origin::Asked : Origin::Imported;
                if (origin == Origin::Asked)
                {
                    result.file = given->second;
                    for (auto& diagnostic: result.diagnostics)
                        diagnostic.file = given->second;
                }

                auto& reports = origin == Origin::Asked ? asked : imported;
                if (auto const place = places.find(key); place != places.end())
                {
                    addTo(reports.at(place->second), std::move(result));
                }
                else if (origin == Origin::Asked && !isInput)
                {
                    // Its turn comes later, with the whole result.
                    pending[key].push_back(std::move(result));
                }
                else
                {
                    places.emplace(key, reports.size());
                    reports.push_back({ .origin = origin, .result = std::move(result) });
                }
            }
            if (auto const others = pending.extract(inputKey))
                for (auto& other: others.mapped())
                    addTo(asked.at(places.at(inputKey)), std::move(other));
        }
        std::ranges::move(imported, std::back_inserter(asked));
        for (auto& report: asked)
            sortByPlace(report.result.diagnostics);
        return asked;
    }

    // }}}
    // {{{ Text

    /// How much of a line gets a style.
    enum class Extent : uint8_t
    {
        Start, ///< Only what it starts with.
        Line,  ///< All of it.
    };

    /// How a line of formatDiagnostic() behind the first one is colored.
    struct LineStyle
    {
        std::string_view start; ///< What the line starts with.
        core::tui::Style style; ///< The style.
        Extent extent {};       ///< What gets it.
    };

    /// @return The style of the word that opens a diagnostic.
    [[nodiscard]] core::tui::Style styleOf(Severity severity, core::tui::ColorPalette const& colors)
    {
        switch (severity)
        {
            case Severity::Error: return { .fg = colors.error, .bold = true };
            case Severity::Warning: return { .fg = colors.warning, .bold = true };
            case Severity::Note: return { .fg = colors.info, .bold = true };
        }
        return {};
    }

    /// @param text What formatDiagnostic() returns.
    /// @return The same with colors.
    [[nodiscard]] std::string colored(std::string_view text, Severity severity)
    {
        auto const theme = core::tui::darkTheme();
        auto const muted = core::tui::Style { .fg = theme.colors.textMuted };
        auto const main = styleOf(severity, theme.colors);
        auto const lineStyles = std::to_array<LineStyle>({
            { .start = "  --> ", .style = muted, .extent = Extent::Start },
            { .start = "  | ", .style = muted, .extent = Extent::Start },
            { .start = "  fix:",
              .style = { .fg = theme.colors.info, .bold = true },
              .extent = Extent::Start },
            { .start = "    ", .style = main, .extent = Extent::Line },
        });
        auto const styles = std::span { lineStyles };

        auto result = std::string {};
        auto const add = [&](std::string_view line, std::size_t length, core::tui::Style const& style) {
            result += std::format(
                "{}{}\033[m{}\n", sgrSequence(style), line.substr(0, length), line.substr(length));
        };

        // The first line opens with the severity and a colon.
        auto const firstEnd = text.find('\n');
        add(text.substr(0, firstEnd), text.find(':'), main);
        text.remove_prefix(firstEnd + 1);
        while (!text.empty())
        {
            auto const end = text.find('\n');
            auto const line = text.substr(0, end);
            text.remove_prefix(end + 1);
            auto const found = std::ranges::find_if(
                styles, [&](LineStyle const& each) { return line.starts_with(each.start); });
            if (found != styles.end())
                add(line, found->extent == Extent::Line ? line.size() : found->start.size(), found->style);
            else
                result += std::format("{}\n", line);
        }
        return result;
    }

    /// Prints a diagnostic.
    /// @param source The text of its file.
    void print(std::ostream& err, Diagnostic const& diagnostic, std::string_view source, ErrorStyle style)
    {
        auto const text = frontend::formatDiagnostic(diagnostic, source);
        err << (style == ErrorStyle::Colored ? colored(text, diagnostic.severity) : text);
    }

    /// Prints what was found in the files.
    void printDiagnostics(std::ostream& err, std::span<Report const> reports, ErrorStyle style)
    {
        for (auto const& report: reports)
            for (auto const& diagnostic: report.result.diagnostics)
                print(err, diagnostic, report.result.source, style);
    }

    /// @return The number with the word for one or several.
    [[nodiscard]] std::string counted(std::size_t count, std::string_view one, std::string_view several)
    {
        return std::format("{}{}", count, count == 1 ? one : several);
    }

    /// A line of the summary that is there if it counts something.
    struct SummaryLine
    {
        std::string_view label;                     ///< What it counts.
        std::string_view one;                       ///< What stands behind the number 1.
        std::string_view several;                   ///< What stands behind another number.
        std::size_t (*count)(Report const& report); ///< Counts in a report.
        /// Whether something in the report cannot be counted.
        bool (*isPartial)(Report const& report);
    };

    constexpr auto SummaryLines = std::to_array<SummaryLine>({
        { .label = "not verified",
          .one = " place still needs a proof",
          .several = " places still need a proof",
          .count = [](Report const& report) { return report.duties().size(); },
          .isPartial = [](Report const& report) { return !report.result.tree.has_value(); } },
        { .label = "not supported yet",
          .one = " place",
          .several = " places",
          .count =
              [](Report const& report) {
                  return static_cast<std::size_t>(
                      std::ranges::count_if(report.result.notChecked, isNotSupported));
              },
          .isPartial = [](Report const&) { return false; } },
        { .label = "not checked yet",
          .one = " clause",
          .several = " clauses",
          .count =
              [](Report const& report) {
                  return static_cast<std::size_t>(
                      std::ranges::count_if(report.result.notChecked, std::not_fn(isNotSupported)));
              },
          .isPartial = [](Report const&) { return false; } },
        { .label = "manual resources",
          .one = {},
          .several = {},
          .count = [](Report const& report) { return report.result.manualResources.size(); },
          .isPartial = [](Report const&) { return false; } },
    });

    /// @return The sum of what `count` finds in the reports.
    template <typename Count>
    [[nodiscard]] std::size_t sumOf(std::span<Report const> reports, Count const& count)
    {
        auto sum = std::size_t { 0 };
        for (auto const& report: reports)
            sum += count(report);
        return sum;
    }

    /// Prints the summary. Modules that were only imported count too, but not as files.
    void printSummary(std::ostream& out, std::span<Report const> reports)
    {
        auto const files = std::ranges::count(reports, Origin::Asked, &Report::origin);
        auto const errors = sumOf(reports, [](Report const& each) { return each.count(Severity::Error); });
        auto const warnings =
            sumOf(reports, [](Report const& each) { return each.count(Severity::Warning); });
        out << std::format("{}: {}, {}{}\n",
                           errors == 0 ? "ok" : "failed",
                           counted(static_cast<std::size_t>(files), " file", " files"),
                           errors == 0 ? "no errors" : counted(errors, " error", " errors"),
                           warnings == 0 ? "" : ", " + counted(warnings, " warning", " warnings"));
        for (auto const& line: SummaryLines)
            if (auto const count = sumOf(reports, line.count); count > 0)
                out << std::format("{}: {}{}\n",
                                   line.label,
                                   std::ranges::any_of(reports, line.isPartial) ? "at least " : "",
                                   counted(count, line.one, line.several));
    }

    /// Prints the tree of the first file or, if it has no error either, why there is none.
    void printTree(std::ostream& out, std::ostream& err, Report const& report, ErrorStyle style)
    {
        if (report.result.tree)
        {
            auto const text = typedtree::toText(*report.result.tree);
            out << text << (text.ends_with('\n') ? "" : "\n");
            return;
        }
        for (auto const& entry: report.result.notChecked | std::views::filter(isNotSupported))
            print(err,
                  { .severity = Severity::Note,
                    .message = std::format("there is no tree, {}", entry.what),
                    .file = report.result.file,
                    .range = entry.range,
                    .hint = {} },
                  report.result.source,
                  style);
    }

    // }}}
    // {{{ JSON

    /// @return The word for a severity.
    [[nodiscard]] std::string_view nameOf(Severity severity)
    {
        switch (severity)
        {
            case Severity::Error: return "error";
            case Severity::Warning: return "warning";
            case Severity::Note: return "note";
        }
        return {};
    }

    /// @return An object with a place. Lines and columns start at 1, and the end column is one past the end.
    [[nodiscard]] nlohmann::json jsonOf(SourceRange const& range)
    {
        return { { "line", range.line },
                 { "column", range.column },
                 { "endLine", range.endLine },
                 { "endColumn", range.endColumn } };
    }

    /// @return An object with a place and a text.
    [[nodiscard]] nlohmann::json jsonOf(SourceRange const& range, std::string_view key, std::string_view text)
    {
        auto object = jsonOf(range);
        object[key] = text;
        return object;
    }

    [[nodiscard]] nlohmann::json jsonOf(Diagnostic const& diagnostic)
    {
        auto object = jsonOf(diagnostic.range);
        object["severity"] = nameOf(diagnostic.severity);
        object["message"] = diagnostic.message;
        object["hint"] = diagnostic.hint;
        object["file"] = diagnostic.file;
        return object;
    }

    [[nodiscard]] nlohmann::json jsonOf(Report const& report)
    {
        auto diagnostics = nlohmann::json::array();
        for (auto const& diagnostic: report.result.diagnostics)
            diagnostics.push_back(jsonOf(diagnostic));

        auto notSupported = nlohmann::json::array();
        auto notChecked = nlohmann::json::array();
        for (auto const& entry: report.result.notChecked)
        {
            if (isNotSupported(entry))
                notSupported.push_back(
                    jsonOf(entry.range,
                           "what",
                           std::string_view { entry.what }.substr(frontend::NotLoweredPrefix.size())));
            else
                notChecked.push_back(jsonOf(entry.range, "what", entry.what));
        }

        auto manual = nlohmann::json::array();
        for (auto const& range: report.result.manualResources)
            manual.push_back(jsonOf(range));

        auto duties = nlohmann::json::array();
        for (auto const& mark: report.duties())
            duties.push_back(jsonOf(mark.range, "kind", typedtree::toString(mark.kind)));

        return { { "file", report.result.file },
                 { "diagnostics", std::move(diagnostics) },
                 { "notSupported", std::move(notSupported) },
                 { "notChecked", std::move(notChecked) },
                 { "manual", std::move(manual) },
                 { "duties", std::move(duties) },
                 { "dutiesKnown", report.result.tree.has_value() } };
    }

    /// Prints all results as one object. Modules that were only imported have a list of their own.
    void printJson(std::ostream& out, std::span<Report const> reports)
    {
        auto files = nlohmann::json::array();
        auto modules = nlohmann::json::array();
        for (auto const& report: reports)
            (report.origin == Origin::Asked ? files : modules).push_back(jsonOf(report));
        auto const object =
            nlohmann::json { { "files", std::move(files) }, { "modules", std::move(modules) } };
        // The name of a file need not be UTF-8.
        out << object.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) << '\n';
    }

    // }}}
} // namespace

CheckSettings checkSettingsFor(core::Environment const& environment, ErrorTarget target)
{
    auto settings = CheckSettings {};
    if (auto const home = environment.get("HOME"); home && !home->empty())
        settings.modulePaths.push_back(std::filesystem::path { *home } / ".config" / "endo" / "modules");
    if (target == ErrorTarget::Terminal && environment.get("NO_COLOR").value_or("").empty())
        settings.errorStyle = ErrorStyle::Colored;
    return settings;
}

int runCheckCommand(std::span<char const* const> args,
                    FileSystem const& fs,
                    std::ostream& out,
                    std::ostream& err,
                    CheckSettings const& settings)
{
    auto const options = parseOptions(args).and_then(
        [&](CheckOptions parsed) { return validateOptions(std::move(parsed), fs); });
    if (!options)
    {
        err << std::format("endo check: {}\nTry 'endo check --help' for more information.\n",
                           options.error());
        return ExitUsage;
    }
    if (options->help == Help::Yes)
    {
        out << helpText();
        return EXIT_SUCCESS;
    }

    auto inputs = readFiles(fs, options->paths);
    if (!inputs)
    {
        for (auto const& failure: inputs.error())
            print(err, failure, {}, settings.errorStyle);
        return ExitUsage;
    }

    auto searchPaths = options->modulePaths;
    searchPaths.append_range(settings.modulePaths);
    auto modules = frontend::FileModuleSource { fs, std::move(searchPaths) };
    auto const reports = checkFiles(modules, std::move(*inputs));

    switch (options->output())
    {
        case Output::Summary:
            printDiagnostics(err, reports, settings.errorStyle);
            printSummary(out, reports);
            break;
        case Output::Json: printJson(out, reports); break;
        case Output::Tree:
            printDiagnostics(err, reports, settings.errorStyle);
            printTree(out, err, reports.front(), settings.errorStyle);
            break;
    }
    auto const hasErrors =
        std::ranges::any_of(reports, [](Report const& report) { return report.count(Severity::Error) > 0; });
    return hasErrors ? EXIT_FAILURE : EXIT_SUCCESS;
}

} // namespace endo::check
