// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/PromptLineReader.hpp>

#include <utility>

#include <commands/SystemText.hpp>
#include <frontend/prompt/PromptScope.hpp>
#include <frontend/prompt/PromptView.hpp>

namespace endo::engine
{

PromptLineReader::PromptLineReader(frontend::PromptFrontEnd const& frontEnd,
                                   frontend::Catalogue const& catalogue,
                                   core::platform::FileSystem const& files,
                                   std::vector<std::filesystem::path> moduleFolders,
                                   core::platform::WorkingDirectory const& directory):
    _frontEnd { &frontEnd },
    _catalogue { &catalogue },
    _modules { files, std::move(moduleFolders) },
    _directory { &directory }
{
}

LineLook PromptLineReader::look(std::string_view text)
{
    auto const view = _frontEnd->look(text);
    auto const diagnostics = view.diagnostics();
    auto const highlights = view.highlights();
    return { .status = view.status(),
             .diagnostics = { diagnostics.begin(), diagnostics.end() },
             .highlights = { highlights.begin(), highlights.end() } };
}

std::optional<frontend::Analysis> PromptLineReader::examine(std::string text,
                                                            frontend::SourcePosition position)
{
    auto examined = _frontEnd->examine(std::move(text), position, folder());
    if (!examined)
        return std::nullopt;
    return frontend::analysisOf(*std::move(examined), {}, *_catalogue);
}

std::vector<frontend::VisibleName> PromptLineReader::names()
{
    return _frontEnd->scope().names();
}

std::vector<std::string> PromptLineReader::modulesIn(std::string_view folder)
{
    // Any command can have made or removed files.
    _modules.forgetFiles();
    // The line stands for a file in the working directory.
    return _modules.namesIn(folder, this->folder() / "line.endo");
}

std::filesystem::path PromptLineReader::folder() const
{
    return commands::currentDirectory(*_directory).value_or(std::filesystem::path {});
}

} // namespace endo::engine
