// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <commands/InlineArgParser.hpp>
#include <commands/JobPlan.hpp>
#include <commands/Patterns.hpp>
#include <commands/SourceEnvironment.hpp>
#include <commands/SystemText.hpp>
#include <platform/Streams.hpp>

namespace endo::commands
{

namespace
{
    constexpr auto NoProgram = std::int64_t { 127 };

    /// How a wrapper gets to its shell.
    enum class WrapperPlace : std::uint8_t
    {
        Argument, ///< As the last of the options.
        File,     ///< As a file, whose path follows the options. Without a shell, the file is the program.
    };

    /// A kind of script. Its wrapper gets the path of the script and its arguments. `MARK` in it stands for
    /// VariablesMark.
    struct ScriptKind
    {
        std::array<std::string_view, 2> endings; ///< Of the files, in small letters; the first of a wrapper.
        std::array<std::string_view, 2> shells;  ///< Who runs them: the first that there is.
        std::array<std::string_view, 5> options; ///< Of the shell, up to the first that is empty.
        WrapperPlace place {};                   ///< Where the wrapper goes.
        VariableEnd end {};                      ///< How it divides the variables.
        std::optional<PathStyle> system = std::nullopt; ///< The only system that has it.
        std::string_view wrapper;                       ///< Its text.
    };

    // bash itself knows its variables: `env` would be found in a PATH that the script has changed, and macOS
    // hides those of the dynamic loader from it.
    constexpr auto BashWrapper = std::string_view { R"(__endo_tell() {
printf '\n%s\n%s\n' 'MARK' "$1"
while IFS= read -r __endo_name; do printf '%s=%s\0' "$__endo_name" "${!__endo_name}"; done < <(compgen -e)
printf '\n%s\n' 'MARK'
}
__endo_script=$1
shift
__endo_tell 0
. "$__endo_script" "$@"
__endo_tell "$?"
printf 'end'
)" };

