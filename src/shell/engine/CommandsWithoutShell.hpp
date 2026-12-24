// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/engine/SourceRequests.hpp>

#include <cstdlib>
#include <expected>
#include <span>
#include <string>
#include <string_view>

#include <commands/CommandError.hpp>
#include <commands/PromptCommands.hpp>

namespace endo::engine
{

/// The commands of the prompt that need a shell. There is none, so only `source` works.
class CommandsWithoutShell final: public commands::PromptCommands
{
  public:
    /// @param requests Notes the files; must outlive this object.
    explicit CommandsWithoutShell(SourceRequests& requests) noexcept: _requests { &requests } {}

    [[nodiscard]] std::expected<std::string, commands::CommandError> run(
        commands::PromptRequest request,
        std::span<commands::CommandWord const> arguments,
        commands::OutputPlace /*place*/) override
    {
        if (request == commands::PromptRequest::Source)
            return _requests->add(arguments.front().text);
        return std::unexpected { commands::CommandError {
            .code = EXIT_FAILURE, .message = "this command needs the interactive shell" } };
    }

    void setUserVariable(std::string_view /*name*/, std::string_view /*value*/) override {}

  private:
    SourceRequests* _requests;
};

} // namespace endo::engine
