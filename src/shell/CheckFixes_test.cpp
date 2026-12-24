// SPDX-License-Identifier: Apache-2.0
#include <shell/CheckFixes.hpp>

#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/Modules.hpp>

using namespace endo::check;
using core::platform::testing::InMemoryFileSystem;

namespace
{

/// Counts how many files are checked: each check forgets the files first.
class CountingModuleSource final: public endo::frontend::ModuleSource
{
  public:
    explicit CountingModuleSource(core::platform::FileSystem const& files): _source { files, {} } {}

    [[nodiscard]] std::expected<endo::frontend::LoadedModule, endo::frontend::ImportError> load(
        std::string_view name, std::filesystem::path const& importer) override
    {
        return _source.load(name, importer);
    }

    [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const override
    {
        return _source.canonical(path);
    }

    void forgetFiles() override
    {
        ++checks;
        _source.forgetFiles();
    }

    std::size_t checks = 0; ///< How many there were.

  private:
    endo::frontend::FileModuleSource _source;
};

/// A module whose correction would bring to light another error.
constexpr auto Refused = std::string_view {
    "let say (s: str): unit = println s\nlet later (s: str): lazy<unit> = lazy (say s)\n"
};

/// @return The files with their texts.
[[nodiscard]] std::vector<InputFile> inputsOf(InMemoryFileSystem const& files,
                                              std::vector<std::string> const& paths)
{
    return paths | std::views::transform([&](std::string const& path) {
               return InputFile { .path = path, .source = files.readFile(path).value() };
           })
           | std::ranges::to<std::vector>();
}

} // namespace

TEST_CASE("CheckFixes: files that stay as they are do not start the others anew")
{
    constexpr auto Count = std::size_t { 40 };
    auto files = InMemoryFileSystem {};
    auto paths = std::vector<std::string> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, Count))
    {
        paths.push_back(std::format("/p/right{}.endo", index));
        files.addFile(paths.back(), "println 1\n");
        paths.push_back(std::format("/p/Refused{}.endo", index));
        files.addFile(paths.back(), std::string { Refused });
        paths.push_back(std::format("/p/readonly{}.endo", index));
        files.addFile(paths.back(), "println 2\n", std::filesystem::perms::owner_read);
    }
    auto modules = CountingModuleSource { files };
    auto const outcome = fixFiles(files, modules, inputsOf(files, paths));
    CHECK(outcome.corrected.size() == Count);
    CHECK(outcome.failures.size() == 2 * Count);
    // Each file once with its old text and once with the new one.
    CHECK(modules.checks <= 2 * paths.size());
}

TEST_CASE("CheckFixes: what imports a file that stays as it is is corrected for its old text")
{
    auto files = InMemoryFileSystem {};
    // The module cannot be written, so nobody can count on what it would declare.
    files.addFile(
        "/p/Tools.endo", "let say (s: str): unit = println s\n", std::filesystem::perms::owner_read);
    files.addFile("/p/More.endo", "import Tools\nlet more (s: str): unit = Tools.say s\n");
    files.addFile("/p/main.endo", "import More\nMore.more \"a\"\n");
    files.addFile("/p/other.endo", "println 1\n");
    auto modules = CountingModuleSource { files };
    auto const outcome =
        fixFiles(files,
                 modules,
                 inputsOf(files, { "/p/main.endo", "/p/other.endo", "/p/More.endo", "/p/Tools.endo" }));
    CHECK(outcome.failures.size() == 1);
    CHECK(files.readFile("/p/More.endo").value() == "import Tools\nlet more (s: str): unit = Tools.say s\n");
    CHECK(files.readFile("/p/main.endo").value() == "import More\nMore.more \"a\"\n");
    CHECK(files.readFile("/p/other.endo").value() == "uses console\n\nprintln 1\n");
}
