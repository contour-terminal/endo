// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <deque>
#include <expected>
#include <mutex>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <agent/Types.hpp>
#include <agent/providers/LlmProvider.hpp>

/// @file ScriptedProvider.hpp
/// A model for tests.

namespace endo::agentmode::testing
{

/// Gives the answers that a test has written, in their order, and reaches nobody. Can be used by two threads.
class ScriptedProvider final: public agent::LlmProvider
{
  public:
    /// @param answers The answers. Behind the last one, a request fails.
    explicit ScriptedProvider(std::vector<agent::GenerateResult> answers):
        _answers { answers.begin(), answers.end() }
    {
    }

    /// @return An answer that ends the turn.
    [[nodiscard]] static agent::GenerateResult says(std::string text)
    {
        auto result = agent::GenerateResult {};
        result.content.emplace_back(agent::TextBlock { .text = std::move(text) });
        return result;
    }

    /// @return An answer that wants to use a tool.
    [[nodiscard]] static agent::GenerateResult uses(std::string tool, nlohmann::json arguments)
    {
        auto result = agent::GenerateResult {};
        result.content.emplace_back(
            agent::ToolUseBlock { .id = "call", .name = tool, .arguments = arguments });
        result.toolCalls.push_back(
            { .id = "call", .name = std::move(tool), .arguments = std::move(arguments) });
        return result;
    }

    /// @return An answer that wants to run a line.
    [[nodiscard]] static agent::GenerateResult runs(std::string line)
    {
        return uses("shell_execute", { { "command", std::move(line) } });
    }

    [[nodiscard]] std::expected<agent::GenerateResult, agent::ProviderError> generate(
        std::span<agent::ChatMessage const> messages,
        std::span<agent::ToolDefinition const> /*tools*/,
        agent::StreamCallback stream) override
    {
        auto const lock = std::scoped_lock { _mutex };
        _requests.emplace_back(messages.begin(), messages.end());
        if (_answers.empty())
            return std::unexpected(agent::ProviderError { .code = agent::ProviderErrorCode::Unknown,
                                                          .message = "the script has no more answers" });
        auto answer = std::move(_answers.front());
        _answers.pop_front();
        for (auto const& block: answer.content)
            if (auto const* const text = std::get_if<agent::TextBlock>(&block); text != nullptr && stream)
                std::ignore = stream(text->text);
        return answer;
    }

    [[nodiscard]] bool supportsToolUse() const noexcept override { return true; }

    [[nodiscard]] bool supportsImageInput() const noexcept override { return false; }

    [[nodiscard]] bool supportsImageOutput() const noexcept override { return false; }

    [[nodiscard]] std::size_t contextSize() const noexcept override { return 100'000; }

    [[nodiscard]] agent::ModelInfo modelInfo() const override
    {
        return { .providerName = "scripted", .modelName = "none", .contextSize = contextSize() };
    }

    /// @return What each request has told the model.
    [[nodiscard]] std::vector<std::vector<agent::ChatMessage>> requests() const
    {
        auto const lock = std::scoped_lock { _mutex };
        return _requests;
    }

  private:
    mutable std::mutex _mutex;
    std::deque<agent::GenerateResult> _answers;
    std::vector<std::vector<agent::ChatMessage>> _requests;
};

} // namespace endo::agentmode::testing
