// SPDX-License-Identifier: Apache-2.0
#include <http/LocalTcpListener.hpp>

#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <runtime/natives/Fetch.hpp>

using namespace endo::runtime;
using namespace std::string_view_literals;

namespace
{

/// Writes a part of a file, asks whether to stop, and then answers as the test wants.
class FakeDownloader final: public natives::Downloader
{
  public:
    explicit FakeDownloader(core::platform::FileSystem const& files) noexcept: _files { &files } {}

    [[nodiscard]] std::expected<int64_t, std::string> download(std::string const& /*url*/,
                                                               std::filesystem::path const& file,
                                                               natives::StopQuestion const& stop) override
    {
        REQUIRE(_files->writeFile(file, "new"));
        if (stop())
            return std::unexpected("aborted");
        return answer;
    }

    std::expected<int64_t, std::string> answer = 200; ///< The status, or why there is none.

  private:
    core::platform::FileSystem const* _files;
};

bool goOn()
{
    return false;
}

/// A working directory of its own for each test, with the file `old`.
struct Fixture
{
    core::testing::ScopedTempDir directory { "endo_natives_fetch" };
    core::platform::NativeFileSystem files;
    core::platform::testing::TestWorkingDirectory workingDirectory { directory.string() };
    natives::RandomNumbers random { core::systemRandom() };
    FakeDownloader downloader { files };
    natives::Fetcher fetcher {
        { .downloader = downloader, .files = files, .directory = workingDirectory, .random = random }
    };

    Fixture() { REQUIRE(files.writeFile(directory / "old", "old")); }

    /// Whether `old` is as it was and the only file.
    [[nodiscard]] bool isUntouched() const
    {
        auto const entries = files.listDirectory(directory.path());
        return entries && entries->size() == 1 && files.readFile(directory / "old") == "old";
    }
};

} // namespace

TEST_CASE("natives.Fetch.success")
{
    auto fixture = Fixture {};
    CHECK(fixture.fetcher.fetch("http://host/a/old?b=/c#d", goOn) == "old");
    CHECK(fixture.files.readFile(fixture.directory / "old") == "new");

    for (auto const url: { "http://host"sv, "http://host/a/"sv, "http://host?b=/c"sv })
    {
        INFO(url);
        auto const name = fixture.fetcher.fetch(url, goOn);
        REQUIRE(name);
        REQUIRE(*name);
        CHECK((*name)->starts_with("fetch_"));
        CHECK(fixture.files.readFile(fixture.directory / **name) == "new");
    }
    CHECK(fixture.files.listDirectory(fixture.directory.path())->size() == 4);
}

TEST_CASE("natives.Fetch.failure")
{
    auto fixture = Fixture {};
    for (auto const& answer:
         std::vector<std::expected<int64_t, std::string>> { std::unexpected("no connection"), 199, 300, 404 })
    {
        fixture.downloader.answer = answer;
        auto const result = fixture.fetcher.fetch("http://host/old", goOn);
        REQUIRE(result);
        CHECK_FALSE(*result);
        CHECK(fixture.isUntouched());
    }

    // A name that leads out of the working directory cannot be written.
    fixture.downloader.answer = 200;
    auto const outside = fixture.fetcher.fetch("http://host/..", goOn);
    REQUIRE(outside);
    CHECK_FALSE(*outside);
    CHECK(fixture.isUntouched());
}

TEST_CASE("natives.Fetch.stop")
{
    auto fixture = Fixture {};
    CHECK_FALSE(fixture.fetcher.fetch("http://host/old", [] { return true; }));
    CHECK(fixture.isUntouched());
}

TEST_CASE("natives.Fetch.httpDownloader")
{
    // The client refuses this without using the network.
    auto const fixture = Fixture {};
    auto const client = endo::http::HttpClient {};
    auto downloader = natives::HttpDownloader { client };
    CHECK_FALSE(downloader.download("unknown://host/a", fixture.directory / "a", goOn));
    CHECK(fixture.isUntouched());
}

TEST_CASE("natives.Fetch.httpDownloader.stop")
{
    // This server, on the own computer, takes the connection but never answers.
    auto listener = endo::http::LocalTcpListener {};
    auto const port = listener.start();
    REQUIRE(port.has_value());
    auto const fixture = Fixture {};
    auto const client = endo::http::HttpClient {};
    auto downloader = natives::HttpDownloader { client };
    auto questions = 0;
    CHECK_FALSE(downloader.download(std::format("http://127.0.0.1:{}/a", *port),
                                    fixture.directory / "a",
                                    [&] { return ++questions == 2; }));
    CHECK(questions == 2);
    CHECK(fixture.isUntouched());
}
