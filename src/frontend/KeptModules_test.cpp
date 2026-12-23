// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <expected>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>

#include <frontend/KeptModules.hpp>

using namespace endo::frontend;

namespace
{

/// Modules that are links, each to a file whose text is its path.
class LinkSource final: public ModuleSource
{
  public:
    [[nodiscard]] std::expected<LoadedModule, ImportError> load(
        std::string_view moduleName, std::filesystem::path const& /*importer*/) override
    {
        auto const link = std::filesystem::path { "/p" } / moduleName;
        auto const path = canonical(link);
        return LoadedModule { .name = std::string { moduleName },
                              .path = path,
                              .place = {},
                              .source = path.generic_string(),
                              .location = link };
    }

    [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const override
    {
        auto const link = links.find(path);
        return link == links.end() ? path : link->second;
    }

    void forgetFiles() override {}

    std::map<std::filesystem::path, std::filesystem::path> links; ///< From each link to its file.
};

} // namespace

TEST_CASE("KeptModules: the current folder changes", "[frontend][modules]")
{
    auto files = core::platform::testing::InMemoryFileSystem { { .path = "/a/Tools.endo", .content = "a" },
                                                               { .path = "/b/Tools.endo", .content = "b" },
                                                               { .path = "/b/Other.endo", .content = "b" } };
    auto source = FileModuleSource { files, {} };
    auto modules = KeptModules { source };
    // Without a file, as at the prompt, and with a relative path.
    for (auto const* const importer: { "", "t.endo" })
    {
        CAPTURE(importer);
        files.setCurrentPath("/a");
        CHECK(modules.load("Tools", importer).value().source == "a");
        CHECK_FALSE(modules.load("Other", importer));
        files.setCurrentPath("/b");
        CHECK(modules.load("Tools", importer).value().source == "b");
        CHECK(modules.load("Other", importer));
    }
}

TEST_CASE("KeptModules: a link that leads to another file", "[frontend][modules]")
{
    auto source = LinkSource {};
    source.links = { { "/p/A", "/q/one" }, { "/p/B", "/q/two" } };
    auto modules = KeptModules { source };
    auto const textOf = [&](std::string_view name) {
        return modules.load(name, "/p/t.endo").value().source;
    };
    CHECK(textOf("A") == "/q/one");
    CHECK(textOf("B") == "/q/two");

    // The new file is one that is kept too, so the link must not be taken for that.
    source.links["/p/A"] = "/q/two";
    CHECK(textOf("A") == "/q/one");
    modules.filesChanged(std::array { std::filesystem::path { "/p/A" } });
    CHECK(textOf("A") == "/q/two");
}
