// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>
#include <core/platform/PathUtils.hpp>

#include <array>

#include <platform/ProgramSearch.hpp>

namespace endo::platform
{

namespace
{
#if defined(_WIN32)
    constexpr auto PathSeparator = ';';

    /// Executable extensions used when %PATHEXT% is unset, empty, or all-blank. Lower-cased
    /// because Windows path comparison is case-insensitive and isExecutableFile() ignores case.
    constexpr std::array<std::string_view, 5> DefaultPathExt { ".exe", ".cmd", ".bat", ".com", ".ps1" };

    /// Trims leading/trailing ASCII whitespace from @p value.
    constexpr std::string_view trim(std::string_view value) noexcept
    {
        value = core::trimRight(value);
        while (!value.empty() && std::string_view(" \t\r\n").find(value.front()) != std::string_view::npos)
            value.remove_prefix(1);
        return value;
    }

    /// Returns the PATHEXT extension list, skipping empty/blank tokens (e.g. from a stray
    /// ";;") and falling back to DefaultPathExt when none remain — an empty token would
    /// otherwise re-introduce the bare-name probe and let an extensionless shim shadow the
    /// real executable.
    ///
    /// Entries are lower-cased. Windows ships PATHEXT upper-cased (".COM;.EXE;..."), and
    /// callers that *compare* an extension against this list need one canonical case;
    /// callers that build file names from it are unaffected, since the filesystem is
    /// case-insensitive.
    std::vector<std::string> pathExtList(core::Environment const& env)
    {
        auto extensions = std::vector<std::string> {};
        if (auto const pathext = env.get("PATHEXT"))
            for (auto const& raw: core::split(*pathext, ';'))
                if (auto const ext = trim(raw); !ext.empty())
                    extensions.emplace_back(core::toLower(std::string(ext)));

        if (extensions.empty())
            for (auto const& ext: DefaultPathExt)
                extensions.emplace_back(ext);

        return extensions;
    }
#else
    constexpr auto PathSeparator = ':';
#endif

    /// @return The file names that @p command may stand for in a directory, in the order to try them.
    std::vector<std::string> candidateNames([[maybe_unused]] core::Environment const& env,
                                            std::string_view command)
    {
#if !defined(_WIN32)
        return { std::string(command) };
#else
        // cmd.exe / PowerShell semantics: a name typed *with* an extension is used verbatim and
        // PATHEXT is not applied; a bare name is expanded only to "command + ext" for each
        // PATHEXT entry, and the extensionless name itself is never probed. The latter is what
        // stops an extensionless "docker" shim from shadowing the real "docker.exe".
        if (std::filesystem::path(command).has_extension())
            return { std::string(command) };

        auto names = std::vector<std::string> {};
        for (auto const& ext: pathExtList(env))
            names.emplace_back(std::string(command) + ext);
        return names;
#endif
    }
} // namespace

std::vector<std::filesystem::path> pathDirectories(core::Environment const& env)
{
    auto directories = std::vector<std::filesystem::path> {};
    if (auto const path = env.get("PATH"))
        for (auto const& directory: core::split(*path, PathSeparator))
            if (!directory.empty())
                directories.emplace_back(directory);
    return directories;
}

std::vector<std::string> executableExtensions([[maybe_unused]] core::Environment const& env)
{
#if defined(_WIN32)
    return pathExtList(env);
#else
    return {};
#endif
}

std::vector<std::string> searchPath(core::Environment const& env,
                                    core::platform::FileSystem const& files,
                                    std::string_view name,
                                    SearchExtent extent)
{
    // Candidate file names are independent of the PATH directory, so compute them once.
    auto const names = candidateNames(env, name);
    auto results = std::vector<std::string> {};
    for (auto const& directory: pathDirectories(env))
    {
        if (!files.exists(directory) || !files.isDirectory(directory))
            continue;
        for (auto const& candidateName: names)
        {
            auto const candidate = directory / candidateName;
            if (!files.isExecutableFile(candidate))
                continue;
#if defined(_WIN32)
            results.push_back(core::platform::normalizePath(candidate));
#else
            results.push_back(candidate.string());
#endif
            if (extent == SearchExtent::First)
                return results;
            break; // At most one match per PATH directory
        }
    }
    return results;
}

std::expected<std::filesystem::path, ProgramSearchError> findProgram(core::Environment const& env,
                                                                     core::platform::FileSystem const& files,
                                                                     std::string const& name)
{
    auto path = std::filesystem::path(name);

    // Absolute path or explicitly relative path (contains a directory separator).
    if (path.is_absolute() || name.contains('/')
#if defined(_WIN32)
        || name.contains('\\')
#endif
    )
    {
#if defined(_WIN32)
        // Normalize separators to the native form so forward-slash drive-letter
        // and UNC paths (e.g. "X:/dir/tool.exe", "//server/share/tool.exe") that a
        // user may quote resolve reliably via GetFileAttributesW and, once
        // resolved, spawn via CreateProcessW.
        path.make_preferred();
#endif
        // Native programs must be executable. Endo scripts are run in-process
        // (see ProcessExecution.cpp) and therefore carry no execute bit, so accept
        // an existing .endo regular file or symlink even when it is not executable.
        if (files.isExecutableFile(path))
        {
            return path;
        }
        if (path.extension() == ".endo" && files.exists(path)
            && (files.isRegularFile(path) || files.isSymlink(path)))
        {
            return path;
        }
        return std::unexpected(ProgramSearchError::NotFound);
    }

    if (!env.get("PATH").has_value())
        return std::unexpected(ProgramSearchError::NoPath);
    auto const found = searchPath(env, files, name, SearchExtent::First);
    if (found.empty())
        return std::unexpected(ProgramSearchError::NotFound);
    return found.front();
}

} // namespace endo::platform