    constexpr auto PowerShellWrapper = std::string_view { R"(function __endo_tell($code) {
    $out = [Console]::Out
    $out.Write("`nMARK`n$code`n")
    Get-ChildItem Env: | ForEach-Object { $out.Write("$($_.Name)=$($_.Value)`0") }
    $out.Write("`nMARK`n")
}
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false
$__endo_script, $__endo_rest = $args
__endo_tell 0
& $__endo_script @__endo_rest
__endo_tell $(if ($?) { 0 } elseif ($LASTEXITCODE) { $LASTEXITCODE } else { 1 })
[Console]::Out.Write('end')
)" };

    constexpr auto BatchWrapper = std::string_view { "@echo off\r\n"
                                                     "@echo.\r\n@echo MARK\r\n@echo 0\r\n@set\r\n"
                                                     "@echo.\r\n@echo MARK\r\n"
                                                     "@call %*\r\n"
                                                     "@echo.\r\n@echo MARK\r\n@echo %errorlevel%\r\n@set\r\n"
                                                     "@echo.\r\n@echo MARK\r\n@echo end\r\n" };

    constexpr auto ScriptKinds = std::to_array<ScriptKind>({
        { .endings = { ".sh" },
          .shells = { "bash" },
          .options = { "-c" },
          .place = WrapperPlace::Argument,
          .end = VariableEnd::Nul,
          .wrapper = BashWrapper },
        { .endings = { ".ps1" },
          .shells = { "pwsh", "powershell" },
          .options = { "-NoProfile", "-ExecutionPolicy", "Bypass", "-File" },
          .place = WrapperPlace::File,
          .end = VariableEnd::Nul,
          .wrapper = PowerShellWrapper },
        { .endings = { ".cmd", ".bat" },
          .shells = {},
          .options = {},
          .place = WrapperPlace::File,
          .end = VariableEnd::LineFeed,
          .system = PathStyle::Windows,
          .wrapper = BatchWrapper },
    });

    /// What describes a shell, not what a script wants to tell.
    constexpr auto OwnVariables = std::to_array<std::string_view>({ "_", "OLDPWD", "PWD", "SHLVL" });
    constexpr auto WrapperPrefix = std::string_view { "__endo_" };

    using Variables = std::map<std::string, std::string, std::less<>>;

    std::string replaceAll(std::string text, std::string_view what, std::string_view with)
    {
        for (auto place = text.find(what); place != std::string::npos;
             place = text.find(what, place + with.size()))
            text.replace(place, what.size(), with);
        return text;
    }

    /// Reads a list of variables.
    Variables readVariables(std::string_view text, VariableEnd end)
    {
        auto variables = Variables {};
        auto last = variables.end();
        for (auto const part: text | std::views::split(end == VariableEnd::Nul ? '\0' : '\n'))
        {
            auto const entry = std::string_view { part };
            auto const equals = entry.find('=');
            if (equals != std::string_view::npos && equals > 0)
                last = variables
                           .insert_or_assign(std::string { entry.substr(0, equals) },
                                             std::string { entry.substr(equals + 1) })
                           .first;
            else if (end == VariableEnd::LineFeed && last != variables.end() && !entry.empty())
                last->second += std::format("\n{}", entry);
        }
        for (auto const own: OwnVariables)
            if (auto const found = variables.find(own); found != variables.end())
                variables.erase(found);
        std::erase_if(variables, [](auto const& each) { return each.first.starts_with(WrapperPrefix); });
        return variables;
    }

    CommandError failure(std::int64_t code, std::string_view why)
    {
        return CommandError { .code = code, .message = toValidUtf8(std::format("source-env: {}", why)) };
    }

    /// The kind of a script by its ending, or null.
    ScriptKind const* kindOf(std::filesystem::path const& script, PathStyle system)
    {
        auto ending = fromSystemPath(script.extension());
        std::ranges::transform(ending, ending.begin(), [](char letter) {
            return letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter - 'A' + 'a') : letter;
        });
        auto const kinds = std::span { ScriptKinds };
        auto const kind = std::ranges::find_if(kinds, [&](ScriptKind const& candidate) {
            return !ending.empty() && std::ranges::contains(candidate.endings, ending)
                   && candidate.system.value_or(system) == system;
        });
        return kind != kinds.end() ? &*kind : nullptr;
    }

    /// Writes a wrapper to a file with the ending that its shell wants.
    std::expected<TemporaryFile, CommandError> storeWrapper(ScriptKind const& kind,
                                                            std::string const& wrapper,
                                                            Services const& services)
    {
        auto const refuse = [](std::string const& why) {
            return std::unexpected { failure(NotStarted, std::format("cannot store a file: {}", why)) };
        };
        // The name is unique because the file without the ending stays until this one is there.
        auto const unique = services.files.createTempFile("endo_source_env");
        if (!unique)
            return refuse(unique.error());
        auto const holder = TemporaryFile { services.files, *unique };
        auto path = *unique;
        path += kind.endings.front();
        auto stored = TemporaryFile { services.files, path };
        if (auto const written = services.files.writeFile(path, wrapper); !written)
            return refuse(written.error());
        return stored;
    }

    /// Runs a wrapper with the first shell that there is.
    PipelineResult runWrapper(ScriptKind const& kind,
                              std::vector<Argument> const& arguments,
                              Services& services)
    {
        auto const wrapper = replaceAll(std::string { kind.wrapper }, "MARK", VariablesMark);
        auto stage = Stage { .kind = StageKind::Program, .name = {}, .arguments = {}, .redirects = {} };
        for (auto const option: kind.options)
            if (!option.empty())
                stage.arguments.push_back({ .text = std::string { option } });
        auto programs = std::vector<std::string> {};
        for (auto const shell: kind.shells)
            if (!shell.empty())
                programs.emplace_back(shell);
        auto file = TemporaryFile {};
        if (kind.place == WrapperPlace::File)
        {
            auto stored = storeWrapper(kind, wrapper, services);
            if (!stored)
                return stored.error();
            file = *std::move(stored);
            if (programs.empty())
                programs.push_back(fromSystemPath(file.path()));
            else
                stage.arguments.push_back({ .text = fromSystemPath(file.path()) });
        }
        else
        {
            stage.arguments.push_back({ .text = wrapper });
            stage.arguments.push_back({ .text = "source-env" }); // `$0`
        }
        stage.arguments.insert(stage.arguments.end(), arguments.begin(), arguments.end());

        auto result = PipelineResult {};
        for (auto& program: programs)
        {
            stage.name = std::move(program);
            result = run(Pipeline { .variables = {},
                                    .input = std::nullopt,
                                    .stages = { stage },
                                    .mode = OutputMode::Capture,
                                    .text = {} },
                         services);
            auto const* const error = std::get_if<CommandError>(&result);
            if (error == nullptr || error->code != NoProgram)
                break;
        }
        return result;
    }
} // namespace

