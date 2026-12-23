// SPDX-License-Identifier: Apache-2.0
#include "CommandResolver.hpp"

#include <endo-language/builtins/BuiltinSignatures.hpp>

#include <core/Environment.hpp>

#include <filesystem>

#include <platform/ProgramSearch.hpp>

namespace endo
{

CommandResolver::CommandResolver(core::Environment const& env, core::platform::FileSystem const& fs):
    _env(env), _fs(fs)
{
}

CommandInfo CommandResolver::resolve(std::string_view command) const
{
    if (command.empty())
        return { .type = CommandType::NotFound, .tooltip = "command not found" };

    // Check for builtins first
    auto const& builtins = builtinNames();
    if (builtins.count(std::string(command)))
        return { .type = CommandType::Builtin, .tooltip = "shell builtin" };

    // TODO: Check for aliases when implemented
    // For now, aliases are a placeholder

    // Search PATH for executable
    refreshCacheIfNeeded();

    auto const cmdStr = std::string(command);
    auto it = _pathCache.find(cmdStr);
    if (it != _pathCache.end())
    {
        if (it->second.empty())
            return { .type = CommandType::NotFound, .tooltip = "command not found" };
        return { .type = CommandType::External, .tooltip = it->second };
    }

    // Not in cache, search PATH
    auto const path = findInPath(command);
    _pathCache[cmdStr] = path;

    if (path.empty())
        return { .type = CommandType::NotFound, .tooltip = "command not found" };
    return { .type = CommandType::External, .tooltip = path };
}

void CommandResolver::invalidateCache()
{
    _cacheKey.clear();
    _pathCache.clear();
}

std::vector<std::string> CommandResolver::executableExtensions(core::Environment const& env)
{
    return platform::executableExtensions(env);
}

std::string CommandResolver::findInPath(std::string_view command) const
{
    auto const matches = platform::searchPath(_env, _fs, command, platform::SearchExtent::First);
    return matches.empty() ? std::string {} : matches.front();
}

std::vector<std::string> CommandResolver::findAllInPath(std::string_view command) const
{
    return platform::searchPath(_env, _fs, command, platform::SearchExtent::All);
}

void CommandResolver::refreshCacheIfNeeded() const
{
    auto const currentKey = resolutionCacheKey(_env);

    if (currentKey != _cacheKey)
    {
        _cacheKey = currentKey;
        _pathCache.clear();
    }
}

std::string CommandResolver::resolutionCacheKey(core::Environment const& env)
{
    auto key = env.get("PATH").value_or(std::string {});
#if defined(_WIN32)
    // PATHEXT also governs resolution on Windows, so a change to it must invalidate the
    // cache too. '\x1f' (unit separator) cannot occur in a PATH/PATHEXT value.
    key.append("\x1f").append(env.get("PATHEXT").value_or(std::string {}));
#endif
    return key;
}

std::vector<std::filesystem::path> CommandResolver::pathDirectories(core::Environment const& env)
{
    return platform::pathDirectories(env);
}

std::set<std::string> const& CommandResolver::builtinNames()
{
    static auto const names = [] {
        auto const builtins = userFacingBuiltins();
        auto result = std::set<std::string>();
        for (auto const& info: builtins)
            result.insert(info.name);
        return result;
    }();
    return names;
}

} // namespace endo
