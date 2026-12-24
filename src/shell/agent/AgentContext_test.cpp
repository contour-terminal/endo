// SPDX-License-Identifier: Apache-2.0
#include <shell/agent/AgentContext.hpp>
#include <shell/agent/PlainText.hpp>

#include <core/Environment.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <fstream>

using namespace endo;

TEST_CASE("AgentContext.knows_the_project", "[agent]")
{
    auto const folder = core::testing::ScopedTempDir { "endo-agent-context" };
    std::ofstream { folder.path() / "AGENT.md" } << "Always write tests.";

    auto const context = agentmode::buildAgentContext(folder.path(), core::LiveEnvironment {});
    CHECK(context.systemPrompt.contains("Always write tests."));
    CHECK(context.systemPrompt.contains("Endo shell"));
    CHECK(context.exploreSystemPrompt.contains("codebase exploration agent"));
    // The folder for temporary files is in no repository.
    CHECK(context.gitBranch.empty());
    CHECK(context.projectPath.contains("endo-agent-context"));
}

TEST_CASE("PlainText.has_no_controls", "[agent]")
{
    CHECK(agentmode::withoutControls("a\n\tb") == "a\n\tb");
    CHECK(agentmode::withoutControls("\x1b]52;c;eA==\x07x\x7f\r") == "]52;c;eA==x");
    CHECK(agentmode::withoutControls("a\xc2\x9b"
                                     "2J")
          == "a2J");
    CHECK(agentmode::withoutControls("ä€\xc2\xa0") == "ä€\xc2\xa0");
}
