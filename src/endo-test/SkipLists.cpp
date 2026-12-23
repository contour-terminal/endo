// SPDX-License-Identifier: Apache-2.0
#include "SkipLists.hpp"

#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>
#include <ranges>
#include <system_error>
#include <utility>

#include "TestReporter.hpp"

namespace endo::test
{

namespace
{
    namespace fs = std::filesystem;

    /// What stands between a test and the reasons.
    constexpr auto Separator = std::string_view { "  " };

    /// A test: the folder with its list, and its path below that.
    struct Place
    {
        std::string folder; ///< Empty for the test directory itself.
        std::string file;   ///< With `/` between the parts.
    };

    /// @param path The path of a test below the test directory.
    [[nodiscard]] Place placeOf(fs::path const& path)
    {
        if (!path.has_parent_path())
            return { .folder = {}, .file = path.generic_string() };
        auto const folder = *path.begin();
        return { .folder = folder.generic_string(),
                 .file = path.lexically_relative(folder).generic_string() };
    }

    [[nodiscard]] std::string pathOf(TestResult const& result)
    {
        return fs::path { result.testFile->relativePath }.generic_string();
    }

    /// @return The test directory and the folders directly below it.
    [[nodiscard]] std::vector<fs::path> foldersIn(fs::path const& testDir)
    {
        auto folders = std::vector<fs::path> { testDir };
        for (auto const& entry: fs::directory_iterator { testDir })
            if (entry.is_directory())
                folders.push_back(entry.path());
        return folders;
    }
} // namespace

std::expected<SkipLists, std::string> SkipLists::read(fs::path const& testDir)
{
    auto lists = SkipLists {};
    for (auto const& folder: foldersIn(testDir))
    {
        auto const path = folder / FileName;
        if (!fs::exists(path))
            continue;
        auto file = std::ifstream { path };
        if (!file)
            return std::unexpected { path.generic_string() };
        for (auto line = std::string {}; std::getline(file, line);)
            if (auto const test = line.substr(0, line.find(Separator)); !test.empty())
                lists._tests.insert(
                    (folder.lexically_relative(testDir) / test).lexically_normal().generic_string());
    }
    return lists;
}

std::expected<void, std::string> SkipLists::write(fs::path const& testDir,
                                                  std::vector<TestResult> const& results)
{
    auto lines = std::map<std::string, std::set<std::string>> {}; // By folder.
    for (auto const& result: results)
    {
        if (result.testFile->mode != TestMode::Isoline || result.outcome != TestOutcome::Skip
            || result.isForOtherSystem)
            continue;
        auto const [folder, file] = placeOf(result.testFile->relativePath);
        lines[folder].insert(std::format("{}{}{}\n", file, Separator, joinReasons(result.skipReasons)));
    }
    for (auto const& folder: foldersIn(testDir))
    {
        auto const path = folder / FileName;
        auto const found =
            lines.find(folder == testDir ? std::string {} : folder.filename().generic_string());
        if (found == lines.end())
        {
            auto error = std::error_code {};
            fs::remove(path, error);
            if (error)
                return std::unexpected { path.generic_string() };
            continue;
        }
        auto file = std::ofstream { path, std::ios::binary | std::ios::trunc };
        std::ranges::copy(found->second, std::ostream_iterator<std::string> { file });
        file.close();
        if (!file)
            return std::unexpected { path.generic_string() };
    }
    return {};
}

TestResult SkipLists::judge(TestResult result) const
{
    // The lists are the same on every system.
    if (result.testFile->mode != TestMode::Isoline || result.isForOtherSystem)
        return result;
    auto const path = pathOf(result);
    auto const isListed = _tests.contains(path);
    auto const [folder, file] = placeOf(path);
    auto const list = folder.empty() ? std::string { FileName } : std::format("{}/{}", folder, FileName);
    if (result.outcome == TestOutcome::Skip && !isListed)
    {
        result.outcome = TestOutcome::Fail;
        result.failureMessage =
            std::format("Skipped, but not listed in {}: {}", list, joinReasons(result.skipReasons));
        result.skipReasons.clear();
    }
    else if (result.outcome == TestOutcome::Pass && isListed)
    {
        result.outcome = TestOutcome::Fail;
        result.failureMessage = std::format("It runs now: remove it from the list {}", list);
    }
    return result;
}

std::vector<std::string> SkipLists::missingTests(std::vector<fs::path> const& tests) const
{
    auto missing = _tests;
    for (auto const& test: tests)
        missing.erase(test.generic_string());
    return { missing.begin(), missing.end() };
}

} // namespace endo::test
