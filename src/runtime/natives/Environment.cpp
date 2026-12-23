// SPDX-License-Identifier: Apache-2.0
#include <core/platform/PathUtils.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>

#include <runtime/natives/Environment.hpp>
#include <runtime/natives/SystemText.hpp>
#include <runtime/natives/Text.hpp>

namespace endo::runtime::natives
{

namespace
{
    /// The variables that can name the directory for temporary files. The first one wins.
    constexpr auto TemporaryDirectoryVariables =
        std::array<std::string_view, 4> { "TMPDIR", "TMP", "TEMP", "TEMPDIR" };

    /// A path from a variable, whose bytes may not be UTF-8.
    std::optional<std::filesystem::path> rawPath(std::string_view text)
    {
        return text.empty() ? std::nullopt : toSystemPath(text);
    }
} // namespace

Environment::Environment(core::platform::ProcessEnvironment& variables,
                         core::platform::FileSystem const& files,
                         SystemConventions conventions):
    _variables { &variables }, _files { &files }, _conventions { std::move(conventions) }
{
}

std::optional<std::string> Environment::get(std::string_view name) const
{
    if (!core::platform::isValidEnvironmentName(name))
        return std::nullopt;
    return _variables->get(name).transform(toValidUtf8);
}

std::expected<void, std::string> Environment::set(std::string_view name, std::string_view value)
{
    if (!core::platform::isValidEnvironmentName(name))
        return std::unexpected(std::format("cannot set the environment variable '{}': its name must not be "
                                           "empty or contain '=' or the code point 0",
                                           name));
    if (value.contains('\0'))
        return std::unexpected(std::format(
            "cannot set the environment variable '{}': its value must not contain the code point 0", name));
    auto const old = _variables->get(name);
    return _variables->setAndExport(name, value).transform_error([&](core::platform::PlatformError error) {
        // It can be set for endo itself, but not for the programs it starts. If this fails as well, there is
        // nothing left to try.
        std::ignore = old ? _variables->set(name, *old) : _variables->unset(name);
        return std::format(
            "cannot set the environment variable '{}': {}", name, core::platform::toString(error));
    });
}

std::optional<std::string> Environment::which(std::string_view name) const
{
    return findProgram(name).transform(fromSystemPath);
}

std::optional<std::filesystem::path> Environment::findProgram(std::string_view name) const
{
    auto const names = fileNames(name);
    auto const findIn = [&](std::filesystem::path const& directory) -> std::optional<std::filesystem::path> {
        for (auto const& fileName: names)
        {
            auto const file = toSystemPath(fileName);
            if (file && _files->isExecutableFile(directory / *file))
                return directory / *file;
        }
        return std::nullopt;
    };

    if (isPath(name))
        return findIn({});
    auto const path = _variables->get("PATH").value_or("");
    for (auto const part: std::views::split(path, pathDelimiter(_conventions.pathStyle)))
    {
        auto const directory = rawPath(std::string_view { part });
        if (!directory)
            continue;
        if (auto program = findIn(*directory))
            return program;
    }
    return std::nullopt;
}

bool Environment::isPath(std::string_view name) const
{
    // Windows takes a `/` as well.
    return name.contains('/') || name.contains(pathSeparator(_conventions.pathStyle));
}

std::string Environment::temporaryDirectory() const
{
    if (_conventions.temporaryDirectory)
        return toValidUtf8(_conventions.temporaryDirectory());
    for (auto const name: TemporaryDirectoryVariables)
    {
        auto value = get(name);
        if (value && !value->empty())
            return *std::move(value);
    }
    return "/tmp";
}

std::vector<std::string> Environment::fileNames(std::string_view name) const
{
    if (_conventions.programEndings.empty())
        return { std::string { name } };

    auto endings = split(";", get("PATHEXT").value_or(""));
    std::erase_if(endings, [](std::string const& ending) { return !ending.starts_with('.'); });
    if (endings.empty())
        endings.assign(_conventions.programEndings.begin(), _conventions.programEndings.end());

    auto const hasEnding = [&](std::string_view ending) {
        return name.size() > ending.size()
               && core::platform::equalsCaseInsensitive(name.substr(name.size() - ending.size()), ending);
    };
    if (std::ranges::any_of(endings, hasEnding))
        return { std::string { name } };
    for (auto& ending: endings)
        ending.insert(0, name);
    return endings;
}

} // namespace endo::runtime::natives
