// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/Modules.hpp>

namespace endo::ide
{

/// Finds modules in another source, but has a text of its own for some of them: that of a file that is open
/// in an editor, or one that is only tried out.
class OpenModules final: public frontend::ModuleSource
{
  public:
    /// @param files Finds the modules; must outlive this object.
    explicit OpenModules(frontend::ModuleSource& files): _files { files } {}

    /// Sets the text of an open file.
    void set(std::filesystem::path const& path, std::string text);

    /// Goes back to the text that the other source has.
    void remove(std::filesystem::path const& path);

    [[nodiscard]] std::expected<frontend::LoadedModule, frontend::ImportError> load(
        std::string_view moduleName, std::filesystem::path const& importer) override;
    [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const override;
    [[nodiscard]] std::vector<std::string> namesIn(std::string_view folder,
                                                   std::filesystem::path const& importer) override;
    void forgetFiles() override;

  private:
    frontend::ModuleSource& _files;
    std::map<std::filesystem::path, std::string> _texts; ///< By the canonical path.
};

} // namespace endo::ide
