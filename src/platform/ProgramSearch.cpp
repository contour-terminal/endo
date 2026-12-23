// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>
#include <core/Utils.hpp>
#include <core/platform/PathUtils.hpp>

#include <algorithm>
#include <array>
#include <ranges>

#include <platform/ProgramSearch.hpp>

namespace endo::platform
{

namespace
{
    /// The endings used when PATHEXT is unset, empty, or all-blank.
    constexpr auto WindowsEndings =
        std::array<std::string_view, 5> { ".exe", ".cmd", ".bat", ".com", ".ps1" };

    /// Whether @p name is more than @p ending and ends with it, whatever the case.
    bool hasEnding(std::string_view name, std::string_view ending)
    {
        return name.size() > ending.size()
               && core::platform::equalsCaseInsensitive(name.substr(name.size() - ending.size()), ending);
    }

    /// @p text without white space around it.
    std::string_view trimmed(std::string_view text)
    {
        constexpr auto Blanks = std::string_view { " \t\r\n" };
        auto const start = std::min(text.find_first_not_of(Blanks), text.size());
        return text.substr(start, text.find_last_not_of(Blanks) + 1 - start);
    }

    /// The endings of programs, in lower case: Windows ships PATHEXT in upper case, but callers compare them.
    /// Blank entries, as from a stray `;;`, are left out: an empty ending would let an extensionless shim
    /// shadow the real program.
    std::vector<std::string> endingsOf(core::Environment const& environment, ProgramRules const& rules)
    {
        if (rules.endings.empty())
            return {};
        auto result = std::vector<std::string> {};
        auto const listed = environment.get("PATHEXT").value_or("");
        for (auto const part: std::views::split(listed, ';'))
            if (auto const ending = trimmed(std::string_view { part }); !ending.empty())
                result.push_back(core::toLower(std::string { ending }));
        if (result.empty())
            result.assign(rules.endings.begin(), rules.endings.end());
        return result;
    }

    /// The names of the files that can be meant by the name of a program, in the order to try them. Each
    /// group is tried in all directories before the next one.
    std::vector<std::vector<std::string>> fileNames(std::string_view name,
                                                    core::Environment const& environment,
                                                    ProgramRules const& rules)
    {
        auto const itself = std::vector { std::string { name } };
        auto names = endingsOf(environment, rules);
        if (names.empty() || isEndoScript(name)
            || std::ranges::any_of(names, [&](auto const& ending) { return hasEnding(name, ending); }))
            return { itself };
        for (auto& ending: names)
            ending.insert(0, name);
        auto const fileName = name.substr(name.find_last_of(rules.separators) + 1);
        if (fileName.contains('.') && !fileName.starts_with('.'))
            return { itself, names };
        // A path says which file is meant, and the system can start one without an ending. In PATH, such a
        // file is mostly a script for another system.
        if (isProgramPath(name, rules))
            return { names, itself };
        return { names };
    }

    std::vector<std::filesystem::path> directoriesOf(core::Environment const& environment,
                                                     ProgramRules const& rules)
    {
        auto result = std::vector<std::filesystem::path> {};
        auto const list = environment.get("PATH").value_or("");
        for (auto const part: std::views::split(list, rules.listSeparator))
            if (auto const text = std::string_view { part }; !text.empty())
                if (auto directory = core::pathFromUtf8(text))
                    result.push_back(*std::move(directory));
        return result;
    }
} // namespace

ProgramRules windowsProgramRules() noexcept
{
    return { .separators = "/\\", .listSeparator = ';', .endings = WindowsEndings };
}

ProgramRules nativeProgramRules() noexcept
{
    return std::filesystem::path::preferred_separator == '/' ? ProgramRules {} : windowsProgramRules();
}

bool isProgramPath(std::string_view name, ProgramRules const& rules) noexcept
{
    return name.find_first_of(rules.separators) != std::string_view::npos;
}

bool isEndoScript(std::string_view file) noexcept
{
    return hasEnding(file, ".endo");
}

std::vector<std::filesystem::path> locatePrograms(std::string_view name,
                                                  core::Environment const& environment,
                                                  core::platform::FileSystem const& files,
                                                  ProgramRules const& rules,
                                                  SearchExtent extent)
{
    // The system would end the name at the code point 0, and find another program.
    if (name.contains('\0'))
        return {};
    if (rules.known != nullptr && !isProgramPath(name, rules))
    {
        auto const program = rules.known->find(name);
        return program != rules.known->end() ? std::vector { program->second }
                                             : std::vector<std::filesystem::path> {};
    }
    auto const directories = isProgramPath(name, rules) ? std::vector { std::filesystem::path {} }
                                                        : directoriesOf(environment, rules);
    auto const isProgram = [&](std::string_view fileName, std::filesystem::path const& path) {
        return files.isExecutableFile(path)
               || (rules.scripts == ScriptRule::RunByEndo && isEndoScript(fileName)
                   && files.isRegularFile(path));
    };
    // At most one match per directory.
    auto const findIn = [&](std::filesystem::path const& directory,
                            std::span<std::string const> names) -> std::optional<std::filesystem::path> {
        for (auto const& fileName: names)
            if (auto const file = core::pathFromUtf8(fileName);
                file && isProgram(fileName, directory / *file))
                return directory / *file;
        return std::nullopt;
    };

    auto result = std::vector<std::filesystem::path> {};
    for (auto const& names: fileNames(name, environment, rules))
    {
        for (auto const& directory: directories)
        {
            auto program = findIn(directory, names);
            if (!program)
                continue;
            result.push_back(*std::move(program));
            if (extent == SearchExtent::First)
                return result;
        }
        if (!result.empty())
            break;
    }
    return result;
}

std::vector<std::filesystem::path> pathDirectories(core::Environment const& env)
{
    return directoriesOf(env, nativeProgramRules());
}

std::vector<std::string> executableExtensions(core::Environment const& env)
{
    return endingsOf(env, nativeProgramRules());
}

std::vector<std::string> searchPath(core::Environment const& env,
                                    core::platform::FileSystem const& files,
                                    std::string_view name,
                                    SearchExtent extent)
{
    auto result = std::vector<std::string> {};
    for (auto const& program: locatePrograms(name, env, files, nativeProgramRules(), extent))
        result.push_back(core::platform::normalizePath(program));
    return result;
}

std::expected<std::filesystem::path, ProgramSearchError> findProgram(core::Environment const& env,
                                                                     core::platform::FileSystem const& files,
                                                                     std::string const& name)
{
    auto rules = nativeProgramRules();
    if (isProgramPath(name, rules))
        // Endo runs these in its own process, so they need no permission to be executed.
        rules.scripts = ScriptRule::RunByEndo;
    else if (!env.get("PATH"))
        return std::unexpected(ProgramSearchError::NoPath);
    auto found = locatePrograms(name, env, files, rules, SearchExtent::First);
    if (found.empty())
        return std::unexpected(ProgramSearchError::NotFound);
    // The system starts only programs with its own separators in every case.
    return std::move(found.front().make_preferred());
}

} // namespace endo::platform
