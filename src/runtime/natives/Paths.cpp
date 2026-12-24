// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <runtime/natives/Paths.hpp>

namespace endo::runtime::natives
{

namespace
{
    /// The length of `C:`. A server is longer.
    constexpr auto DriveSize = std::size_t { 2 };

    /// The characters that separate the parts of a path.
    std::string_view separatorsOf(PathStyle style)
    {
        return style == PathStyle::Windows ? "\\/" : "/";
    }

    /// Whether @p character is a letter that can name a drive.
    bool isDriveLetter(char character)
    {
        return ('a' <= character && character <= 'z') || ('A' <= character && character <= 'Z');
    }

    /// A path in its three pieces.
    struct Pieces
    {
        std::string_view device; ///< On Windows `C:` or `\\server\share`, if there.
        std::string_view root;   ///< The separators behind that.
        std::string_view parts;  ///< The rest, which does not start with a separator.
    };

    /// Whether @p device is a server and not a drive.
    bool isServer(std::string_view device)
    {
        return device.size() > DriveSize;
    }

    /// Where the first of @p characters is in @p text, or its size.
    std::size_t findOrSize(std::string_view text, std::string_view characters, std::size_t start = 0)
    {
        return std::min(text.find_first_of(characters, start), text.size());
    }

    Pieces piecesOf(PathStyle style, std::string_view path)
    {
        auto const separators = separatorsOf(style);
        auto deviceSize = std::size_t { 0 };
        if (style == PathStyle::Windows)
        {
            if (path.size() >= DriveSize && isDriveLetter(path[0]) && path[1] == ':')
            {
                deviceSize = DriveSize;
            }
            else if (path.find_first_not_of(separators) == 2)
            {
                // The share belongs to the server, and so does the drive in `\\?\C:`.
                deviceSize = findOrSize(path, separators, 2);
                auto const share = path.find_first_not_of(separators, deviceSize);
                if (share != std::string_view::npos)
                    deviceSize = findOrSize(path, separators, share);
            }
        }
        auto const behind = path.substr(deviceSize);
        auto const rootSize = std::min(behind.find_first_not_of(separators), behind.size());
        return Pieces { .device = path.substr(0, deviceSize),
                        .root = behind.substr(0, rootSize),
                        .parts = behind.substr(rootSize) };
    }

    /// The parts of @p text that are not empty.
    std::vector<std::string_view> partsOf(PathStyle style, std::string_view text)
    {
        auto parts = std::vector<std::string_view> {};
        while (!text.empty())
        {
            auto const part = text.substr(0, findOrSize(text, separatorsOf(style)));
            text.remove_prefix(std::min(part.size() + 1, text.size()));
            if (!part.empty())
                parts.push_back(part);
        }
        return parts;
    }

    /// Appends @p parts to @p path, with separators between them.
    void appendParts(PathStyle style, std::string& path, std::span<std::string_view const> parts)
    {
        auto separator = std::string_view {};
        for (auto const& part: parts)
        {
            path += separator;
            path += part;
            separator = pathSeparator(style);
        }
    }

    /// @p text without the separators at its end.
    std::string_view withoutEnd(PathStyle style, std::string_view text)
    {
        // Without another character, npos + 1 is 0.
        return text.substr(0, text.find_last_not_of(separatorsOf(style)) + 1);
    }
} // namespace

std::string pathJoin(PathStyle style, std::string_view first, std::string_view second)
{
    auto const pieces = piecesOf(style, second);
    // A path with another drive cannot be seen from the first one, even if it is not absolute.
    if (first.empty() || !pieces.device.empty() || pathIsAbsolute(style, second))
        return std::string { second };
    // On Windows, a path from the root without a drive is on the drive of the first one.
    auto const device = piecesOf(style, first).device;
    auto result = std::string { pieces.root.empty() ? first : device };
    // `C:` is the current directory on this drive, and `C:\` would be its root.
    auto const isOnlyDrive = first == device && !isServer(device);
    // On Windows, a `\` in front of `*` or `?` makes it ordinary in a pattern. No name begins with them.
    auto const isPattern =
        style == PathStyle::Windows && (second.starts_with('*') || second.starts_with('?'));
    if (pieces.root.empty() && !isOnlyDrive)
    {
        if (!separatorsOf(style).contains(result.back()))
            result += isPattern ? std::string_view { "/" } : pathSeparator(style);
        else if (isPattern)
            result.back() = '/';
    }
    result += second;
    return result;
}

std::string pathDirname(PathStyle style, std::string_view path)
{
    auto const [device, root, parts] = piecesOf(style, path);
    auto const start = path.substr(0, device.size() + root.size());
    auto const inner = withoutEnd(style, parts);
    // Without a separator, npos + 1 is 0.
    auto const parent = withoutEnd(style, inner.substr(0, inner.find_last_of(separatorsOf(style)) + 1));
    if (parent.empty())
        return std::string { start.substr(0, device.size() + std::min(root.size(), std::size_t { 1 })) };
    return std::string { path.substr(0, start.size() + parent.size()) };
}

std::string pathBasename(PathStyle style, std::string_view path)
{
    auto const parts = withoutEnd(style, piecesOf(style, path).parts);
    return std::string { parts.substr(parts.find_last_of(separatorsOf(style)) + 1) };
}

std::string pathNormalize(PathStyle style, std::string_view path)
{
    if (path.empty())
        return {};
    auto const pieces = piecesOf(style, path);
    auto kept = std::vector<std::string_view> {};
    for (auto const& part: partsOf(style, pieces.parts))
    {
        if (part == ".")
            continue;
        if (part != "..")
            kept.push_back(part);
        else if (!kept.empty() && kept.back() != "..")
            kept.pop_back();
        else if (pieces.root.empty())
            kept.push_back(part);
    }

    auto const separator = pathSeparator(style);
    auto result = std::string {};
    if (isServer(pieces.device))
        result.append(separator).append(separator);
    appendParts(style, result, partsOf(style, pieces.device));
    if (!pieces.root.empty())
        result += separator;
    appendParts(style, result, kept);
    if (!kept.empty() && separatorsOf(style).contains(path.back()))
        result += separator;
    // `a\..\C:\b` must not become an absolute path.
    if (pieces.device.empty() && !piecesOf(style, result).device.empty())
        result.insert(0, std::string { "." }.append(separator));
    return result.empty() ? "." : result;
}

bool pathIsAbsolute(PathStyle style, std::string_view path)
{
    auto const pieces = piecesOf(style, path);
    if (style == PathStyle::Posix)
        return !pieces.root.empty();
    return isServer(pieces.device) || (!pieces.device.empty() && !pieces.root.empty());
}

std::string_view pathSeparator(PathStyle style)
{
    return style == PathStyle::Windows ? "\\" : "/";
}

std::string_view pathDelimiter(PathStyle style)
{
    return style == PathStyle::Windows ? ";" : ":";
}

} // namespace endo::runtime::natives
