// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <http/HttpClient.hpp>

#include <core/platform/FileSystem.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include <runtime/natives/Clock.hpp>

namespace endo::runtime::natives
{

/// Downloads files.
class Downloader
{
  public:
    Downloader() = default;
    Downloader(Downloader const&) = delete;
    Downloader(Downloader&&) = delete;
    Downloader& operator=(Downloader const&) = delete;
    Downloader& operator=(Downloader&&) = delete;
    virtual ~Downloader() = default;

    /// Writes what a server answers into a file. After an error, a part of it can be left.
    /// @param url What to download.
    /// @param file The file, which is made or replaced.
    /// @param stop Is asked again and again. The download fails when it is to stop.
    /// @return The status of the answer, or why there is none.
    [[nodiscard]] virtual std::expected<int64_t, std::string> download(std::string const& url,
                                                                       std::filesystem::path const& file,
                                                                       StopQuestion const& stop) = 0;
};

/// Downloads over HTTP.
class HttpDownloader final: public Downloader
{
  public:
    /// @param client Must outlive this object.
    explicit HttpDownloader(http::HttpClient const& client) noexcept: _client { &client } {}

    [[nodiscard]] std::expected<int64_t, std::string> download(std::string const& url,
                                                               std::filesystem::path const& file,
                                                               StopQuestion const& stop) override;

  private:
    http::HttpClient const* _client; ///< Never null.
};

/// `fetch`.
class Fetcher
{
  public:
    /// What the function works with. All of it must outlive the object.
    struct Dependencies
    {
        Downloader& downloader;                            ///< Gets the file.
        core::platform::FileSystem const& files;           ///< Puts it in its place.
        core::platform::WorkingDirectory const& directory; ///< Where that is.
        RandomNumbers& random;                             ///< For new names.
    };

    /// @param dependencies What the function works with.
    explicit Fetcher(Dependencies const& dependencies) noexcept: _dependencies { dependencies } {}

    /// Downloads a URL into the working directory. Only a complete file gets its name there.
    /// @param url What to download.
    /// @param stop Is asked again and again during the download.
    /// @return Nothing if it was stopped; otherwise the name of the file, or why it failed.
    [[nodiscard]] std::optional<std::expected<std::string, std::string>> fetch(std::string_view url,
                                                                               StopQuestion const& stop);

  private:
    /// @return A name that begins with `fetch_` and that nothing in @p directory has.
    [[nodiscard]] std::string newName(std::filesystem::path const& directory);

    Dependencies _dependencies; ///< What the function works with.
};

} // namespace endo::runtime::natives
