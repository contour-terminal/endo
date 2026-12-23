// SPDX-License-Identifier: Apache-2.0
#include <cstddef>
#include <format>
#include <limits>
#include <tuple>
#include <utility>

#include <runtime/natives/Fetch.hpp>
#include <runtime/natives/SystemText.hpp>

namespace endo::runtime::natives
{

namespace
{
    /// Whether @p name is that of a file in a directory, and does not lead elsewhere.
    bool isFileName(std::string_view name)
    {
        auto const path = toSystemPath(name);
        return path && path->filename() == *path && name != "." && name != "..";
    }
} // namespace

std::expected<int64_t, std::string> HttpDownloader::download(std::string const& url,
                                                             std::filesystem::path const& file,
                                                             StopQuestion const& stop)
{
    auto request = http::HttpRequest {};
    request.url = url;
    request.progressCallback = [&stop](std::size_t /*total*/, std::size_t /*now*/) {
        return !stop();
    };
    try
    {
        return _client->download(request, file)
            .transform([](http::HttpResponse const& response) { return int64_t { response.statusCode }; })
            .transform_error([](http::HttpError const& error) { return error.message; });
    }
    catch (std::filesystem::filesystem_error const& error)
    {
        // The client removes the file after a failure, which can fail as well.
        return std::unexpected(error.code().message());
    }
}

std::optional<std::expected<std::string, std::string>> Fetcher::fetch(std::string_view url,
                                                                      StopQuestion const& stop)
{
    auto const failed = [&](std::string_view reason) {
        return std::expected<std::string, std::string> { std::unexpected(
            toValidUtf8(std::format("cannot fetch '{}': {}", url, reason))) };
    };

    if (url.contains('\0'))
        return failed("no URL can contain the code point 0");
    auto const directory = currentDirectory(_dependencies.directory);
    if (!directory)
        return failed(directory.error());
    // The function would look for the path behind a `/` of the query, so that is cut off here.
    auto const known = http::extractFilenameFromUrl(url.substr(0, url.find_first_of("?#")));
    auto name = known ? *known : newName(*directory);
    if (!isFileName(name))
        return failed(std::format("'{}' cannot be the name of a file", name));

    // Next to its place, so that it only has to be renamed.
    auto const& files = _dependencies.files;
    auto const partial = *directory / (newName(*directory) + ".part");
    auto isStopped = false;
    auto const status = _dependencies.downloader.download(std::string { url }, partial, [&] {
        isStopped = isStopped || stop();
        return isStopped;
    });
    auto const isComplete = !isStopped && status && *status >= 200 && *status <= 299;
    auto const placed =
        isComplete
            ? files.replaceFile(partial, *directory / *toSystemPath(name))
            : std::expected<void, std::string> { std::unexpected(
                  status ? std::format("the server answered with status {}", *status) : status.error()) };
    if (placed)
        return name;
    // There may be none. If it cannot be removed, nothing more can be done about it.
    std::ignore = files.remove(partial);
    if (isStopped)
        return std::nullopt;
    return failed(placed.error());
}

std::string Fetcher::newName(std::filesystem::path const& directory)
{
    while (true)
    {
        auto const number = _dependencies.random.between(0, std::numeric_limits<int64_t>::max());
        auto name = std::format("fetch_{:016x}", number);
        if (!_dependencies.files.exists(directory / name))
            return name;
    }
}

} // namespace endo::runtime::natives
