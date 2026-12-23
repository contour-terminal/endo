// SPDX-License-Identifier: Apache-2.0
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/PathUtils.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <frontend/check/CaseInsensitiveFileSystem_testing.hpp>
#include <frontend/check/Modules.hpp>

using namespace endo::frontend;
using core::platform::testing::InMemoryFileSystem;
using endo::frontend::testing::CaseInsensitiveFileSystem;

namespace
{

/// An import, and what comes of it, as outcomeOf() writes it.
struct Sample
{
    std::string_view name;
    std::string_view importer;
    std::string_view outcome;
};

/// What comes of an import: the path, place and text of the module, or the error with its hint and places.
[[nodiscard]] std::string outcomeOf(ModuleSource& source, std::string_view name, std::string_view importer)
{
    auto const loaded = source.load(name, importer);
    if (loaded)
    {
        CHECK(loaded->name == name);
        return std::format("{} {}: {}",
                           core::platform::normalizePath(loaded->path),
                           loaded->place == ModulePlace::NextToImporter ? "next to it" : "search path",
                           loaded->source);
    }
    auto text = loaded.error().message;
    if (!loaded.error().hint.empty())
        text += std::format("; {}", loaded.error().hint);
    for (auto const& path: loaded.error().searched)
        text += std::format(" [{}]", core::platform::normalizePath(path));
    return text;
}

} // namespace

TEST_CASE("Modules: a module is looked for next to the file, then in the search paths", "[frontend][modules]")
{
    auto files = InMemoryFileSystem { { .path = "/p/Near.endo", .content = "near" },
                                      { .path = "/p/Both.endo", .content = "near" },
                                      { .path = "/lib1/Both.endo", .content = "far" },
                                      { .path = "/lib1/One.endo", .content = "one" },
                                      { .path = "/lib2/One.endo", .content = "two" },
                                      { .path = "/lib2/Two.endo", .content = "two" },
                                      { .path = "/p/Tools/Text.endo", .content = "text" },
                                      { .path = "/p/Tools/A.endo", .content = "a" },
                                      { .path = "/lib2/Deep/Down/There.endo", .content = "there" } };
    files.addDirectory("/p/Folder.endo");
    auto source = FileModuleSource { files, { "/lib1", "/none", "/lib2", "/lib1" } };

    constexpr auto Samples = std::to_array<Sample>({
        { .name = "Near", .importer = "/p/main.endo", .outcome = "/p/Near.endo next to it: near" },
        { .name = "Both", .importer = "/p/main.endo", .outcome = "/p/Both.endo next to it: near" },
        { .name = "One", .importer = "/p/main.endo", .outcome = "/lib1/One.endo search path: one" },
        { .name = "Two", .importer = "/p/main.endo", .outcome = "/lib2/Two.endo search path: two" },
        { .name = "Tools.Text",
          .importer = "/p/main.endo",
          .outcome = "/p/Tools/Text.endo next to it: text" },
        { .name = "Text", .importer = "/p/Tools/A.endo", .outcome = "/p/Tools/Text.endo next to it: text" },
        { .name = "Two", .importer = "/lib2/One.endo", .outcome = "/lib2/Two.endo next to it: two" },
        { .name = "Near", .importer = "/p/x/../main.endo", .outcome = "/p/Near.endo next to it: near" },
        { .name = "Deep.Down.There",
          .importer = "/p/main.endo",
          .outcome = "/lib2/Deep/Down/There.endo search path: there" },
        { .name = "Text",
          .importer = "/p/main.endo",
          .outcome = "there is no module 'Text' [/p/Text.endo] [/lib1/Text.endo] [/none/Text.endo] "
                     "[/lib2/Text.endo]" },
        { .name = "Folder",
          .importer = "/p/main.endo",
          .outcome = "there is no module 'Folder' [/p/Folder.endo] [/lib1/Folder.endo] [/none/Folder.endo] "
                     "[/lib2/Folder.endo]" },
    });
    for (auto const& sample: Samples)
    {
        INFO(sample.name << " in " << sample.importer);
        CHECK(outcomeOf(source, sample.name, sample.importer) == sample.outcome);
    }
}

