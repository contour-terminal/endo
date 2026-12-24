// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/engine/StrictLineLanguage.hpp>

#include <core/platform/FileSystem.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/prompt/Prompt.hpp>

namespace endo::engine
{

/// Reads a line while it is typed with the front end of the prompt, so with the names that it knows.
class PromptLineReader final: public LineReader
{
  public:
    /// @param frontEnd The front end; must outlive this object, as the others.
    /// @param catalogue The built-in functions that it works with.
    /// @param files Has the modules.
    /// @param moduleFolders The folders for modules that every line can use.
    /// @param directory The working directory, where imports are looked for first.
    PromptLineReader(frontend::PromptFrontEnd const& frontEnd,
                     frontend::Catalogue const& catalogue,
                     core::platform::FileSystem const& files,
                     std::vector<std::filesystem::path> moduleFolders,
                     core::platform::WorkingDirectory const& directory);

    [[nodiscard]] LineLook look(std::string_view text) override;
    [[nodiscard]] std::optional<frontend::Analysis> examine(std::string text,
                                                            frontend::SourcePosition position) override;
    [[nodiscard]] std::vector<frontend::VisibleName> names() override;
    [[nodiscard]] std::vector<std::string> modulesIn(std::string_view folder) override;

  private:
    /// @return The working directory; empty if somebody has deleted it.
    [[nodiscard]] std::filesystem::path folder() const;

    frontend::PromptFrontEnd const* _frontEnd;          ///< Never null.
    frontend::Catalogue const* _catalogue;              ///< Never null.
    frontend::FileModuleSource _modules;                ///< Only to list them.
    core::platform::WorkingDirectory const* _directory; ///< Never null.
};

} // namespace endo::engine