std::optional<ScriptReport> readScriptReport(std::string text, VariableEnd end)
{
    if (end == VariableEnd::LineFeed)
        text = replaceAll(std::move(text), "\r\n", "\n");
    auto const divider = std::format("\n{}\n", VariablesMark);
    // In front of the first mark there is nothing, and `end` behind the last.
    auto parts = std::vector<std::string_view> {};
    for (auto const part: text | std::views::split(divider))
        parts.emplace_back(part);
    if (parts.size() < 5)
        return std::nullopt;

    /// What tells of the variables: the exit code, and a line for or up to the rest.
    auto const listOf = [&](std::string_view part) {
        auto const line = part.find('\n');
        return std::pair { part.substr(0, line),
                           line != std::string_view::npos ? readVariables(part.substr(line + 1), end)
                                                          : Variables {} };
    };
    // Whatever the script writes, its own marks included, is between the first list and the last.
    auto const before = listOf(parts[1]).second;
    auto const [code, after] = listOf(parts[parts.size() - 2]);
    auto const& last = parts[parts.size() - 3];
    auto report = ScriptReport { .output = std::string { parts[2].data(),
                                                         static_cast<std::size_t>(last.data() + last.size()
                                                                                  - parts[2].data()) },
                                 .exitCode = parseNumber(code).value_or(1),
                                 .changes = {} };
    for (auto const& [name, value]: after)
        if (auto const found = before.find(name); found == before.end() || found->second != value)
            report.changes.push_back({ .name = name, .value = value });
    for (auto const& name: before | std::views::keys)
        if (!after.contains(name))
            report.changes.push_back({ .name = name, .value = std::nullopt });
    std::ranges::sort(report.changes, {}, &VariableChange::name);
    return report;
}

PipelineResult takeEnvironmentOf(std::span<std::string const> arguments, Services& services)
{
    auto const& name = arguments.front();
    auto path = toSystemPath(name);
    if (path && path->is_relative())
    {
        auto const directory = currentDirectory(services.workingDirectory);
        if (!directory)
            return failure(1, directory.error());
        path = *directory / *path;
    }
    if (!path || !services.files.isRegularFile(*path))
        return failure(1, std::format("there is no file '{}'", name));
    auto const* const kind = kindOf(*path, services.patternStyle);
    if (kind == nullptr)
        return failure(1, std::format("'{}' is no script that can run here", name));

    auto texts = std::vector<Argument> { { .text = fromSystemPath(*path) } };
    for (auto const& argument: arguments.subspan(1))
        texts.push_back({ .text = argument });
    auto result = runWrapper(*kind, texts, services);
    if (auto* const error = std::get_if<CommandError>(&result))
        return failure(error->code, error->message);
    auto* const text = std::get_if<std::string>(&result);
    if (text == nullptr)
        return result;

    auto report = readScriptReport(std::move(*text), kind->end);
    if (!report)
        return failure(1, std::format("'{}' ended the shell it ran in, so its variables are lost", name));
    for (auto const& change: report->changes)
    {
        auto const taken = change.value ? services.environment.setAndExport(change.name, *change.value)
                                        : services.environment.unset(change.name);
        if (!taken)
            return failure(1, std::format("cannot change the variable '{}'", change.name));
    }
    if (report->exitCode == 0)
        return std::move(report->output);
    // An error has no output, so that is written here.
    std::ignore = platform::writeAll(services.standard.output, report->output);
    return failure(report->exitCode, std::format("'{}' failed with exit code {}", name, report->exitCode));
}

} // namespace endo::commands
