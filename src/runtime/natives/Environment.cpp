// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <format>
#include <tuple>
#include <utility>

#include <runtime/natives/Environment.hpp>
#include <runtime/natives/SystemText.hpp>

namespace endo::runtime::natives
{

namespace
{
    /// The variables that can name the directory for temporary files. The first one wins.
    constexpr auto TemporaryDirectoryVariables =
        std::array<std::string_view, 4> { "TMPDIR", "TMP", "TEMP", "TEMPDIR" };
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
    return commands::findProgram(name, *_variables, *_files, rules());
}

bool Environment::isPath(std::string_view name) const
{
    return commands::isProgramPath(name, rules().pathStyle);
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

commands::ProgramRules Environment::rules() const
{
    return { .pathStyle = _conventions.pathStyle == PathStyle::Windows ? commands::PathStyle::Windows
                                                                       : commands::PathStyle::Posix,
             .endings = _conventions.programEndings };
}

} // namespace endo::runtime::natives
