// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>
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
#include <frontend/check/LinkedFileSystem_testing.hpp>
#include <frontend/check/Modules.hpp>

using namespace endo::frontend;
using core::platform::testing::InMemoryFileSystem;
using endo::frontend::testing::CaseInsensitiveFileSystem;
using endo::frontend::testing::LinkedFileSystem;

namespace
{

/// An import, and what comes of it, as outcomeOf() writes it.
struct Sample
{
    std::string_view name;
    std::string_view importer;
    std::string_view outcome;
};

[[nodiscard]] std::string_view placeName(ModulePlace place)
{
    switch (place)
    {
        case ModulePlace::NextToImporter: return "next to it";
        case ModulePlace::SearchPath: return "search path";
        case ModulePlace::NextToRealFile: return "next to the real file";
    }
    return "?";
}

/// What comes of an import: the path, place and text of the module, or the error with its hint and places.
[[nodiscard]] std::string outcomeOf(ModuleSource& source, std::string_view name, std::string_view importer)
{
    auto const loaded = source.load(name, importer);
    if (loaded)
    {
        CHECK(loaded->name == name);
        return std::format("{} {}: {}",
                           core::platform::normalizePath(loaded->path),
                           placeName(loaded->place),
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

    // A file system may store the accent in another form than the one it was given.
    REQUIRE(files.writeFile(folder / "real" / core::pathFromTrustedUtf8("Mo\u0308rtel.endo"), "o"));
    auto fresh = FileModuleSource { files, { folder / "real" } };
    CHECK(fresh.load("M\u00F6rtel", importer).has_value());
    CHECK(fresh.load("Mo\u0308rtel", importer).has_value());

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

TEST_CASE("Modules: files without the right extension", "[frontend][modules]")
{
    auto const files = InMemoryFileSystem {
        { .path = "/p/License", .content = "" },        { .path = "/p/build", .content = "" },
        { .path = "/p/Other.ENDO", .content = "" },     { .path = "/p/SOME.Endo", .content = "" },
        { .path = "/p/geo/Shape.ENDO", .content = "" }, { .path = "/p/run.ENDO", .content = "" },
    };
    auto source = FileModuleSource { files, {} };
    constexpr auto Samples = std::to_array<Sample>({
        { .name = "License",
          .importer = "/p/a.endo",
          .outcome =
              "'License' is no '.endo' file and cannot be imported; a module is a file with a name such "
              "as 'Tools.endo' [/p/License.endo]" },
        { .name = "build",
          .importer = "/p/a.endo",
          .outcome = "'build' is no '.endo' file and cannot be imported; a module is a file with a name such "
                     "as 'Tools.endo' [/p/build.endo]" },
        { .name = "Other",
          .importer = "/p/a.endo",
          .outcome = "there is no module 'Other'; rename 'Other.ENDO' to 'Other.endo' [/p/Other.endo]" },
        { .name = "Some",
          .importer = "/p/a.endo",
          .outcome = "there is no module 'Some'; rename 'SOME.Endo' to 'SOME.endo' [/p/Some.endo]" },
        { .name = "Geo.Shape",
          .importer = "/p/a.endo",
          .outcome = "there is no module 'Geo.Shape'; rename 'geo/Shape.ENDO' to 'Geo/Shape.endo' "
                     "[/p/Geo/Shape.endo]" },
        { .name = "run",
          .importer = "/p/a.endo",
          .outcome =
              "'run' is a script and cannot be imported; put what both files need into a module, a file "
              "with a name such as 'Tools.endo'" },
    });
    for (auto const& sample: Samples)
    {
        INFO(sample.name);
        CHECK(outcomeOf(source, sample.name, sample.importer) == sample.outcome);
    }
}

TEST_CASE("Modules: a letter with an accent can be stored as one character or as two", "[frontend][modules]")
{
    // o with a diaeresis, as one character and as the letter and a combining mark.
    constexpr auto Composed = std::string_view { "M\u00F6rtel" };
    constexpr auto Decomposed = std::string_view { "Mo\u0308rtel" };
    for (auto const stored: { Composed, Decomposed })
        for (auto const written: { Composed, Decomposed })
        {
            auto files = InMemoryFileSystem {};
            files.addFile(core::pathFromTrustedUtf8(std::format("/p/{0}/{0}.endo", stored)), "text");
            auto source = FileModuleSource { files, {} };
            INFO(stored << " as " << written);
            CHECK(outcomeOf(source, std::format("{0}.{0}", written), "/p/a.endo")
                  == std::format("/p/{0}/{0}.endo next to it: text", stored));
        }

    SECTION("where both are there, the exact one counts")
    {
        auto files = InMemoryFileSystem {};
        files.addFile(core::pathFromTrustedUtf8(std::format("/p/{}.endo", Composed)), "one");
        files.addFile(core::pathFromTrustedUtf8(std::format("/p/{}.endo", Decomposed)), "two");
        auto source = FileModuleSource { files, {} };
        CHECK(source.load(Composed, "/p/a.endo").value().source == "one");
        CHECK(source.load(Decomposed, "/p/a.endo").value().source == "two");
    }
    SECTION("other differences are still suggested")
    {
        auto files = InMemoryFileSystem {};
        files.addFile(core::pathFromTrustedUtf8(std::format("/p/{}.endo", Decomposed)), "");
        auto source = FileModuleSource { files, {} };
        auto const loaded = source.load("M\u00F6RTEL", "/p/a.endo");
        REQUIRE_FALSE(loaded.has_value());
        CHECK(loaded.error().hint == std::format("there is '{0}.endo', write: import {0}", Decomposed));
    }
}

TEST_CASE("Modules: the importing file can be a link", "[frontend][modules]")
{
    auto const files = LinkedFileSystem {
        { { .path = "/real/a.endo", .content = "" },
          { .path = "/real/Both.endo", .content = "real" },
          { .path = "/real/Real.endo", .content = "real" },
          { .path = "/lib/Real.endo", .content = "lib" },
          { .path = "/conf/Both.endo", .content = "conf" },
          { .path = "/conf/Near.endo", .content = "near" },
          { .path = "/lib/Near.endo", .content = "lib" } },
        { { .path = "/conf/a.endo", .target = "/real/a.endo" },
          { .path = "/conf/Link.endo", .target = "/real/Real.endo" } },
    };
    auto source = FileModuleSource { files, { "/lib" } };
    CHECK(outcomeOf(source, "Both", "/conf/a.endo") == "/real/Both.endo next to the real file: real");
    CHECK(outcomeOf(source, "Near", "/conf/a.endo") == "/conf/Near.endo next to it: near");
    CHECK(outcomeOf(source, "Real", "/conf/a.endo") == "/real/Real.endo next to the real file: real");
    CHECK(outcomeOf(source, "None", "/conf/a.endo")
          == "there is no module 'None' [/real/None.endo] [/conf/None.endo] [/lib/None.endo]");

    auto const link = source.load("Link", "/conf/a.endo");
    REQUIRE(link.has_value());
    CHECK(link->path == source.canonical("/real/Real.endo"));
    CHECK(core::platform::normalizePath(link->location) == "/conf/Link.endo");
}

TEST_CASE("Modules: a search path under two names is searched once", "[frontend][modules]")
{
    auto files = InMemoryFileSystem {};
    files.setCurrentPath("/p");
    auto source = FileModuleSource { files, { "lib", "/p/x/../lib" } };
    CHECK(outcomeOf(source, "A", "/a.endo") == "there is no module 'A' [/A.endo] [/p/lib/A.endo]");
}

TEST_CASE("Modules: what an import could name", "[frontend][modules]")
{
    auto const files = InMemoryFileSystem {
        { .path = "/p/Tools.endo", .content = "" },  { .path = "/p/Tools/Text.endo", .content = "" },
        { .path = "/p/script.endo", .content = "" }, { .path = "/p/Notes.txt", .content = "" },
        { .path = "/lib/Math.endo", .content = "" }, { .path = "/lib/Tools/List.endo", .content = "" }
    };
    auto source = FileModuleSource { files, { "/lib", "/nowhere" } };
    CHECK(source.namesIn("", "/p/script.endo") == std::vector<std::string> { "Math", "Tools" });
    CHECK(source.namesIn("Tools", "/p/script.endo") == std::vector<std::string> { "List", "Text" });
    CHECK(source.namesIn("Other", "/p/script.endo").empty());
    // These are no names, and must not lead to other folders.
    for (auto const* const folder: { ".", "..", ".Tools", "Tools.", "Tools..Text", "/p", "../p" })
    {
        CAPTURE(folder);
        CHECK(source.namesIn(folder, "/p/script.endo").empty());
    }
}
