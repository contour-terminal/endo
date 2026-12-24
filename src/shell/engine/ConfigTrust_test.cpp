// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/ConfigTrust.hpp>

#include <core/platform/NativeFileSystem.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <filesystem>
#include <format>
#include <fstream>
#include <ranges>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace endo::engine;
using endo::frontend::NeededFile;

namespace
{

using Files = std::vector<NeededFile>;

NeededFile file(std::filesystem::path path, std::string text)
{
    return { .path = std::move(path), .text = std::move(text) };
}

TrustEntry allowed(std::string const& text)
{
    return { .hash = core::Sha256::hash(std::as_bytes(std::span { text })),
             .decision = TrustDecision::Allowed };
}

} // namespace

TEST_CASE("ConfigTrust.hash")
{
    auto const folder = std::filesystem::path { "/work" };
    auto const hash = hashOf(folder, Files { file(folder / "a", "one"), file(folder / "b", "two") });
    CHECK(hash == hashOf("/other", Files { file("/other/a", "one"), file("/other/b", "two") }));

    // Nothing can move between files, paths and texts, or be left out.
    CHECK(hash != hashOf(folder, Files { file(folder / "a", "onetwo"), file(folder / "b", "") }));
    CHECK(hash != hashOf(folder, Files { file(folder / "ao", "ne"), file(folder / "b", "two") }));
    CHECK(hash != hashOf(folder, Files { file(folder / "b", "two"), file(folder / "a", "one") }));
    CHECK(hash != hashOf(folder, Files { file(folder / "a", "one") }));
    CHECK(hash != hashOf(folder, Files { file("/a", "one"), file(folder / "b", "two") }));
}

TEST_CASE("ConfigTrust.paths")
{
    auto const directory = core::testing::ScopedTempDir { "endo_trust" };
    auto const files = core::platform::NativeFileSystem {};
    auto const root = files.weaklyCanonical(directory.path());
    std::filesystem::create_directories(root / "real");
    std::ofstream { root / "real" / "config" } << "text";
    CHECK(configPath(files, directory / "real" / "." / "config") == root / "real" / "config");
    // The name of the file with the decision depends on each character, so there is one spelling only. A
    // comparison of paths would take `/` and `\` for the same.
    CHECK(configPath(files, (directory / "real" / "config").generic_string()).native()
          == (root / "real" / "config").native());
#if !defined(_WIN32)
    std::filesystem::create_directories(root / "other");
    std::filesystem::create_directory_symlink(root / "real", root / "same");
    std::filesystem::create_symlink(root / "real" / "config", root / "other" / "config");
    CHECK(configPath(files, root / "same" / "config") == root / "real" / "config");
    CHECK(configPath(files, root / "other" / "config") == root / "other" / "config");
#endif
}

TEST_CASE("ConfigTrust.folder")
{
    auto const directory = core::testing::ScopedTempDir { "endo_trust" };
    auto const files = core::platform::NativeFileSystem {};
    auto const folder = directory / "config" / "trust";
    auto store = TrustFolder { files, folder };
    CHECK(store.find("/a") == std::nullopt);
    CHECK(store.list() == std::vector<ListedTrust> {});
    CHECK(store.forget("/a") == false);

    REQUIRE(store.keep("/b", allowed("1")).has_value());
    REQUIRE(store.keep("/a", { .hash = allowed("2").hash, .decision = TrustDecision::Denied }).has_value());
    auto const again = TrustFolder { files, folder };
    CHECK(again.find("/b") == allowed("1"));
    CHECK(again.list()
          == std::vector { ListedTrust { .config = "/a", .decision = TrustDecision::Denied },
                           ListedTrust { .config = "/b", .decision = TrustDecision::Allowed } });
    REQUIRE(store.keep("/b", allowed("3")).has_value());
    CHECK(again.find("/b") == allowed("3"));
    CHECK(store.forget("/b") == true);
    CHECK(again.find("/b") == std::nullopt);
}

TEST_CASE("ConfigTrust.damaged_files_allow_nothing")
{
    auto const directory = core::testing::ScopedTempDir { "endo_trust" };
    auto const files = core::platform::NativeFileSystem {};
    auto store = TrustFolder { files, directory.path() };
    REQUIRE(store.keep("/a", allowed("1")).has_value());
    auto const file = std::filesystem::directory_iterator { directory.path() }->path();
    auto const good = files.readFile(file).value();
    for (auto const& text: { std::string {},
                             std::string { "[]" },
                             good.substr(0, good.size() / 2),
                             std::string { R"({"config": "/a", "sha256": "00", "decision": "allowed"})" },
                             std::string { R"({"config": "/a", "sha256": 1, "decision": "allowed"})" } })
    {
        INFO(text);
        REQUIRE(files.writeFile(file, text).has_value());
        CHECK_FALSE(store.find("/a").has_value());
    }
    // A new decision repairs it.
    REQUIRE(store.keep("/a", allowed("2")).has_value());
    CHECK(store.find("/a") == allowed("2"));
}

TEST_CASE("ConfigTrust.two_shells")
{
    auto const directory = core::testing::ScopedTempDir { "endo_trust" };
    auto const files = core::platform::NativeFileSystem {};
    constexpr auto Count = 30;
    auto failures = std::atomic<int> { 0 };
    {
        auto shells = std::vector<std::jthread> {};
        for (auto const shell: { 1, 2 })
            shells.emplace_back([&, shell] {
                auto store = TrustFolder { files, directory / "trust" };
                for (auto const number: std::views::iota(0, Count))
                    if (!store.keep(std::format("/{}/{}", shell, number), allowed(std::format("{}", number))))
                        ++failures;
            });
    }
    CHECK(failures == 0);
    auto const store = TrustFolder { files, directory / "trust" };
    CHECK(store.list().value().size() == 2 * Count);

#if !defined(_WIN32)
    // Both about the same config: one of them wins, and no reader sees anything else.
    {
        auto shells = std::vector<std::jthread> {};
        for (auto const* const text: { "one", "two" })
            shells.emplace_back([&, text] {
                auto mine = TrustFolder { files, directory / "trust" };
                for ([[maybe_unused]] auto const number: std::views::iota(0, Count))
                {
                    if (!mine.keep("/same", allowed(text)))
                        ++failures;
                    auto const found = mine.find("/same");
                    if (found != allowed("one") && found != allowed("two"))
                        ++failures;
                }
            });
    }
    CHECK(failures == 0);
#endif
}
