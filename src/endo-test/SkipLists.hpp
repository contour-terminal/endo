// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "TestExecutor.hpp"

namespace endo::test
{

/// The tests in the strict language that may be skipped because something is not supported yet. Without such
/// a list, a feature that is lost would turn tests that pass into skipped ones, and nobody would notice.
///
/// Each folder directly below the test directory has its list in the file `skipped.txt`. A line has the path
/// of a test below that folder, two spaces and the reasons, which are for the reader. The lines are sorted.
class SkipLists
{
  public:
    /// The name of a list.
    static constexpr auto FileName = std::string_view { "skipped.txt" };

    /// Reads all lists.
    /// @param testDir The test directory.
    /// @return The lists, or the file that cannot be read.
    [[nodiscard]] static std::expected<SkipLists, std::string> read(std::filesystem::path const& testDir);

    /// Writes the lists anew. A folder without skipped tests has none.
    /// @param testDir The test directory.
    /// @param results The results of all tests in it.
    /// @return Nothing, or the file that cannot be written.
    [[nodiscard]] static std::expected<void, std::string> write(std::filesystem::path const& testDir,
                                                                std::vector<TestResult> const& results);

    /// Lets a test fail if it is skipped and not listed, or if it passes and is listed. Tests in other modes
    /// stay as they are.
    /// @param result The result of a test.
    /// @return The result that counts.
    [[nodiscard]] TestResult judge(TestResult result) const;

    /// @param tests The paths of all tests below the test directory, also of those that do not run now.
    /// @return The listed tests that do not exist.
    [[nodiscard]] std::vector<std::string> missingTests(
        std::vector<std::filesystem::path> const& tests) const;

  private:
    std::set<std::string, std::less<>> _tests; ///< Their paths below the test directory, with `/`.
};

} // namespace endo::test
