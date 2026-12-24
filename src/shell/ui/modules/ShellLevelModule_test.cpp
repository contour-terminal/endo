// SPDX-License-Identifier: Apache-2.0
#include <shell/ui/modules/ShellLevelModule.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>

TEST_CASE("module.shell_level.hidden_at_level_zero")
{
    endo::ShellLevelModule module;
    endo::PromptContext ctx;
    ctx.shellLevel = 0;
    CHECK_FALSE(module.shouldShow(ctx));
}

TEST_CASE("module.shell_level.visible_at_level_one")
{
    endo::ShellLevelModule module;
    endo::PromptContext ctx;
    ctx.shellLevel = 1;
    CHECK(module.shouldShow(ctx));
    auto const segments = module.evaluate(ctx);
    REQUIRE(!segments.empty());
    CHECK(segments[0].text.find("L1") != std::string::npos);
}

TEST_CASE("module.shell_level.shows_correct_level")
{
    endo::ShellLevelModule module;
    endo::PromptContext ctx;
    ctx.shellLevel = 3;
    CHECK(module.shouldShow(ctx));
    auto const segments = module.evaluate(ctx);
    REQUIRE(!segments.empty());
    CHECK(segments[0].text.find("L3") != std::string::npos);
}
