// SPDX-License-Identifier: Apache-2.0
#include <shell/agent/Models.hpp>

#include <format>
#include <tuple>

namespace endo::agentmode
{

ConfiguredModels::ConfiguredModels(agent::AgentConfig config):
    _config { std::move(config) }, _factory { std::make_unique<agent::ProviderFactory>(_client, _config) }
{
}

std::expected<std::unique_ptr<Models>, std::string> ConfiguredModels::create(agent::AgentConfig config,
                                                                             Choice const& choice)
{
    auto models = std::make_unique<ConfiguredModels>(std::move(config));
    auto& factory = *models->_factory;
    if (!choice.provider.empty() && !factory.switchProvider(choice.provider))
        return std::unexpected(std::format("the provider '{}' is unknown or has no key", choice.provider));
    if (factory.activeProvider() == nullptr)
        return std::unexpected(
            models->_config.activeProvider.empty()
                ? std::string { "no provider of models is set up. Run: endo agent login" }
                : std::format("the provider '{}' of the settings cannot be used. See: endo agent status",
                              models->_config.activeProvider));
    if (!choice.model.empty())
        if (auto const chosen = models->choose(models->provider(), choice.model); !chosen)
            return std::unexpected(chosen.error());
    return models;
}

std::expected<void, std::string> ConfiguredModels::choose(std::string_view provider, std::string_view name)
{
    auto config = _config;
    if (!agent::setProviderModel(config, provider, std::string { name }))
        return std::unexpected(std::format("the provider '{}' has no models to choose from", provider));
    return renew(std::move(config), std::string { provider });
}

agent::ThinkingMode ConfiguredModels::thinking() const
{
    auto config = _config;
    auto const* const mode = agent::thinkingModeOf(config, provider());
    return mode != nullptr ? *mode : agent::ThinkingMode::Off;
}

void ConfiguredModels::changeThinking()
{
    auto config = _config;
    auto* const mode = agent::thinkingModeOf(config, provider());
    if (mode == nullptr)
        return;
    *mode = agent::nextThinkingMode(*mode);
    // It worked with the same key before. If not, everything stays as it was.
    std::ignore = renew(std::move(config), provider());
}

std::expected<void, std::string> ConfiguredModels::renew(agent::AgentConfig config,
                                                         std::string const& provider)
{
    auto factory = std::make_unique<agent::ProviderFactory>(_client, config);
    if (!factory->switchProvider(provider))
        return std::unexpected(std::format("the provider '{}' is unknown or has no key", provider));
    _factory = std::move(factory);
    _config = std::move(config);
    return {};
}

std::expected<agent::GenerateResult, agent::ProviderError> ConfiguredModels::ChosenModel::generate(
    std::span<agent::ChatMessage const> messages,
    std::span<agent::ToolDefinition const> tools,
    agent::StreamCallback stream)
{
    return chosen().generate(messages, tools, std::move(stream));
}

bool ConfiguredModels::ChosenModel::supportsToolUse() const noexcept
{
    return chosen().supportsToolUse();
}

bool ConfiguredModels::ChosenModel::supportsImageInput() const noexcept
{
    return chosen().supportsImageInput();
}

bool ConfiguredModels::ChosenModel::supportsImageOutput() const noexcept
{
    return chosen().supportsImageOutput();
}

std::size_t ConfiguredModels::ChosenModel::contextSize() const noexcept
{
    return chosen().contextSize();
}

agent::ModelInfo ConfiguredModels::ChosenModel::modelInfo() const
{
    return chosen().modelInfo();
}

} // namespace endo::agentmode