TEST_CASE("Modules: relative paths start in the current folder", "[frontend][modules]")
{
    auto files = InMemoryFileSystem { { .path = "/p/A.endo", .content = "a" },
                                      { .path = "/p/lib/B.endo", .content = "b" } };
    files.setCurrentPath("/p");
    auto source = FileModuleSource { files, { "lib" } };
    CHECK(outcomeOf(source, "A", "main.endo") == "/p/A.endo next to it: a");
    CHECK(outcomeOf(source, "A", "") == "/p/A.endo next to it: a");
    CHECK(outcomeOf(source, "B", "main.endo") == "/p/lib/B.endo search path: b");
    CHECK(source.canonical("lib/../A.endo") == source.canonical("/p/A.endo"));
}

TEST_CASE("Modules: only modules can be imported", "[frontend][modules]")
{
    auto const files = InMemoryFileSystem {
        { .path = "/p/deploy.endo", .content = "" },    { .path = "/p/build", .content = "" },
        { .path = "/p/Release", .content = "" },        { .path = "/p/init.endo", .content = "" },
        { .path = "/p/Tools/run.endo", .content = "" }, { .path = "/p/completers/ssh.endo", .content = "" }
    };
    auto source = FileModuleSource { files, {} };

    constexpr auto Samples = std::to_array<Sample>({
        { .name = "deploy",
          .importer = "/p/a.endo",
          .outcome = "'deploy' is a script and cannot be imported" },
        { .name = "Deploy",
          .importer = "/p/a.endo",
          .outcome = "'deploy' is a script and cannot be imported" },
        { .name = "build", .importer = "/p/a.endo", .outcome = "'build' is a script and cannot be imported" },
        { .name = "Release",
          .importer = "/p/a.endo",
          .outcome = "'Release' is a script and cannot be imported" },
        { .name = "Tools.run",
          .importer = "/p/a.endo",
          .outcome = "'Tools.run' is a script and cannot be imported" },
        { .name = "init",
          .importer = "/p/a.endo",
          .outcome = "'init' is a session file and cannot be imported" },
        { .name = "ssh",
          .importer = "/p/completers/a.endo",
          .outcome = "'ssh' is a session file and cannot be imported" },
    });
    for (auto const& sample: Samples)
    {
        INFO(sample.name);
        CHECK(outcomeOf(source, sample.name, sample.importer)
              == std::format("{}; put what both files need into a module, a file with a name such as "
                             "'Tools.endo'",
                             sample.outcome));
    }
    CHECK(outcomeOf(source, "other", "/p/a.endo")
          == "there is no module 'other'; the name of a module starts with a capital letter [/p/other.endo]");
}

TEST_CASE("Modules: the name must match exactly where the file system ignores case", "[frontend][modules]")
{
    auto const files = CaseInsensitiveFileSystem { { .path = "/p/SshHosts.endo", .content = "hosts" },
                                                   { .path = "/p/Tools/Text.endo", .content = "text" },
                                                   { .path = "/p/geometry/Circle.endo", .content = "circle" },
                                                   { .path = "/p/deploy.endo", .content = "" },
                                                   { .path = "/lib/SSHHOSTS.endo", .content = "loud" } };
    REQUIRE(files.readFile("/P/sshhosts.ENDO") == "hosts");
    auto source = FileModuleSource { files, { "/lib" } };

    constexpr auto Samples = std::to_array<Sample>({
        { .name = "SshHosts", .importer = "/p/a.endo", .outcome = "/p/SshHosts.endo next to it: hosts" },
        { .name = "SshHosts", .importer = "/P/A.endo", .outcome = "/p/SshHosts.endo next to it: hosts" },
        { .name = "SSHHOSTS", .importer = "/p/a.endo", .outcome = "/lib/SSHHOSTS.endo search path: loud" },
        { .name = "Sshhosts",
          .importer = "/p/a.endo",
          .outcome = "there is no module 'Sshhosts'; there is 'SshHosts.endo', write: import SshHosts "
                     "[/p/Sshhosts.endo] [/lib/Sshhosts.endo]" },
        { .name = "sshHosts",
          .importer = "/p/a.endo",
          .outcome = "there is no module 'sshHosts'; there is 'SshHosts.endo', write: import SshHosts "
                     "[/p/sshHosts.endo] [/lib/sshHosts.endo]" },
        { .name = "TOOLS.TEXT",
          .importer = "/p/a.endo",
          .outcome = "there is no module 'TOOLS.TEXT'; there is 'Tools/Text.endo', write: import Tools.Text "
                     "[/p/TOOLS/TEXT.endo] [/lib/TOOLS/TEXT.endo]" },
        { .name = "Geometry.Circle",
          .importer = "/p/a.endo",
          .outcome = "there is no module 'Geometry.Circle'; rename 'geometry/Circle.endo' to "
                     "'Geometry/Circle.endo' [/p/Geometry/Circle.endo] [/lib/Geometry/Circle.endo]" },
        { .name = "Deploy",
          .importer = "/p/a.endo",
          .outcome = "'deploy' is a script and cannot be imported; put what both files need into a module, a "
                     "file with a name such as 'Tools.endo'" },
    });
    for (auto const& sample: Samples)
    {
        INFO(sample.name);
        CHECK(outcomeOf(source, sample.name, sample.importer) == sample.outcome);
    }
}

