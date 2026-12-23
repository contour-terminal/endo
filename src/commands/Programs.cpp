// SPDX-License-Identifier: Apache-2.0
#include <core/platform/PathUtils.hpp>

#include <algorithm>
#include <array>
#include <ranges>
#include <string>
#include <vector>

#include <commands/Programs.hpp>
#include <commands/SystemText.hpp>

namespace endo::commands
{

namespace
{
    /// What Windows itself has in `PATHEXT` for programs.
    constexpr auto WindowsEndings = std::array<std::string_view, 4> { ".com", ".exe", ".bat", ".cmd" };

    /// Whether @p name is more than @p ending and ends with it, whatever the case.
    bool hasEnding(std::string_view name, std::string_view ending)
    {
        return name.size() > ending.size()
               && core::platform::equalsCaseInsensitive(name.substr(name.size() - ending.size()), ending);
    }

    /// The names of the files that can be meant by the name of a program.
    std::vector<std::string> fileNames(std::string_view name,
                                       core::Environment const& environment,
                                       ProgramRules const& rules)
    {
        if (rules.endings.empty() || isEndoScript(name))
            return { std::string { name } };

        auto endings = std::vector<std::string> {};
        auto const listed = environment.get("PATHEXT").value_or("");
        for (auto const part: std::views::split(listed, ';'))
            if (auto const ending = std::string_view { part }; ending.starts_with('.'))
                endings.emplace_back(ending);
        if (endings.empty())
            endings.assign(rules.endings.begin(), rules.endings.end());

        if (std::ranges::any_of(endings, [&](auto const& ending) { return hasEnding(name, ending); }))
            return { std::string { name } };
        for (auto& ending: endings)
            ending.insert(0, name);
        return endings;
    }
} // namespace

ProgramRules nativeProgramRules() noexcept
{
    if (NativePathStyle == PathStyle::Windows)
        return { .pathStyle = PathStyle::Windows, .endings = WindowsEndings };
    return {};
}

bool isProgramPath(std::string_view name, PathStyle style) noexcept
{
    return name.contains('/') || (style == PathStyle::Windows && name.contains('\\'));
}

bool isEndoScript(std::string_view file) noexcept
{
    return hasEnding(file, ".endo");
}

std::optional<std::filesystem::path> findProgram(std::string_view name,
                                                 core::Environment const& environment,
                                                 core::platform::FileSystem const& files,
                                                 ProgramRules const& rules)
{
    auto const names = fileNames(name, environment, rules);
    auto const findIn = [&](std::filesystem::path const& directory) -> std::optional<std::filesystem::path> {
        for (auto const& fileName: names)
        {
            auto const file = toSystemPath(fileName);
            if (!file)
                continue;
            auto path = directory / *file;
            if (files.isExecutableFile(path)
                || (rules.scripts == ScriptRule::RunByEndo && isEndoScript(fileName)
                    && files.isRegularFile(path)))
                return path;
        }
        return std::nullopt;
    };

    if (isProgramPath(name, rules.pathStyle))
        return findIn({});
    auto const path = environment.get("PATH").value_or("");
    for (auto const part: std::views::split(path, rules.pathStyle == PathStyle::Windows ? ';' : ':'))
    {
        auto const text = std::string_view { part };
        auto const directory = text.empty() ? std::nullopt : toSystemPath(text);
        if (!directory)
            continue;
        if (auto program = findIn(*directory))
            return program;
    }
    return std::nullopt;
}

} // namespace endo::commands
