// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/prompt/Prompt.hpp>

using namespace endo::frontend;

namespace
{

/// A front end over an empty file system.
struct TestFrontEnd
{
    core::platform::testing::InMemoryFileSystem files;
    PromptFrontEnd frontEnd { Catalogue::builtIn(), files, {} };
};

} // namespace

TEST_CASE("Prompt: an input without content", "[frontend][prompt][interface]")
{
    auto test = TestFrontEnd {};
    for (auto const* const source: { "", "  ", "\t\r\n", "# a", "  # a\n\n# b" })
    {
        CAPTURE(source);
        auto input = test.frontEnd.readLine(source, "/");
        CHECK(input.status() == InputStatus::Empty);
        CHECK(input.diagnostics().empty());
        CHECK(input.leftOut().empty());
        CHECK(input.neededFiles().empty());

        auto const part = input.next(PartEnd::Succeeded, "/");
        REQUIRE(part.has_value());
        CHECK_FALSE(part->has_value());

        CHECK(test.frontEnd.look(source).status() == InputStatus::Empty);
    }
}

TEST_CASE("Prompt: an input that cannot be read yet", "[frontend][prompt][interface]")
{
    auto test = TestFrontEnd {};
    auto input = test.frontEnd.readLine("# a\nx", "/");
    CHECK(input.status() == InputStatus::Faulty);
    REQUIRE(input.diagnostics().size() == 1);
    CHECK(input.diagnostics().front().message == "not supported yet");
    CHECK(input.diagnostics().front().file.empty());

    auto const moved = std::move(input);
    CHECK(moved.status() == InputStatus::Faulty);

    auto const view = test.frontEnd.look("x");
    CHECK(view.status() == InputStatus::Faulty);
    CHECK(view.diagnostics().size() == 1);
    CHECK(view.highlights().empty());

    auto const file = test.frontEnd.readFile("x", "/a.endo", SessionFile::Init, Layer::Prompt);
    CHECK(file.status() == InputStatus::Faulty);
    REQUIRE(file.diagnostics().size() == 1);
    CHECK(file.diagnostics().front().file == "/a.endo");
}

TEST_CASE("Prompt: the part around a place", "[frontend][prompt][interface]")
{
    auto const test = TestFrontEnd {};
    for (auto const* const source: { "", "  ", "# a" })
    {
        CAPTURE(source);
        CHECK_FALSE(test.frontEnd.examine(source, {}, "/").has_value());
    }
    // Not supported yet, so there is no part.
    CHECK_FALSE(test.frontEnd.examine("x", { .line = 1, .column = 2 }, "/").has_value());
    CHECK(test.frontEnd.scope().names().empty());
}

TEST_CASE("Prompt: a directory config that does not exist", "[frontend][prompt][interface]")
{
    auto const test = TestFrontEnd {};
    auto const files = test.frontEnd.configFiles("/none.endo");
    REQUIRE_FALSE(files.has_value());
    CHECK(files.error().starts_with("cannot read '/none.endo': "));

    auto const names = test.frontEnd.definedNames("/none.endo");
    REQUIRE_FALSE(names.has_value());
    CHECK(names.error().starts_with("cannot read '/none.endo': "));
}

TEST_CASE("Prompt: layers, and sessions that define nothing", "[frontend][prompt][interface]")
{
    auto test = TestFrontEnd {};
    auto const first = test.frontEnd.openLayer();
    auto const second = test.frontEnd.openLayer();
    CHECK(first != second);
    CHECK(first != Layer::Prompt);
    CHECK(second != Layer::Prompt);
    CHECK(test.frontEnd.closeLayer(first).empty());

    CHECK(test.frontEnd.finished("session:1", std::nullopt, PartEnd::Failed).empty());
    CHECK(test.frontEnd.finished("session:1", std::vector<endo::typedtree::BindingId> {}, PartEnd::Succeeded)
              .empty());
    CHECK_FALSE(test.frontEnd.sourceOf("session:1").has_value());
    CHECK(test.frontEnd.scope().names().empty());
    CHECK(test.frontEnd.scope().meaningOf("x").kind == syntax::WordKind::Unknown);
}