TEST_CASE("Modules: the right spelling is suggested where case matters, too", "[frontend][modules]")
{
    auto const files = InMemoryFileSystem { { .path = "/p/GEO/Other.endo", .content = "" },
                                            { .path = "/p/Geo/Circle.endo", .content = "" } };
    auto source = FileModuleSource { files, {} };
    CHECK(outcomeOf(source, "GEO.circle", "/p/a.endo")
          == "there is no module 'GEO.circle'; there is 'Geo/Circle.endo', write: import Geo.Circle "
             "[/p/GEO/circle.endo]");
}

TEST_CASE("Modules: a module that cannot be read", "[frontend][modules]")
{
    auto files = InMemoryFileSystem { { .path = "/p/A.endo", .content = "" } };
    files.denyAccess("/p/A.endo");
    auto source = FileModuleSource { files, {} };
    auto const loaded = source.load("A", "/p/a.endo");
    REQUIRE_FALSE(loaded.has_value());
    CHECK(loaded.error().message.starts_with("cannot read '/p/A.endo': "));
    CHECK(loaded.error().searched.empty());
}

TEST_CASE("Modules: a folder that cannot be listed", "[frontend][modules]")
{
    auto files = CaseInsensitiveFileSystem { { .path = "/p/A.endo", .content = "" } };
    files.denyListing("/p");
    auto source = FileModuleSource { files, {} };
    // Without the listing nobody knows whether the name is spelled right.
    CHECK(outcomeOf(source, "A", "/p/a.endo") == "cannot read the folder '/p': permission denied");
    CHECK(outcomeOf(source, "B", "/p/a.endo") == "there is no module 'B' [/p/B.endo]");
}

TEST_CASE("Modules: files on the disk", "[frontend][modules]")
{
    auto const folder = core::testing::ScopedTempDir { "endo-modules" };
    auto const files = core::platform::NativeFileSystem {};
    REQUIRE(files.createDirectories(folder / "real"));
    REQUIRE(files.writeFile(folder / "SshHosts.endo", "hosts"));
    REQUIRE(files.writeFile(folder / "real" / "Text.endo", "text"));
    auto source = FileModuleSource { files, { folder / "real" } };
    auto const importer = folder / "main.endo";

    auto const hosts = source.load("SshHosts", importer);
    REQUIRE(hosts.has_value());
    CHECK(hosts->source == "hosts");
    CHECK(hosts->path == source.canonical(folder / "real" / ".." / "SshHosts.endo"));

    // Whether the file system ignores case makes no difference.
    auto const misspelled = source.load("Sshhosts", importer);
    REQUIRE_FALSE(misspelled.has_value());
    CHECK(misspelled.error().hint == "there is 'SshHosts.endo', write: import SshHosts");

    // A link is another name for the same file. Not every user may make one on Windows.
    auto error = std::error_code {};
    std::filesystem::create_symlink(folder / "real" / "Text.endo", folder / "Link.endo", error);
    if (!error)
    {
        auto later = FileModuleSource { files, { folder / "real" } }; // knows the link
        auto const link = later.load("Link", importer);
        auto const text = later.load("Text", importer);
        REQUIRE(link.has_value());
        REQUIRE(text.has_value());
        CHECK(link->path == text->path);
        CHECK(link->place == ModulePlace::NextToImporter);
    }
}
