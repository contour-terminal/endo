// SPDX-License-Identifier: Apache-2.0
#include <core/platform/FileSystem.hpp>

#include <algorithm>
#include <cstdint>
#include <format>
#include <ranges>
#include <utility>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <frontend/prompt/PromptViewContents.hpp>

namespace endo::frontend
{

namespace
{
    constexpr std::string_view NotSupportedYet = "not supported yet";

    /// @return Whether a text has nothing but blanks and comments.
    [[nodiscard]] bool isEmptyInput(std::string_view source)
    {
        return std::ranges::all_of(std::views::split(source, '\n'), [](auto&& part) {
            auto const line = std::string_view { part };
            auto const start = line.find_first_not_of(" \t\r");
            return start == std::string_view::npos || line[start] == '#';
        });
    }

    /// @return The error that everything but an empty input gets.
    [[nodiscard]] Diagnostic notSupportedYet(std::string file)
    {
        return { .severity = Severity::Error,
                 .message = std::string { NotSupportedYet },
                 .file = std::move(file),
                 .range = { .line = 1, .column = 1, .endLine = 1, .endColumn = 2 },
                 .hint = {} };
    }
} // namespace

// {{{ PromptInput

/// What was read, and how far it has run.
struct PromptInput::Contents
{
    std::string source;                    ///< The whole text.
    InputStatus status {};                 ///< What can be done with it.
    std::vector<Diagnostic> diagnostics;   ///< What is wrong or suspicious.
    std::vector<LeftOutStatement> leftOut; ///< The statements that do not run.
    std::vector<NeededFile> neededFiles;   ///< What a session file runs.
};

PromptInput::PromptInput(std::unique_ptr<Contents> contents): _contents { std::move(contents) }
{
}

PromptInput::PromptInput(PromptInput&& other) noexcept = default;
PromptInput& PromptInput::operator=(PromptInput&& other) noexcept = default;
PromptInput::~PromptInput() = default;

InputStatus PromptInput::status() const noexcept
{
    return _contents->status;
}

std::span<Diagnostic const> PromptInput::diagnostics() const noexcept
{
    return _contents->diagnostics;
}

std::span<LeftOutStatement const> PromptInput::leftOut() const noexcept
{
    return _contents->leftOut;
}

std::span<NeededFile const> PromptInput::neededFiles() const noexcept
{
    return _contents->neededFiles;
}

std::expected<std::optional<PromptPart>, std::vector<Diagnostic>> PromptInput::next(
    PartEnd /*previous*/, std::filesystem::path const& /*folder*/)
{
    return std::nullopt;
}

// }}}
// {{{ PromptFrontEnd

/// What the front end remembers from one input to the next.
struct PromptFrontEnd::Contents
{
    core::platform::FileSystem const& files;          ///< Where modules are read from.
    std::vector<std::filesystem::path> moduleFolders; ///< The folders for modules that every line can use.
    PromptScope scope;                                ///< The names in scope.
    uint32_t lastLayer {};                            ///< The number of the newest layer.

    /// @return Why a config cannot be looked at.
    [[nodiscard]] std::string whyNoConfig(std::filesystem::path const& path) const
    {
        auto const text = files.readFile(path);
        return text ? std::string { NotSupportedYet }
                    : std::format("cannot read '{}': {}", path.generic_string(), text.error());
    }
};

PromptFrontEnd::PromptFrontEnd(Catalogue const& catalogue,
                               core::platform::FileSystem const& files,
                               std::vector<std::filesystem::path> moduleFolders):
    _contents { std::make_unique<Contents>(Contents {
        .files = files, .moduleFolders = std::move(moduleFolders), .scope = PromptScope { catalogue } }) }
{
}

PromptFrontEnd::~PromptFrontEnd() = default;

PromptInput PromptFrontEnd::readLine(std::string source, std::filesystem::path const& /*folder*/)
{
    return readFile(std::move(source), {}, SessionFile::Sourced, Layer::Prompt);
}

PromptInput PromptFrontEnd::readFile(std::string source,
                                     std::filesystem::path const& path,
                                     SessionFile /*kind*/,
                                     Layer /*layer*/)
{
    auto contents = std::make_unique<PromptInput::Contents>();
    if (!isEmptyInput(source))
    {
        contents->status = InputStatus::Faulty;
        contents->diagnostics.push_back(notSupportedYet(path.generic_string()));
    }
    contents->source = std::move(source);
    return PromptInput { std::move(contents) };
}

std::expected<std::vector<NeededFile>, std::string> PromptFrontEnd::configFiles(
    std::filesystem::path const& path) const
{
    return std::unexpected { _contents->whyNoConfig(path) };
}

std::expected<std::vector<DefinedName>, std::string> PromptFrontEnd::definedNames(
    std::span<NeededFile const> files) const
{
    if (files.empty())
        return std::unexpected { std::string { "there is no config to look at" } };
    return std::unexpected { std::format("the names of '{}' are not supported yet",
                                         files.front().path.generic_string()) };
}

std::vector<ReleasedDefinition> PromptFrontEnd::finished(
    std::string_view /*session*/,
    std::optional<std::vector<typedtree::BindingId>> const& /*counted*/,
    PartEnd /*end*/)
{
    return {};
}

Layer PromptFrontEnd::openLayer()
{
    return Layer { ++_contents->lastLayer };
}

std::vector<ReleasedDefinition> PromptFrontEnd::closeLayer(Layer /*layer*/)
{
    return {};
}

PromptScope const& PromptFrontEnd::scope() const noexcept
{
    return _contents->scope;
}

PromptView PromptFrontEnd::look(std::string_view source) const
{
    auto contents = std::make_unique<PromptView::Contents>();
    if (!isEmptyInput(source))
    {
        contents->status = InputStatus::Faulty;
        contents->diagnostics.push_back(notSupportedYet({}));
    }
    return PromptView { std::move(contents) };
}

std::optional<ExaminedFile> PromptFrontEnd::examine(std::string source,
                                                    SourcePosition /*position*/,
                                                    std::filesystem::path const& /*folder*/) const
{
    [[maybe_unused]] auto const kept = std::move(source); // The result will have it.
    return std::nullopt;
}

std::optional<PromptSource> PromptFrontEnd::sourceOf(std::string_view /*session*/) const
{
    return std::nullopt;
}

// }}}

} // namespace endo::frontend
