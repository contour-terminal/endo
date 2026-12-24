// SPDX-License-Identifier: Apache-2.0
#include <shell/completion/FileCompleter.hpp>

#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/PathUtils.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>

TEST_CASE("FileCompleter.prefix_match_scores_higher_than_fuzzy")
{
    // Create a temporary directory with "src" and "scripts" subdirectories
    auto fs = core::platform::testing::InMemoryFileSystem {};
    fs.addDirectory("/test/src");
    fs.addDirectory("/test/scripts");
    fs.setCurrentPath("/test");

    core::platform::testing::TestProcessEnvironment env;
    endo::FileCompleter completer(env, fs);

    // Complete "sr" - should match both "src" (prefix) and "scripts" (fuzzy)
    endo::CompletionContext context {
        .type = endo::CompletionContextType::FilePath,
        .prefix = "sr",
        .cursorPosition = 5,
        .fullInput = "cd sr",
    };

    auto results = completer.complete(context);

    // Verify results
    REQUIRE(results.size() == 2);

    // "src" should be first because it's a prefix match (higher score)
    // "scripts" should be second because it's only a fuzzy match
    CHECK(results[0].displayText == "src/");
    CHECK(results[1].displayText == "scripts/");

    // Prefix match should have higher score
    CHECK(results[0].score > results[1].score);

    // Prefix match should have empty matchPositions (no highlighting needed)
    CHECK(results[0].matchPositions.empty());

    // Fuzzy match should have matchPositions for 's' and 'r'
    CHECK_FALSE(results[1].matchPositions.empty());
}

TEST_CASE("FileCompleter.relative_prefix_stays_relative")
{
    // Regression: a relative nested prefix (e.g. "sub/it") must keep its relative
    // form in the completion. On Windows, canonicalizing the parent directory would
    // resolve it to an absolute path and rewrite the user's typed relative prefix.
    auto fs = core::platform::testing::InMemoryFileSystem {};
    fs.addFile("/test/sub/item.txt", "");
    fs.setCurrentPath("/test");

    core::platform::testing::TestProcessEnvironment env;
    endo::FileCompleter completer(env, fs);

    endo::CompletionContext context {
        .type = endo::CompletionContextType::FilePath,
        .prefix = "sub/it",
        .cursorPosition = 6,
        .fullInput = "cd sub/it",
    };
    auto const results = completer.complete(context);

    REQUIRE(results.size() == 1);
    CHECK(results[0].text == "sub/item.txt"); // Relative, not an absolute path.
}

#if defined(_WIN32)
TEST_CASE("FileCompleter.absolute_directory_corrects_case")
{
    // On case-insensitive filesystems, completing an absolute directory typed in the
    // wrong case must echo the on-disk capitalization (".../foo" -> ".../Foo/") rather
    // than the case the user typed.
    // Stays on the real filesystem: InMemoryFileSystem does not model case-insensitive
    // lookup, so an injected one would make this pass without testing anything.
    auto const tempDirGuard = core::testing::ScopedTempDir { "endo_case_completion" };
    auto const& tempDir = tempDirGuard.path();
    std::filesystem::create_directories(tempDir / "Foo");

    core::platform::testing::TestProcessEnvironment env;
    endo::FileCompleter completer(env, core::platform::NativeFileSystem::instance());

    // Type the directory in lower-case; it resolves case-insensitively to "Foo".
    auto const typed = core::platform::normalizePath((tempDir / "foo").string());
    endo::CompletionContext context {
        .type = endo::CompletionContextType::FilePath,
        .prefix = typed,
        .cursorPosition = typed.size() + 3,
        .fullInput = "cd " + typed,
    };
    auto const results = completer.complete(context);

    REQUIRE(results.size() == 1);
    CHECK(results[0].displayText == "Foo/");
    CHECK(results[0].text.ends_with("/Foo/"));
    CHECK(results[0].text.find("/foo/") == std::string::npos);
}

TEST_CASE("FileCompleter.partial_prefix_corrects_case")
{
    // A partial directory name typed in the wrong case (even with leading upper-case,
    // which would otherwise trigger smart-case) must still match and recase on a
    // case-insensitive filesystem (e.g. "Lastrada-to" -> "lastrada-tools/").
    // Real filesystem, for the same reason as the test above.
    auto const tempDirGuard = core::testing::ScopedTempDir { "endo_partial_case_completion" };
    auto const& tempDir = tempDirGuard.path();
    std::filesystem::create_directories(tempDir / "lastrada-tools");

    core::platform::testing::TestProcessEnvironment env;
    endo::FileCompleter completer(env, core::platform::NativeFileSystem::instance());

    auto const typed = core::platform::normalizePath((tempDir / "Lastrada-to").string());
    endo::CompletionContext context {
        .type = endo::CompletionContextType::FilePath,
        .prefix = typed,
        .cursorPosition = typed.size() + 3,
        .fullInput = "cd " + typed,
    };
    auto const results = completer.complete(context);

    REQUIRE(results.size() == 1);
    CHECK(results[0].displayText == "lastrada-tools/");
    CHECK(results[0].text.ends_with("/lastrada-tools/"));
}
#endif
