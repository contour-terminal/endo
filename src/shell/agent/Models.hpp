// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <http/HttpClient.hpp>

#include <cstddef>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <agent/AgentConfig.hpp>
#include <agent/Types.hpp>
#include <agent/providers/LlmProvider.hpp>
#include <agent/providers/ProviderFactory.hpp>

/// @file Models.hpp
/// Which model an agent talks to.

namespace endo::agentmode
{

/// The models to choose from, and the chosen one.
class Models
{
  public:
    Models() = default;
    Models(Models const&) = delete;
    Models(Models&&) = delete;
    Models& operator=(Models const&) = delete;
    Models& operator=(Models&&) = delete;
    virtual ~Models() = default;

    /// @return The chosen model. Stays the same object if the user chooses another one.
    [[nodiscard]] virtual agent::LlmProvider& model() noexcept = 0;

    /// @return The name of the provider that the chosen model belongs to.
    [[nodiscard]] virtual std::string provider() const = 0;

    /// @return What the chosen model is called and can do.
    [[nodiscard]] virtual agent::ModelInfo info() const = 0;

    /// Chooses another model. Nobody may use model() meanwhile.
    /// @param provider The name of its provider.
    /// @param name Its name.
    /// @return Nothing, or why it cannot be used; the old one stays then.
    [[nodiscard]] virtual std::expected<void, std::string> choose(std::string_view provider,
                                                                  std::string_view name) = 0;

    /// @return How much the chosen model thinks.
    [[nodiscard]] virtual agent::ThinkingMode thinking() const = 0;

    /// Goes to the next way of thinking, if the provider has several. Nobody may use model() meanwhile.
    virtual void changeThinking() = 0;

    /// @return The client for tools that use the web.
    [[nodiscard]] virtual http::HttpClient const& httpClient() const noexcept = 0;
};

/// The models of the user's settings, with the credentials that `endo agent login` has stored.
class ConfiguredModels final: public Models
{
  public:
    /// Which model to begin with, if not that of the settings.
    struct Choice
    {
        std::string provider; ///< Empty for that of the settings.
        std::string model;    ///< Empty for that of the settings.
    };

    /// @param config The settings.
    /// @param choice What to begin with.
    /// @return The models, or why none can be used.
    [[nodiscard]] static std::expected<std::unique_ptr<Models>, std::string> create(agent::AgentConfig config,
                                                                                    Choice const& choice);

    /// Only for create().
    explicit ConfiguredModels(agent::AgentConfig config);

    [[nodiscard]] agent::LlmProvider& model() noexcept override { return _model; }

    [[nodiscard]] std::string provider() const override { return _factory->activeProviderName(); }

    [[nodiscard]] agent::ModelInfo info() const override { return _model.modelInfo(); }

    [[nodiscard]] std::expected<void, std::string> choose(std::string_view provider,
                                                          std::string_view name) override;
    [[nodiscard]] agent::ThinkingMode thinking() const override;
    void changeThinking() override;

    [[nodiscard]] http::HttpClient const& httpClient() const noexcept override { return _client; }

  private:
    /// Passes everything on to the chosen model.
    class ChosenModel final: public agent::LlmProvider
    {
      public:
        explicit ChosenModel(ConfiguredModels& models) noexcept: _models { &models } {}

        [[nodiscard]] std::expected<agent::GenerateResult, agent::ProviderError> generate(
            std::span<agent::ChatMessage const> messages,
            std::span<agent::ToolDefinition const> tools,
            agent::StreamCallback stream) override;
        [[nodiscard]] bool supportsToolUse() const noexcept override;
        [[nodiscard]] bool supportsImageInput() const noexcept override;
        [[nodiscard]] bool supportsImageOutput() const noexcept override;
        [[nodiscard]] std::size_t contextSize() const noexcept override;
        [[nodiscard]] agent::ModelInfo modelInfo() const override;

      private:
        [[nodiscard]] agent::LlmProvider& chosen() const { return *_models->_factory->activeProvider(); }

        ConfiguredModels* _models; ///< Never null.
    };

    /// Makes the providers anew, since they take their settings when they are made.
    /// @param config The new settings.
    /// @param provider The provider to use.
    /// @return As choose().
    [[nodiscard]] std::expected<void, std::string> renew(agent::AgentConfig config,
                                                         std::string const& provider);

    http::HttpClient _client;
    agent::AgentConfig _config;
    std::unique_ptr<agent::ProviderFactory> _factory; ///< Has an active provider, after create().
    ChosenModel _model { *this };
};

} // namespace endo::agentmode
