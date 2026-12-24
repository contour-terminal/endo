// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/SourceRequests.hpp>

#include <cstdlib>
#include <format>

#include <commands/SystemText.hpp>
#include <frontend/catalogue/BuiltinCommands.hpp>

namespace endo::engine
{

std::expected<std::string, commands::CommandError> SourceRequests::add(std::string_view file)
{
    if (_refusal)
        return std::unexpected { commands::CommandError { .code = EXIT_FAILURE,
                                                          .message = std::format("source: {}", *_refusal) } };
    if (!frontend::canBeSourced(file))
        return std::unexpected { commands::CommandError {
            .code = EXIT_FAILURE,
            .message =
                std::format("{}; {}", frontend::notSourcedMessage("source"), frontend::NotSourcedHint) } };
    auto const failed = [&](std::string const& reason) {
        return commands::CommandError { .code = EXIT_FAILURE,
                                        .message =
                                            std::format("source: cannot read '{}': {}", file, reason) };
    };
    auto path = commands::toSystemPath(file);
    if (!path)
        return std::unexpected { failed("the system cannot have such a name") };
    if (path->is_relative())
    {
        auto const directory = commands::currentDirectory(*_directory);
        if (!directory)
            return std::unexpected { failed(directory.error()) };
        path = *directory / *path;
    }
    return _files->readFile(*path)
        .transform([&](std::string text) {
            _requested.push_back({ .path = *std::move(path), .text = std::move(text) });
            return std::string {};
        })
        .transform_error(failed);
}

} // namespace endo::engine
